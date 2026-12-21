#include "http.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <sys/wait.h>
#endif

#include "compat.h"
#include "sig.h"
#include "util.h"

#define MAXARG 96

static int mk_tmp(char *dst, size_t dstsz, const char *bindir, const char *tag)
{
	int fd;
	int n = snprintf(dst, dstsz, "%s/.%s-XXXXXX", bindir, tag);

	if (n < 0 || (size_t)n >= dstsz) return -1;
	fd = mkstemp(dst);
	return fd;
}

/* 填鉴权头和自定义 headers 到 argv（"-H", value 成对）。返回新的 argc。
 * *auth 返回 malloc 的鉴权行，调用方 free。 */
static int add_auth_argv(char **argv, int argc, int max, const cfg *cf, char **auth)
{
	const char *k = cfg_apikey(cf);
	int i;

	*auth = NULL;
	if (k && *k) {
		if (cf->provider && !strcmp(cf->provider, "anthropic"))
			*auth = xasprintf("x-api-key: %s", k);
		else if (cf->provider && !strcmp(cf->provider, "gemini"))
			*auth = xasprintf("x-goog-api-key: %s", k);
		else
			*auth = xasprintf("Authorization: Bearer %s", k);
		if (argc + 4 <= max) {
			argv[argc++] = "-H";
			argv[argc++] = *auth;
			if (cf->provider && !strcmp(cf->provider, "anthropic")) {
				argv[argc++] = "-H";
				argv[argc++] = "anthropic-version: 2023-06-01";
			}
		}
	}
	for (i = 0; i < cf->nheaders && argc + 2 <= max; i++) {
		argv[argc++] = "-H";
		argv[argc++] = cf->headers[i];
	}
	return argc;
}

static int read_file_bstr(const char *path, bstr *b)
{
	FILE *f = fopen(path, "rb");
	char buf[8192];
	size_t n;

	bstr_init(b);
	if (!f) return -1;
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) bstr_addn(b, buf, n);
	fclose(f);
	return 0;
}

#ifdef _WIN32

static void wq(bstr *b, const char *s)
{
	size_t i, n = strlen(s), bs = 0, k;

	bstr_addc(b, '"');
	for (i = 0; i < n; i++) {
		char c = s[i];

		if (c == '\\') {
			bs++;
			continue;
		}
		if (c == '"') {
			for (k = 0; k < 2 * bs + 1; k++) bstr_addc(b, '\\');
			bstr_addc(b, '"');
			bs = 0;
			continue;
		}
		for (k = 0; k < bs; k++) bstr_addc(b, '\\');
		bs = 0;
		bstr_addc(b, c);
	}
	for (k = 0; k < 2 * bs; k++) bstr_addc(b, '\\');
	bstr_addc(b, '"');
}

static char *win_cmdline(char **argv, int argc)
{
	bstr b;
	int i;

	bstr_init(&b);
	for (i = 0; i < argc; i++) {
		if (i) bstr_addc(&b, ' ');
		wq(&b, argv[i]);
	}
	return bstr_steal(&b);
}

#endif

