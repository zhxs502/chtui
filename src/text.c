#include "text.h"

#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "md.h"

int u8_decode(const char *s, size_t n, uint32_t *cp)
{
	const unsigned char *p = (const unsigned char *)s;
	uint32_t c;
	int need, i;

	if (n == 0) {
		*cp = 0;
		return 0;
	}
	if (p[0] < 0x80) {
		*cp = p[0];
		return 1;
	}
	if ((p[0] & 0xE0) == 0xC0) {
		c = p[0] & 0x1F;
		need = 1;
	} else if ((p[0] & 0xF0) == 0xE0) {
		c = p[0] & 0x0F;
		need = 2;
	} else if ((p[0] & 0xF8) == 0xF0) {
		c = p[0] & 0x07;
		need = 3;
	} else {
		*cp = 0xFFFD;
		return 1;
	}
	if ((size_t)need >= n) {
		*cp = 0xFFFD;
		return 1;
	}
	for (i = 1; i <= need; i++) {
		if ((p[i] & 0xC0) != 0x80) {
			*cp = 0xFFFD;
			return 1;
		}
		c = (c << 6) | (p[i] & 0x3F);
	}
	*cp = c;
	return need + 1;
}

#ifdef _WIN32
/* MinGW 的 wchar_t 只有 16 位，wcwidth 处理不了 emoji；Windows 控制台里自己算。
 * 大致按 Unicode EastAsianWidth 的 W/F 区段。 */
static int cp_is_zero(uint32_t cp)
{
	if (cp == 0 || cp == 0x200B || cp == 0x200D || cp == 0xFE0F) return 1;
	if (cp < 32 || (cp >= 0x7f && cp < 0xa0)) return 1;
	if ((cp >= 0x0300 && cp <= 0x036F) || (cp >= 0x1AB0 && cp <= 0x1AFF) ||
	    (cp >= 0x1DC0 && cp <= 0x1DFF) || (cp >= 0x20D0 && cp <= 0x20FF) ||
	    (cp >= 0xFE20 && cp <= 0xFE2F) || (cp >= 0xFE00 && cp <= 0xFE0F))
		return 1;
	return 0;
}

static int cp_is_wide(uint32_t cp)
{
	if (cp >= 0x1100 && (cp <= 0x115F || cp == 0x2329 || cp == 0x232A ||
			     (cp >= 0x231A && cp <= 0x231B) || (cp >= 0x23E9 && cp <= 0x23EC) ||
			     cp == 0x23F0 || cp == 0x23F3 || (cp >= 0x25FD && cp <= 0x25FE) ||
			     (cp >= 0x2614 && cp <= 0x2615) || (cp >= 0x2648 && cp <= 0x2653) ||
			     cp == 0x267F || cp == 0x2693 || cp == 0x26A1 || (cp >= 0x26AA && cp <= 0x26AB) ||
			     (cp >= 0x26BD && cp <= 0x26BE) || (cp >= 0x26C4 && cp <= 0x26C5) ||
			     cp == 0x26CE || cp == 0x26D4 || cp == 0x26EA || (cp >= 0x26F2 && cp <= 0x26F3) ||
			     cp == 0x26F5 || cp == 0x26FA || cp == 0x26FD || cp == 0x2705 ||
			     (cp >= 0x270A && cp <= 0x270B) || cp == 0x2728 || cp == 0x274C || cp == 0x274E ||
			     (cp >= 0x2753 && cp <= 0x2755) || cp == 0x2757 || (cp >= 0x2795 && cp <= 0x2797) ||
			     cp == 0x27B0 || cp == 0x27BF || (cp >= 0x2B1B && cp <= 0x2B1C) || cp == 0x2B50 ||
			     cp == 0x2B55 || (cp >= 0x2E80 && cp <= 0xA4CF && cp != 0x303F) ||
			     (cp >= 0xAC00 && cp <= 0xD7A3) || (cp >= 0xF900 && cp <= 0xFAFF) ||
			     (cp >= 0xFE10 && cp <= 0xFE19) || (cp >= 0xFE30 && cp <= 0xFE6F) ||
			     (cp >= 0xFF00 && cp <= 0xFF60) || (cp >= 0xFFE0 && cp <= 0xFFE6) ||
			     (cp >= 0x1F000 && cp <= 0x1FAFF) || (cp >= 0x20000 && cp <= 0x3FFFD)))
		return 1;
	return 0;
}
#endif

