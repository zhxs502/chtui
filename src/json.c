/* jsmn 的实现只能落在一个 TU 里，所以先整个吃进来，再 include json.h
 * （json.h 里那段声明会因为 JSMN_H 已定义而被跳过） */
#define JSMN_STRICT
#define JSMN_PARENT_LINKS
#include "jsmn.h"

#include "json.h"

int jdoc_parse(jdoc *d, const char *js, size_t len)
{
	jsmn_parser p;
	int cap = 128, n;

	d->js = NULL;
	d->jslen = 0;
	d->t = NULL;
	d->n = 0;
	if (len == 0 || len > 0x7FFFFFFFu) return -1;
	for (;;) {
		jsmntok_t *t = xmalloc(sizeof(*t) * (size_t)cap);

		jsmn_init(&p);
		n = jsmn_parse(&p, js, len, t, (unsigned)cap);
		if (n >= 1) {
			d->t = t;
			d->n = n;
			break;
		}
		free(t);
		if (n != JSMN_ERROR_NOMEM) return -1;
		cap *= 2;
		if (cap > (1 << 22)) return -1;
	}
	d->js = xstrndup(js, len);
	d->jslen = len;
	return 0;
}

void jdoc_free(jdoc *d)
{
	free(d->js);
	free(d->t);
	d->js = NULL;
	d->t = NULL;
	d->n = 0;
	d->jslen = 0;
}

const jsmntok_t *jt_skip(const jsmntok_t *t)
{
	const jsmntok_t *p = t + 1;
	int i;

	if (t->type == JSMN_OBJECT) {
		for (i = 0; i < t->size; i++) {
			p = jt_skip(p);
			p = jt_skip(p);
		}
	} else if (t->type == JSMN_ARRAY) {
		for (i = 0; i < t->size; i++) p = jt_skip(p);
	}
	return p;
}

int jt_is(const jsmntok_t *t, jsmntype_t ty)
{
	return t && t->type == ty;
}

int jt_eq(const char *js, const jsmntok_t *t, const char *lit)
{
	size_t n;

	if (!t || t->type != JSMN_STRING) return 0;
	n = strlen(lit);
	return (size_t)(t->end - t->start) == n && !memcmp(js + t->start, lit, n);
}

char *jt_dup(const char *js, const jsmntok_t *t)
{
	bstr b;

	if (!t) return NULL;
	bstr_init(&b);
	json_unescape(&b, js + t->start, (size_t)(t->end - t->start));
	if (!b.s) return xstrdup("");
	return bstr_steal(&b);
}

long jt_int(const char *js, const jsmntok_t *t, long def)
{
	char buf[32];
	size_t n;

	if (!t || t->type != JSMN_PRIMITIVE) return def;
	n = (size_t)(t->end - t->start);
	if (n == 0 || n >= sizeof buf) return def;
	memcpy(buf, js + t->start, n);
	buf[n] = 0;
	return strtol(buf, NULL, 10);
}

double jt_num(const char *js, const jsmntok_t *t, double def)
{
	char buf[64];
	size_t n;

	if (!t || t->type != JSMN_PRIMITIVE) return def;
	n = (size_t)(t->end - t->start);
	if (n == 0 || n >= sizeof buf) return def;
	memcpy(buf, js + t->start, n);
	buf[n] = 0;
	return strtod(buf, NULL);
}

int jt_bool(const char *js, const jsmntok_t *t, int def)
{
	if (!t || t->type != JSMN_PRIMITIVE) return def;
	if (t->end - t->start == 4 && !memcmp(js + t->start, "true", 4)) return 1;
	if (t->end - t->start == 5 && !memcmp(js + t->start, "false", 5)) return 0;
	return def;
}

const jsmntok_t *jo_get(const char *js, const jsmntok_t *obj, const char *key)
{
	const jsmntok_t *p;
	int i;

	if (!obj || obj->type != JSMN_OBJECT) return NULL;
	p = obj + 1;
	for (i = 0; i < obj->size; i++) {
		const jsmntok_t *v;

		if (jt_eq(js, p, key)) return p + 1;
		p = jt_skip(p);   /* 键 */
		v = p;
		p = jt_skip(v);   /* 值 */
	}
	return NULL;
}

int ja_len(const jsmntok_t *arr)
{
	return arr && arr->type == JSMN_ARRAY ? arr->size : -1;
}

const jsmntok_t *ja_get(const jsmntok_t *arr, int i)
{
	const jsmntok_t *p;

	if (!arr || arr->type != JSMN_ARRAY || i < 0 || i >= arr->size) return NULL;
	p = arr + 1;
	while (i-- > 0) p = jt_skip(p);
	return p;
}

/* ---- 转义 ---- */

