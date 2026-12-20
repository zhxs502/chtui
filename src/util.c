#include "util.h"

#include <stdarg.h>

void *xmalloc(size_t n)
{
	void *p = malloc(n ? n : 1);
	if (!p) die("内存不足：申请 %zu 字节", n);
	return p;
}

void *xrealloc(void *p, size_t n)
{
	void *q = realloc(p, n ? n : 1);
	if (!q) die("内存不足：重分配到 %zu 字节", n);
	return q;
}

char *xstrdup(const char *s)
{
	return xstrndup(s, strlen(s));
}

char *xstrndup(const char *s, size_t n)
{
	char *p = xmalloc(n + 1);
	memcpy(p, s, n);
	p[n] = 0;
	return p;
}

static char *xvasprintf(const char *fmt, va_list ap)
{
	va_list aq;
	int n;

	va_copy(aq, ap);
	n = vsnprintf(NULL, 0, fmt, aq);
	va_end(aq);
	if (n < 0) die("格式化失败");
	char *p = xmalloc((size_t)n + 1);
	vsnprintf(p, (size_t)n + 1, fmt, ap);
	return p;
}

char *xasprintf(const char *fmt, ...)
{
	va_list ap;
	char *p;

	va_start(ap, fmt);
	p = xvasprintf(fmt, ap);
	va_end(ap);
	return p;
}

void bstr_init(bstr *b)
{
	b->s = NULL;
	b->len = b->cap = 0;
}

void bstr_free(bstr *b)
{
	free(b->s);
	bstr_init(b);
}

void bstr_reset(bstr *b)
{
	b->len = 0;
	if (b->s) b->s[0] = 0;
}

void bstr_reserve(bstr *b, size_t extra)
{
	size_t need = b->len + extra + 1;

	if (need <= b->cap) return;
	while (b->cap < need) b->cap = b->cap ? b->cap * 2 : 64;
	b->s = xrealloc(b->s, b->cap);
}

void bstr_addn(bstr *b, const void *p, size_t n)
{
	bstr_reserve(b, n);
	memcpy(b->s + b->len, p, n);
	b->len += n;
	b->s[b->len] = 0;
}

void bstr_addc(bstr *b, char c)
{
	bstr_reserve(b, 1);
	b->s[b->len++] = c;
	b->s[b->len] = 0;
}

void bstr_adds(bstr *b, const char *s)
{
	bstr_addn(b, s, strlen(s));
}

void bstr_addf(bstr *b, const char *fmt, ...)
{
	va_list ap;
	char *p;

	va_start(ap, fmt);
	p = xvasprintf(fmt, ap);
	va_end(ap);
	bstr_adds(b, p);
	free(p);
}

char *bstr_steal(bstr *b)
{
	char *p = b->s ? b->s : xstrdup("");

	bstr_init(b);
	return p;
}

void die(const char *fmt, ...)
{
	va_list ap;

	va_start(ap, fmt);
	fputs("chtui: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(1);
}