int u8_width(uint32_t cp)
{
#ifdef _WIN32
	if (cp_is_zero(cp)) return 0;
	return cp_is_wide(cp) ? 2 : 1;
#else
	int w;

	if (cp == 0) return 0;
	if (cp < 32 || (cp >= 0x7f && cp < 0xa0)) return 0;
	w = wcwidth((wchar_t)cp);
	if (w < 0) return 1;
	return w;
#endif
}

int u8_len(const char *s)
{
	int n = 0;
	size_t i = 0, len = strlen(s);

	while (i < len) {
		uint32_t cp;
		int k = u8_decode(s + i, len - i, &cp);

		if (k <= 0) break;
		i += (size_t)k;
		n++;
	}
	return n;
}

size_t u8_prev(const char *s, size_t i)
{
	if (i == 0) return 0;
	i--;
	while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) i--;
	return i;
}

/* ---------- mline ---------- */

void mline_init(mline *l)
{
	memset(l, 0, sizeof *l);
}

void mline_free(mline *l)
{
	int i;

	for (i = 0; i < l->n; i++) free(l->r[i].s);
	free(l->r);
	memset(l, 0, sizeof *l);
}

void mline_push(mline *l, const char *s, size_t n, int st)
{
	if (!s || !n) return;
	if (l->n && l->r[l->n - 1].st == st) {
		/* 同样式就接在后面，省得一行里碎成几百段 */
		run *r = &l->r[l->n - 1];
		size_t old = strlen(r->s);

		r->s = xrealloc(r->s, old + n + 1);
		memcpy(r->s + old, s, n);
		r->s[old + n] = 0;
		return;
	}
	if (l->n == l->cap) {
		l->cap = l->cap ? l->cap * 2 : 8;
		l->r = xrealloc(l->r, (size_t)l->cap * sizeof *l->r);
	}
	l->r[l->n].s = xstrndup(s, n);
	l->r[l->n].st = st;
	l->n++;
}

void mline_addto(mline *dst, const mline *src)
{
	int i;

	for (i = 0; i < src->n; i++) mline_push(dst, src->r[i].s, strlen(src->r[i].s), src->r[i].st);
}

int mline_width(const mline *l)
{
	int w = 0, i;
	size_t p, n;

	for (i = 0; i < l->n; i++) {
		n = strlen(l->r[i].s);
		for (p = 0; p < n;) {
			uint32_t cp;
			int k = u8_decode(l->r[i].s + p, n - p, &cp);

			if (k <= 0) break;
			w += u8_width(cp);
			p += (size_t)k;
		}
	}
	return w;
}

/* ---------- transcript ---------- */

static void push_log(transcript *t, const mline *ln)
{
	if (t->nlog == t->caplog) {
		t->caplog = t->caplog ? t->caplog * 2 : 64;
		t->log = xrealloc(t->log, (size_t)t->caplog * sizeof *t->log);
	}
	mline_init(&t->log[t->nlog]);
	mline_addto(&t->log[t->nlog], ln);
	t->nlog++;
	t->dirty = 1;
}

static void emit_log(void *ud, const mline *ln)
{
	push_log((transcript *)ud, ln);
}

void tr_init(transcript *t, int width)
{
	memset(t, 0, sizeof *t);
	t->width = width > 0 ? width : 80;
	t->md = md_new(t->width);
	bstr_init(&t->plain);
	t->dirty = 1;
}

void tr_clear(transcript *t)
{
	int i;

	for (i = 0; i < t->nlog; i++) mline_free(&t->log[i]);
	t->nlog = 0;
	for (i = 0; i < t->ndisp; i++) mline_free(&t->disp[i]);
	t->ndisp = 0;
	bstr_reset(&t->plain);
	md_reset(t->md);
	t->dirty = 1;
}