int http_open(http_conn *c, const cfg *cf, const char *body, size_t blen, char *err,
	      size_t errsz)
{
	char *argv[MAXARG];
	int argc = 0;
	char *url;
	char *auth = NULL;
	char *maxt = NULL;

	memset(c, 0, sizeof *c);
	c->body_fd = c->err_fd = -1;
	c->bodypath[0] = c->errpath[0] = 0;

	url = cfg_url(cf);
	if (!url || !*url) {
		snprintf(err, errsz, "配置里 api.url 为空，且 provider 没有默认地址");
		free(url);
		return -1;
	}

	/* 请求体落临时文件：几十 KB 的 arguments（加上 base64 图片可能几 MB）塞 argv 会撞 ARG_MAX */
	c->body_fd = mk_tmp(c->bodypath, sizeof c->bodypath, cf->bindir, "req");
	if (c->body_fd < 0) {
		snprintf(err, errsz, "建临时文件失败：%s", strerror(errno));
		free(url);
		return -1;
	}
	{
		size_t off = 0;

		while (off < blen) {
			int w = write(c->body_fd, body + off, (unsigned)(blen - off));

			if (w <= 0) {
				snprintf(err, errsz, "写临时文件失败：%s", strerror(errno));
				close(c->body_fd);
				unlink(c->bodypath);
				free(url);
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
		free(url);
		return -1;
	}

	argv[argc++] = "curl";
	argv[argc++] = "-sS";
	argv[argc++] = "-N";
	argv[argc++] = "--no-buffer";
	argv[argc++] = "--max-time";
	maxt = xasprintf("%d", cf->timeout > 0 ? cf->timeout : 300);
	argv[argc++] = maxt;
	argv[argc++] = "-X";
	argv[argc++] = "POST";
	argv[argc++] = url;
	argv[argc++] = "-H";
	argv[argc++] = "Content-Type: application/json";
	argv[argc++] = "-H";
	argv[argc++] = "Accept: text/event-stream, application/json";
	argc = add_auth_argv(argv, argc, MAXARG - 4, cf, &auth);
	{
		char *dataopt = xasprintf("@%s", c->bodypath);

		if (argc < MAXARG - 2) {
			argv[argc++] = "--data-binary";
			argv[argc++] = dataopt;
		}
		argv[argc] = NULL;

#ifdef _WIN32
		{
			SECURITY_ATTRIBUTES sa;
			HANDLE rd = NULL, wr = NULL, nulh;
			STARTUPINFOA si;
			PROCESS_INFORMATION pi;
			char *cmdline = win_cmdline(argv, argc);
			HANDLE eh = (HANDLE)_get_osfhandle(c->err_fd);

			memset(&sa, 0, sizeof sa);
			sa.nLength = sizeof sa;
			sa.bInheritHandle = TRUE;
			if (!CreatePipe(&rd, &wr, &sa, 0)) {
				snprintf(err, errsz, "CreatePipe 失败：%lu",
					 (unsigned long)GetLastError());
				free(cmdline);
				free(dataopt);
				free(maxt);
				free(auth);
				free(url);
				close(c->err_fd);
				unlink(c->bodypath);
				unlink(c->errpath);
				return -1;
			}
			SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
			SetHandleInformation(eh, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
			nulh = CreateFileA("NUL", GENERIC_READ,
					   FILE_SHARE_READ | FILE_SHARE_WRITE, &sa, OPEN_EXISTING, 0,
					   NULL);
			memset(&si, 0, sizeof si);
			si.cb = sizeof si;
			si.dwFlags = STARTF_USESTDHANDLES;
			si.hStdInput = nulh;
			si.hStdOutput = wr;
			si.hStdError = eh;
			memset(&pi, 0, sizeof pi);
			if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si,
					    &pi)) {
				snprintf(err, errsz, "CreateProcess 失败：%lu",
					 (unsigned long)GetLastError());
				CloseHandle(rd);
				CloseHandle(wr);
				if (nulh != INVALID_HANDLE_VALUE) CloseHandle(nulh);
				free(cmdline);
				free(dataopt);
				free(maxt);
				free(auth);
				free(url);
				close(c->err_fd);
				c->err_fd = -1;
				unlink(c->bodypath);
				unlink(c->errpath);
				return -1;
			}
			CloseHandle(wr);
			if (nulh != INVALID_HANDLE_VALUE) CloseHandle(nulh);
			CloseHandle(pi.hThread);
			close(c->err_fd);
			c->err_fd = -1;
			c->out = _fdopen(_open_osfhandle((intptr_t)rd, _O_RDONLY | _O_BINARY), "rb");
			c->pid = pi.hProcess;
			sig_child(pi.hProcess);
			c->live = 1;
			free(cmdline);
		}
#else
		{
			int pfd[2];
			pid_t pid;

			if (pipe(pfd)) {
				snprintf(err, errsz, "pipe 失败：%s", strerror(errno));
				free(dataopt);
				free(maxt);
				free(auth);
				free(url);
				close(c->err_fd);
				unlink(c->bodypath);
				unlink(c->errpath);
				return -1;
			}
			pid = fork();
			if (pid < 0) {
				snprintf(err, errsz, "fork 失败：%s", strerror(errno));
				close(pfd[0]);
				close(pfd[1]);
				close(c->err_fd);
				unlink(c->bodypath);
				unlink(c->errpath);
				free(dataopt);
				free(maxt);
				free(auth);
				free(url);
				return -1;
			}
			if (pid == 0) {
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
			c->pid = pid;
			sig_child(pid);
			c->out = fdopen(pfd[0], "r");
			c->live = 1;
		}
#endif
		free(dataopt);
	}
	free(auth);
	free(maxt);
	free(url);
	return 0;
}

long http_read(http_conn *c, void *buf, size_t n)
{
	if (!c || !c->out) return -1;
	clearerr(c->out);
	return (long)fread(buf, 1, n, c->out);
}

static void read_err_tail(const char *path, char *err, size_t errsz)
{
	if (!err || !errsz) return;
	err[0] = 0;
	FILE *f = fopen(path, "rb");

	if (f) {
		size_t n = fread(err, 1, errsz - 1, f);

		err[n] = 0;
		fclose(f);
		while (n > 0 && (err[n - 1] == '\n' || err[n - 1] == '\r')) err[--n] = 0;
	}
}

int http_close(http_conn *c, char *err, size_t errsz)
{
	if (!c->live) return -1;
	c->live = 0;
	if (c->out) {
		fclose(c->out);
		c->out = NULL;
	}
	sig_child(0);
#ifdef _WIN32
	{
		DWORD ec = 0, w = WaitForSingleObject(c->pid, INFINITE);
		int code = -1;

		if (w == WAIT_OBJECT_0 && GetExitCodeProcess(c->pid, &ec)) code = (int)ec;
		CloseHandle(c->pid);
		c->pid = NULL;
		read_err_tail(c->errpath, err, errsz);
		unlink(c->bodypath);
		unlink(c->errpath);
		if (code >= 0x100) return -1;
		return code;
	}
#else
	{
		int status = 0;
		pid_t r;

		do {
			r = waitpid(c->pid, &status, 0);
		} while (r < 0 && errno == EINTR);
		sig_child(0);
		read_err_tail(c->errpath, err, errsz);
		unlink(c->bodypath);
		unlink(c->errpath);
		if (r < 0) return -1;
		if (WIFEXITED(status)) return WEXITSTATUS(status);
		if (WIFSIGNALED(status)) {
			if (err && errsz) snprintf(err, errsz, "curl 被信号 %d 终止", WTERMSIG(status));
			return -1;
		}
		return -1;
	}
#endif
}

void http_abort(http_conn *c)
{
	if (!c->live) return;
	sig_child(0);
#ifdef _WIN32
	TerminateProcess(c->pid, 1);
	WaitForSingleObject(c->pid, 3000);
	CloseHandle(c->pid);
	c->pid = NULL;
#else
	kill(c->pid, SIGTERM);
#endif
	if (c->out) {
		fclose(c->out);
		c->out = NULL;
	}
	unlink(c->bodypath);
	unlink(c->errpath);
	c->live = 0;
}

int http_get_text(const cfg *cf, const char *url, bstr *out, char *err, size_t errsz)
{
	char *op = NULL, *ep = NULL;
	int ofd = -1, efd = -1;
	char *argv[MAXARG];
	int argc = 0, rc = -1;
	char *auth = NULL;
	char *dataopt = NULL;
	bstr ebody;

	err[0] = 0;
	out->s = NULL;
	out->len = out->cap = 0;
	if (!url || !*url) {
		snprintf(err, errsz, "模型列表地址为空（检查该供应商的 url / models_url）");
		return -1;
	}
	op = xasprintf("%s/.getbody-XXXXXX", cf->bindir ? cf->bindir : ".");
	ep = xasprintf("%s/.geterr-XXXXXX", cf->bindir ? cf->bindir : ".");
	ofd = mkstemp(op);
	efd = mkstemp(ep);
	if (ofd < 0 || efd < 0) {
		snprintf(err, errsz, "建临时文件失败：%s", strerror(errno));
		goto clean;
	}
	close(ofd);
	ofd = -1;

	argv[argc++] = "curl";
	argv[argc++] = "-sS";
	argv[argc++] = "-f";
	argv[argc++] = "--max-time";
	argv[argc++] = "30";
	argv[argc++] = "-o";
	argv[argc++] = op;
	argv[argc++] = (char *)url;
	argv[argc++] = "-H";
	argv[argc++] = "Accept: application/json";
	argc = add_auth_argv(argv, argc, MAXARG - 2, cf, &auth);
	argv[argc] = NULL;

#ifdef _WIN32
	{
		SECURITY_ATTRIBUTES sa;
		STARTUPINFOA si;
		PROCESS_INFORMATION pi;
		HANDLE hout = (HANDLE)_get_osfhandle(ofd), herr = (HANDLE)_get_osfhandle(efd);
		HANDLE nulh;
		char *cmdline = win_cmdline(argv, argc);
		DWORD ec = 0, w;

		memset(&sa, 0, sizeof sa);
		sa.nLength = sizeof sa;
		sa.bInheritHandle = TRUE;
		SetHandleInformation(hout, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
		SetHandleInformation(herr, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT);
		nulh = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
				   OPEN_EXISTING, 0, NULL);
		memset(&si, 0, sizeof si);
		si.cb = sizeof si;
		si.dwFlags = STARTF_USESTDHANDLES;
		si.hStdInput = nulh;
		si.hStdOutput = hout;
		si.hStdError = herr;
		memset(&pi, 0, sizeof pi);
		if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
			snprintf(err, errsz, "CreateProcess 失败：%lu", (unsigned long)GetLastError());
			free(cmdline);
			if (nulh != INVALID_HANDLE_VALUE) CloseHandle(nulh);
			goto clean;
		}
		free(cmdline);
		if (nulh != INVALID_HANDLE_VALUE) CloseHandle(nulh);
		CloseHandle(pi.hThread);
		close(ofd);
		ofd = -1;
		close(efd);
		efd = -1;
		w = WaitForSingleObject(pi.hProcess, 45000);
		if (w != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 1);
		GetExitCodeProcess(pi.hProcess, &ec);
		CloseHandle(pi.hProcess);
		if (w != WAIT_OBJECT_0) {
			snprintf(err, errsz, "curl 超时");
			goto clean;
		}
		if (ec != 0) {
			read_file_bstr(ep, &ebody);
			snprintf(err, errsz, "curl 退出 %lu %.300s", (unsigned long)ec,
				 ebody.s ? ebody.s : "");
			bstr_free(&ebody);
			goto clean;
		}
		if (read_file_bstr(op, out)) {
			snprintf(err, errsz, "读不到 curl 的输出");
			goto clean;
		}
		rc = 0;
	}
#else
	{
		pid_t pid = fork();
		int status = 0;

		if (pid == 0) {
			dup2(ofd, STDOUT_FILENO);
			dup2(efd, STDERR_FILENO);
			close(ofd);
			close(efd);
			signal(SIGPIPE, SIG_DFL);
			execvp("curl", argv);
			_exit(127);
		}
		close(ofd);
		ofd = -1;
		close(efd);
		efd = -1;
		if (pid < 0) {
			snprintf(err, errsz, "fork 失败：%s", strerror(errno));
			goto clean;
		}
		while (waitpid(pid, &status, 0) < 0 && errno == EINTR) { }
		{
			int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;

			if (code != 0) {
				read_file_bstr(ep, &ebody);
				snprintf(err, errsz, "curl 退出 %d %.300s", code,
					 ebody.s ? ebody.s : "");
				bstr_free(&ebody);
				goto clean;
			}
		}
		if (read_file_bstr(op, out)) {
			snprintf(err, errsz, "读不到 curl 的输出");
			goto clean;
		}
		rc = 0;
	}
#endif
clean:
	if (ofd >= 0) close(ofd);
	if (efd >= 0) close(efd);
	if (op) {
		unlink(op);
		free(op);
	}
	if (ep) {
		unlink(ep);
		free(ep);
	}
	free(auth);
	free(dataopt);
	return rc;
}
