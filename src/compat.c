#include "compat.h"

#include <errno.h>
#include <stdlib.h>
#include <string.h>

#include "util.h"

#ifdef _WIN32
static CRITICAL_SECTION g_big;
static INIT_ONCE g_big_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK big_init_cb(PINIT_ONCE once, PVOID param, PVOID *ctx)
{
	(void)once;
	(void)param;
	(void)ctx;
	InitializeCriticalSection(&g_big);
	return TRUE;
}

void chtui_lock(void)
{
	InitOnceExecuteOnce(&g_big_once, big_init_cb, NULL, NULL);
	EnterCriticalSection(&g_big);
}

void chtui_unlock(void)
{
	LeaveCriticalSection(&g_big);
}
#else
static pthread_mutex_t g_big;
static pthread_once_t g_big_once = PTHREAD_ONCE_INIT;

static void big_init_cb(void)
{
	pthread_mutexattr_t a;

	pthread_mutexattr_init(&a);
	pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
	pthread_mutex_init(&g_big, &a);
	pthread_mutexattr_destroy(&a);
}

void chtui_lock(void)
{
	pthread_once(&g_big_once, big_init_cb);
	pthread_mutex_lock(&g_big);
}

void chtui_unlock(void)
{
	pthread_mutex_unlock(&g_big);
}
#endif

long chtui_now_ms(void)
{
#ifdef _WIN32
	return (long)GetTickCount64();
#else
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (long)ts.tv_sec * 1000L + ts.tv_nsec / 1000000L;
#endif
}

void chtui_sleep_ms(int ms)
{
#ifdef _WIN32
	Sleep((DWORD)ms);
#else
	struct timespec ts;

	ts.tv_sec = ms / 1000;
	ts.tv_nsec = (long)(ms % 1000) * 1000000L;
	nanosleep(&ts, NULL);
#endif
}

/* 绝对路径判定：POSIX 看开头 /；Windows 认盘符和 UNC */
int chtui_path_abs(const char *p)
{
	if (!p || !*p) return 0;
#ifdef _WIN32
	if (p[0] == '/' || p[0] == '\\') return 1;
	if (((p[0] >= 'a' && p[0] <= 'z') || (p[0] >= 'A' && p[0] <= 'Z')) && p[1] == ':')
		return 1;
	return 0;
#else
	return p[0] == '/';
#endif
}

char *chtui_bindir(void)
{
#ifdef _WIN32
	wchar_t wbuf[4096];
	char buf[8192];
	DWORD n;
	int len, i;
	char *p;

	n = GetModuleFileNameW(NULL, wbuf, (DWORD)(sizeof wbuf / sizeof wbuf[0]));
	len = (int)WideCharToMultiByte(CP_UTF8, 0, wbuf, (int)n, buf, (int)sizeof buf - 1,
				       NULL, NULL);
	if (len <= 0) {
		if (!_getcwd(buf, (int)sizeof buf)) return xstrdup(".");
		len = (int)strlen(buf);
	}
	buf[len] = 0;
	for (i = 0; i < len; i++)
		if (buf[i] == '\\') buf[i] = '/';
	p = strrchr(buf, '/');
	if (!p) return xstrdup(".");
	if (p == buf) return xstrdup("/");
	return xstrndup(buf, (size_t)(p - buf));
#else
	char buf[4096];
	ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
	char *p;

	if (n > 0) {
		buf[n] = 0;
		p = strrchr(buf, '/');
		if (!p) return xstrdup(".");
		if (p == buf) return xstrdup("/");
		return xstrndup(buf, (size_t)(p - buf));
	}
	if (!getcwd(buf, sizeof buf)) return xstrdup(".");
	return xstrdup(buf);
#endif
}

char *chtui_realpath(const char *p, char *out)
{
#ifdef _WIN32
	char tmp[4096];
	char *q;

	snprintf(tmp, sizeof tmp, "%s", p);
	for (q = tmp; *q; q++)
		if (*q == '\\') *q = '/';
	if (!_fullpath(out, tmp, 4096)) return NULL;
	for (q = out; *q; q++)
		if (*q == '\\') *q = '/';
	return out;
#else
	return realpath(p, out);
#endif
}

/* 模板末尾的 XXXXXX 换成随机串，O_EXCL 打开 */
int chtui_mkstemp(char *tmpl)
{
	size_t n = strlen(tmpl);
	int tries;

	if (n < 6 || strcmp(tmpl + n - 6, "XXXXXX")) {
		errno = EINVAL;
		return -1;
	}
	for (tries = 0; tries < 4096; tries++) {
		unsigned long v = (unsigned long)chtui_now_ms();
		int i, fd;
#ifdef _WIN32
		v ^= ((unsigned long)_getpid() << 16) ^ GetCurrentThreadId();
#else
		v ^= ((unsigned long)getpid() << 16);
#endif
		v = v * 2654435761UL + (unsigned long)tries * 40503UL;
		for (i = 0; i < 6; i++) {
			static const char hx[] = "abcdefghijklmnopqrstuvwxyz0123456789";
			tmpl[n - 6 + i] = hx[(v >> (i * 5)) % 36];
		}
#ifdef _WIN32
		fd = _open(tmpl, _O_RDWR | _O_CREAT | _O_EXCL | _O_BINARY, _S_IREAD | _S_IWRITE);
#else
		fd = open(tmpl, O_RDWR | O_CREAT | O_EXCL, 0600);
#endif
		if (fd >= 0) return fd;
		if (errno != EEXIST) return -1;
	}
	errno = EEXIST;
	return -1;
}

int chtui_rename_replace(const char *from, const char *to)
{
#ifdef _WIN32
	if (MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) return 0;
	errno = EACCES;
	return -1;
#else
	return rename(from, to);
#endif
}

int chtui_fsync(int fd)
{
#ifdef _WIN32
	return _commit(fd);
#else
	return fsync(fd);
#endif
}

struct tm *chtui_localtime_r(const time_t *t, struct tm *out)
{
#ifdef _WIN32
	/* 不用 MSVC 的 localtime_s（各家参数顺序还不一样），单线程检查用 localtime 够了 */
	{
		struct tm *p = localtime(t);

		if (!p) return NULL;
		*out = *p;
		return out;
	}
#else
	return localtime_r(t, out);
#endif
}

long chtui_getline(char **lineptr, size_t *n, FILE *fp)
{
#ifdef _WIN32
	size_t len = 0;
	int c;
	char *buf;

	if (!lineptr || !n || !fp) return -1;
	if (!*lineptr || *n == 0) {
		*n = 128;
		*lineptr = xmalloc(*n);
	}
	buf = *lineptr;
	while ((c = fgetc(fp)) != EOF) {
		if (len + 2 > *n) {
			*n = *n * 2 + 64;
			buf = xrealloc(buf, *n);
			*lineptr = buf;
		}
		buf[len++] = (char)c;
		if (c == '\n') break;
	}
	if (len == 0) return -1;
	buf[len] = 0;
	return (long)len;
#else
	return getline(lineptr, n, fp);
#endif
}