void tr_free(transcript *t)
{
	int i;

	for (i = 0; i < t->nlog; i++) mline_free(&t->log[i]);
	free(t->log);
	for (i = 0; i < t->ndisp; i++) mline_free(&t->disp[i]);
	free(t->disp);
	bstr_free(&t->plain);
	md_free(t->md);
	memset(t, 0, sizeof *t);
}

static void flush_plain(transcript *t)
{
	if (!t->plain.len) return;
	{
		mline ln;

		mline_init(&ln);
		mline_push(&ln, t->plain.s, t->plain.len, t->plain_st);
		push_log(t, &ln);
		mline_free(&ln);
	}
	bstr_reset(&t->plain);
}

void tr_add(transcript *t, const char *s, size_t n, int st)
{
	if (!s || !n) return;
	if (st & RS_TEXT) {
		flush_plain(t);
		md_feed(t->md, s, n, emit_log, t);
		return;
	}
	if (t->plain.len && t->plain_st != st) flush_plain(t);
	t->plain_st = st;
	{
		size_t i = 0;

		while (i < n) {
			const char *nl = memchr(s + i, '\n', n - i);

			if (!nl) {
				bstr_addn(&t->plain, s + i, n - i);
				break;
			}
			bstr_addn(&t->plain, s + i, (size_t)(nl - (s + i)));
			flush_plain(t);
			i = (size_t)(nl - s) + 1;
		}
	}
}

void tr_flush(transcript *t)
{
	flush_plain(t);
	md_flush(t->md, emit_log, t);
	t->dirty = 1;
}

static void push_disp(transcript *t, mline *cur)
{
	if (t->ndisp == t->capdisp) {
		t->capdisp = t->capdisp ? t->capdisp * 2 : 128;
		t->disp = xrealloc(t->disp, (size_t)t->capdisp * sizeof *t->disp);
	}
	t->disp[t->ndisp++] = *cur;
	mline_init(cur);
}

static void wrap_one(transcript *t, const mline *src)
{
	mline cur;
	int col = 0, i;
	bstr buf;
	int buf_st;

	mline_init(&cur);
	bstr_init(&buf);
	buf_st = 0;

	for (i = 0; i < src->n; i++) {
		size_t p = 0, n = strlen(src->r[i].s);

		if (buf.len && buf_st != src->r[i].st) {
			mline_push(&cur, buf.s, buf.len, buf_st);
			bstr_reset(&buf);
		}
		buf_st = src->r[i].st;
		while (p < n) {
			uint32_t cp;
			int k = u8_decode(src->r[i].s + p, n - p, &cp);
			int w;

			if (k <= 0) break;
			w = u8_width(cp);
			if (col + w > t->width && col > 0) {
				if (buf.len) {
					mline_push(&cur, buf.s, buf.len, buf_st);
					bstr_reset(&buf);
				}
				push_disp(t, &cur);
				col = 0;
			}
			bstr_addn(&buf, src->r[i].s + p, (size_t)k);
			col += w;
			p += (size_t)k;
		}
		if (buf.len) {
			mline_push(&cur, buf.s, buf.len, buf_st);
			bstr_reset(&buf);
		}
	}
	if (cur.n) push_disp(t, &cur);
	else if (t->ndisp == 0 && t->nlog <= 1) push_disp(t, &cur); /* 空行也要占一行 */
	mline_free(&cur);
	bstr_free(&buf);
}

void tr_rewrap(transcript *t)
{
	int i;

	if (!t->dirty) return;
	for (i = 0; i < t->ndisp; i++) mline_free(&t->disp[i]);
	t->ndisp = 0;
	for (i = 0; i < t->nlog; i++) wrap_one(t, &t->log[i]);
	if (t->ndisp == 0) {
		mline e;

		mline_init(&e);
		if (t->ndisp == t->capdisp) {
			t->capdisp = t->capdisp ? t->capdisp * 2 : 128;
			t->disp = xrealloc(t->disp, (size_t)t->capdisp * sizeof *t->disp);
		}
		t->disp[t->ndisp++] = e;
	}
	t->dirty = 0;
}