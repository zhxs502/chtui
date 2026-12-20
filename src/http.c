#include "http.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "sig.h"
#include "util.h"

#define MAXARG 64

static int mk_tmp(char *dst, size_t dstsz, const char *bindir, const char *tag)
{
	int fd;
	int n = snprintf(dst, dstsz, "%s/.%s-XXXXXX", bindir, tag);

	if (n < 0 || (size_t)n >= dstsz) return -1;
	fd = mkstemp(dst);
	return fd;
}

int http_open(http_conn *c, const cfg *cf, const char *body, size_t blen, char *err,
	      size_t errsz)
{
	char *argv[MAXARG];
	int argc = 0;
	char *url;
	int pfd[2];
	char *auth = NULL;
	int i;

	memset(c, 0, sizeof *c);
	c->body_fd = c->err_fd = -1;
	c->bodypath[0] = c->errpath[0] = 0;

	url = cfg_url(cf);
	if (!url || !*url) {
		snprintf(err, errsz, "配置里 api.url 为空，且 provider 没有默认地址");
		free(url);
		return -1;
	}

	/* 请求体落临时文件：几十 KB 的 arguments 塞 argv 会撞 ARG_MAX，也免引号地狱 */
	c->body_fd = mk_tmp(c->bodypath, sizeof c->bodypath, cf->bindir, "req");
	if (c->body_fd < 0) {
		snprintf(err, errsz, "建临时文件失败：%s", strerror(errno));
		return -1;
	}
	{
		size_t off = 0;

		while (off < blen) {
			ssize_t w = write(c->body_fd, body + off, blen - off);

			if (w <= 0) {
				snprintf(err, errsz, "写临时文件失败：%s", strerror(errno));
				close(c->body_fd);
				unlink(c->bodypath);
				return -1;
			}
			off += (size_t)w;
		}
	}
	close(c->body_fd);
	c->body_fd = -1;

	c->err_fd = mk_tmp(c->errpath, sizeof c->errpath, cf->bindir, "err");
	if (c->err_fd < 0) {
		snprintf(err, errsz, "建临时文件失败：%s", strerror(errno));
		unlink(c->bodypath);
		return -1;
	}

	if (pipe(pfd)) {
		snprintf(err, errsz, "pipe 失败：%s", strerror(errno));
		close(c->err_fd);
		unlink(c->bodypath);
		unlink(c->errpath);
		return -1;
	}

	argv[argc++] = "curl";
	argv[argc++] = "-sS";
	argv[argc++] = "-N";
	argv[argc++] = "--no-buffer";
	argv[argc++] = "--max-time";
	argv[argc++] = xasprintf("%d", cf->timeout > 0 ? cf->timeout : 300);
	argv[argc++] = "-X";
	argv[argc++] = "POST";
	argv[argc++] = url;
	argv[argc++] = "-H";
	argv[argc++] = "Content-Type: application/json";
	argv[argc++] = "-H";
	argv[argc++] = "Accept: text/event-stream, application/json";
	if (cfg_apikey(cf)) {
		if (cf->provider && !strcmp(cf->provider, "anthropic")) {
			auth = xasprintf("x-api-key: %s", cfg_apikey(cf));
			argv[argc++] = "-H";
			argv[argc++] = auth;
			argv[argc++] = "-H";
			argv[argc++] = "anthropic-version: 2023-06-01";
		} else if (cf->provider && !strcmp(cf->provider, "gemini")) {
			auth = xasprintf("x-goog-api-key: %s", cfg_apikey(cf));
			argv[argc++] = "-H";
			argv[argc++] = auth;
		} else {
			auth = xasprintf("Authorization: Bearer %s", cfg_apikey(cf));
			argv[argc++] = "-H";
			argv[argc++] = auth;
		}
	}
	for (i = 0; i < cf->nheaders && argc < MAXARG - 4; i++) {
		argv[argc++] = "-H";
		argv[argc++] = cf->headers[i];
	}
	if (argc < MAXARG - 2) {
		argv[argc++] = "--data-binary";
		argv[argc++] = xasprintf("@%s", c->bodypath);
	}
	argv[argc] = NULL;

	c->pid = fork();
	if (c->pid < 0) {
		snprintf(err, errsz, "fork 失败:%s", strerror(errno));
		close(pfd[0]);
		close(pfd[1]);
		close(c->err_fd);
		unlink(c->bodypath);
		unlink(c->errpath);
		return -1;
	}
	if (c->pid == 0) {
		dup2(pfd[1], STDOUT_FILENO);
		dup2(c->err_fd, STDERR_FILENO);
		close(pfd[0]);
		close(pfd[1]);
		close(c->err_fd);
		signal(SIGPIPE, SIG_DFL);
		execvp("curl", argv);
		_exit(127);
	}

	close(pfd[1]);
	close(c->err_fd);
	c->err_fd = -1;
	sig_child(c->pid); /* ^C 要杀的对象 */
	c->out = fdopen(pfd[0], "r");
	c->live = 1;
	free(auth);
	free(url);
	return 0;
}

long http_read(http_conn *c, void *buf, size_t n)
{
	if (!c->out) return -1;
	clearerr(c->out);
	return (long)fread(buf, 1, n, c->out);
}

int http_close(http_conn *c, char *err, size_t errsz)
{
	int status = 0;
	pid_t r;

	if (!c->live) return -1;
	c->live = 0;
	if (c->out) {
		fclose(c->out);
		c->out = NULL;
	}
	sig_child(0);
	do {
		r = waitpid(c->pid, &status, 0);
	} while (r < 0 && errno == EINTR);
	sig_child(0);
	unlink(c->bodypath);

	if (err && errsz) {
		err[0] = 0;
		FILE *f = fopen(c->errpath, "rb");

		if (f) {
			size_t n = fread(err, 1, errsz - 1, f);

			err[n] = 0;
			fclose(f);
			while (n > 0 && (err[n - 1] == '\n' || err[n - 1] == '\r')) err[--n] = 0;
		}
	}
	unlink(c->errpath);

	if (r < 0) return -1;
	if (WIFEXITED(status)) return WEXITSTATUS(status);
	if (WIFSIGNALED(status)) {
		if (err && errsz) snprintf(err, errsz, "curl 被信号 %d 终止", WTERMSIG(status));
		return -1;
	}
	return -1;
}

void http_abort(http_conn *c)
{
	if (!c->live) return;
	sig_child(0);
	kill(c->pid, SIGTERM);
	if (c->out) {
		fclose(c->out);
		c->out = NULL;
	}
	unlink(c->bodypath);
	unlink(c->errpath);
	c->live = 0;
}