static void utf8_put(bstr *b, unsigned cp)
{
	if (cp < 0x80) {
		bstr_addc(b, (char)cp);
	} else if (cp < 0x800) {
		bstr_addc(b, (char)(0xC0 | (cp >> 6)));
		bstr_addc(b, (char)(0x80 | (cp & 0x3F)));
	} else if (cp < 0x10000) {
		bstr_addc(b, (char)(0xE0 | (cp >> 12)));
		bstr_addc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
		bstr_addc(b, (char)(0x80 | (cp & 0x3F)));
	} else {
		bstr_addc(b, (char)(0xF0 | (cp >> 18)));
		bstr_addc(b, (char)(0x80 | ((cp >> 12) & 0x3F)));
		bstr_addc(b, (char)(0x80 | ((cp >> 6) & 0x3F)));
		bstr_addc(b, (char)(0x80 | (cp & 0x3F)));
	}
}

static int hexval(int c)
{
	if (c >= '0' && c <= '9') return c - '0';
	if (c >= 'a' && c <= 'f') return c - 'a' + 10;
	if (c >= 'A' && c <= 'F') return c - 'A' + 10;
	return -1;
}

void json_unescape(bstr *b, const char *s, size_t n)
{
	size_t i;

	bstr_reserve(b, n);
	/* 必须立刻写 NUL：n == 0 时下面的循环一次都不跑，缓冲区是未初始化的，
	 * 调用方（jt_dup）会拿到一个没有结尾的字符串。 */
	b->s[b->len] = 0;
	for (i = 0; i < n; i++) {
		int k;

		if (s[i] != '\\') {
			bstr_addc(b, s[i]);
			continue;
		}
		if (++i >= n) break;
		switch (s[i]) {
		case '"': bstr_addc(b, '"'); break;
		case '\\': bstr_addc(b, '\\'); break;
		case '/': bstr_addc(b, '/'); break;
		case 'b': bstr_addc(b, '\b'); break;
		case 'f': bstr_addc(b, '\f'); break;
		case 'n': bstr_addc(b, '\n'); break;
		case 'r': bstr_addc(b, '\r'); break;
		case 't': bstr_addc(b, '\t'); break;
		case 'u': {
			unsigned cp = 0;

			if (i + 4 >= n) return;
			for (k = 1; k <= 4; k++) {
				int h = hexval((unsigned char)s[i + k]);

				if (h < 0) return;
				cp = cp * 16 + (unsigned)h;
			}
			i += 4;
			/* 代理对 \uD800-\uDBFF + \uDC00-\uDFFF */
			if (cp >= 0xD800 && cp <= 0xDBFF && i + 6 < n && s[i + 1] == '\\' &&
			    s[i + 2] == 'u') {
				unsigned lo = 0;
				int ok = 1;

				for (k = 3; k <= 6; k++) {
					int h = hexval((unsigned char)s[i + k]);

					if (h < 0) { ok = 0; break; }
					lo = lo * 16 + (unsigned)h;
				}
				if (ok && lo >= 0xDC00 && lo <= 0xDFFF) {
					cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
					i += 6;
				}
			}
			utf8_put(b, cp);
			break;
		}
		default: bstr_addc(b, s[i]); break;
		}
	}
}

void json_escape(bstr *b, const char *s)
{
	static const char hx[] = "0123456789abcdef";

	for (; *s; s++) {
		unsigned char c = (unsigned char)*s;

		switch (c) {
		case '"': bstr_adds(b, "\\\""); break;
		case '\\': bstr_adds(b, "\\\\"); break;
		case '\n': bstr_adds(b, "\\n"); break;
		case '\r': bstr_adds(b, "\\r"); break;
		case '\t': bstr_adds(b, "\\t"); break;
		case '\b': bstr_adds(b, "\\b"); break;
		case '\f': bstr_adds(b, "\\f"); break;
		default:
			if (c < 0x20) {
				bstr_adds(b, "\\u00");
				bstr_addc(b, hx[c >> 4]);
				bstr_addc(b, hx[c & 15]);
			} else {
				bstr_addc(b, (char)c); /* UTF-8 原样透传 */
			}
		}
	}
}

void jw_str(bstr *b, const char *s)
{
	bstr_addc(b, '"');
	json_escape(b, s ? s : "");
	bstr_addc(b, '"');
}

void jw_kv(bstr *b, const char *k, const char *v)
{
	size_t i;

	for (i = b->len; i > 0; i--) {
		char c = b->s[i - 1];

		if (c == ' ' || c == '\n' || c == '\t') continue;
		if (c != '{' && c != ',') bstr_addc(b, ',');
		break;
	}
	jw_str(b, k);
	bstr_addc(b, ':');
	jw_str(b, v);
}