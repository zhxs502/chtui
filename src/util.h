#ifndef UTIL_H
#define UTIL_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 可变长字符串 */
typedef struct {
	char *s;
	size_t len, cap;
} bstr;

void *xmalloc(size_t n);
void *xrealloc(void *p, size_t n);
char *xstrdup(const char *s);
char *xstrndup(const char *s, size_t n);
char *xasprintf(const char *fmt, ...);

void bstr_init(bstr *b);
void bstr_free(bstr *b);
void bstr_reset(bstr *b);
void bstr_reserve(bstr *b, size_t extra);
void bstr_addn(bstr *b, const void *p, size_t n);
void bstr_addc(bstr *b, char c);
void bstr_adds(bstr *b, const char *s);
void bstr_addf(bstr *b, const char *fmt, ...);
char *bstr_steal(bstr *b);

void die(const char *fmt, ...);

#endif