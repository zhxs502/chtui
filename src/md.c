#include "md.h"

#include <stdlib.h>
#include <string.h>

#define MAXCOL 16
#define MAXROWS 400
#define MAXFENCE 8

typedef struct {
	char *cell[MAXCOL];
	int ncell;
	int is_sep;
} trow;

struct md_state {
	int width;
	bstr pending;
	int in_fence;
	char fence[MAXFENCE];
	trow *rows;
	int nrows, caprows;
};

md_state *md_new(int width)
{
	md_state *m = xmalloc(sizeof *m);

	memset(m, 0, sizeof *m);
	m->width = width > 0 ? width : 80;
	bstr_init(&m->pending);
	return m;
}

void md_free(md_state *m)
{
	int i, j;

	if (!m) return;
	bstr_free(&m->pending);
	for (i = 0; i < m->nrows; i++)
		for (j = 0; j < m->rows[i].ncell; j++) free(m->rows[i].cell[j]);
	free(m->rows);
	free(m);
}

void md_set_width(md_state *m, int width)
{
	if (width > 0) m->width = width;
}

static void md_clear_rows(md_state *m)
{
	int i, j;

	for (i = 0; i < m->nrows; i++)
		for (j = 0; j < m->rows[i].ncell; j++) free(m->rows[i].cell[j]);
	m->nrows = 0;
}

void md_reset(md_state *m)
{
	bstr_reset(&m->pending);
	m->in_fence = 0;
	md_clear_rows(m);
}

/* ---------- 小工具 ---------- */

static void trim(const char *s, size_t n, size_t *a, size_t *b)
{
	size_t i = 0, j = n;

	while (i < j && (s[i] == ' ' || s[i] == '\t' || s[i] == '\r')) i++;
	while (j > i && (s[j - 1] == ' ' || s[j - 1] == '\t' || s[j - 1] == '\r')) j--;
	*a = i;
	*b = j;
}

static int starts(const char *s, size_t n, const char *lit)
{
	size_t k = strlen(lit);

	return n >= k && !memcmp(s, lit, k);
}

static int is_rule(const char *s, size_t n)
{
	size_t i, cnt = 0;
	char c = 0;

	for (i = 0; i < n; i++) {
		if (s[i] == ' ' || s[i] == '\t') continue;
		if (!c) {
			if (s[i] != '-' && s[i] != '*' && s[i] != '_') return 0;
			c = s[i];
		}
		if (s[i] != c) return 0;
		cnt++;
	}
	return cnt >= 3;
}

static int is_fence(const char *s, size_t n, char *out, size_t outsz)
{
	size_t i = 0, k;

	while (i < n && s[i] == ' ') i++;
	if (i + 3 > n) return 0;
	if (!starts(s + i, n - i, "```") && !starts(s + i, n - i, "~~~")) return 0;
	k = (s[i] == '`') ? 3 : 3;
	if (outsz) {
		snprintf(out, outsz, "%.*s", (int)k, s + i);
	}
	for (; i < n; i++)
		if (s[i] != '`' && s[i] != '~' && s[i] != ' ' && s[i] != '\t' && s[i] != '\r')
			return 0; /* 围栏后面跟了别的东西（比如语言名）也算开头 */
	return 1;
}

static int is_fence_open(const char *s, size_t n, char *out, size_t outsz)
{
	size_t i = 0;

	while (i < n && s[i] == ' ') i++;
	if (i + 3 > n) return 0;
	if (!starts(s + i, n - i, "```") && !starts(s + i, n - i, "~~~")) return 0;
	if (outsz) snprintf(out, outsz, "%c%c%c", s[i], s[i], s[i]);
	return 1;
}

/* ---------- 行内 ---------- */

static void flush_buf(mline *out, bstr *b, int st)
{
	if (b->len) {
		mline_push(out, b->s, b->len, st);
		bstr_reset(b);
	}
}

/* 找闭合标记；返回闭合处下标，找不到返回 n */
static size_t find_close(const char *s, size_t n, size_t from, const char *mark)
{
	size_t k = strlen(mark), i;

	for (i = from; i + k <= n; i++)
		if (!memcmp(s + i, mark, k)) return i;
	return n;
}

static void inline_push(mline *out, const char *s, size_t n, int base)
{
	size_t i = 0;
	bstr buf;

	bstr_init(&buf);
	while (i < n) {
		/* 行内代码 */
		if (s[i] == '`') {
			size_t j = find_close(s, n, i + 1, "`");

			if (j < n) {
				flush_buf(out, &buf, base);
				mline_push(out, s + i + 1, j - i - 1, base | RS_CODE);
				i = j + 1;
				continue;
			}
		}
		/* 粗体（*** 当粗斜体处理） */
		if (n - i >= 3 && !memcmp(s + i, "***", 3)) {
			size_t j = find_close(s, n, i + 3, "***");

			if (j < n) {
				flush_buf(out, &buf, base);
				mline_push(out, s + i + 3, j - i - 3, base | RS_BOLD | RS_ITAL);
				i = j + 3;
				continue;
			}
		}
		if (n - i >= 2 && !memcmp(s + i, "**", 2)) {
			size_t j = find_close(s, n, i + 2, "**");

			if (j < n) {
				flush_buf(out, &buf, base);
				mline_push(out, s + i + 2, j - i - 2, base | RS_BOLD);
				i = j + 2;
				continue;
			}
		}
		if (n - i >= 2 && !memcmp(s + i, "~~", 2)) {
			size_t j = find_close(s, n, i + 2, "~~");

			if (j < n) {
				flush_buf(out, &buf, base);
				mline_push(out, s + i + 2, j - i - 2, base | RS_STRIKE);
				i = j + 2;
				continue;
			}
		}
		if (s[i] == '*' || s[i] == '_') {
			char mark[2] = {s[i], 0};
			size_t j = (i + 1 < n && s[i + 1] == s[i]) ? n : find_close(s, n, i + 1, mark);

			if (j < n && j > i + 1) {
				flush_buf(out, &buf, base);
				mline_push(out, s + i + 1, j - i - 1, base | RS_ITAL);
				i = j + 1;
				continue;
			}
		}
		/* 链接 [文字](url) */
		if (s[i] == '[') {
			size_t r = find_close(s, n, i + 1, "]");

			if (r + 1 < n && s[r + 1] == '(') {
				size_t e = find_close(s, n, r + 2, ")");

				if (e < n) {
					flush_buf(out, &buf, base);
					mline_push(out, s + i + 1, r - i - 1, base | RS_LINK);
					mline_push(out, " (", 2, base | RS_DIM);
					mline_push(out, s + r + 2, e - r - 2, base | RS_DIM);
					mline_push(out, ")", 1, base | RS_DIM);
					i = e + 1;
					continue;
				}
			}
		}
		bstr_addc(&buf, s[i]);
		i++;
	}
	flush_buf(out, &buf, base);
	bstr_free(&buf);
}

/* ---------- 表格 ---------- */

static int is_table_row(const char *s, size_t n)
{
	size_t a, b, i;

	trim(s, n, &a, &b);
	if (b - a < 2) return 0;
	if (s[a] != '|') return 0;
	for (i = a + 1; i < b; i++)
		if (s[i] == '|') return 1;
	return 0;
}

static int cell_is_sep(const char *s, size_t n)
{
	size_t i = 0, dash = 0;

	while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
	if (i < n && s[i] == ':') i++;
	while (i < n && s[i] == '-') {
		i++;
		dash++;
	}
	if (dash < 1) return 0;
	if (i < n && s[i] == ':') i++;
	while (i < n && (s[i] == ' ' || s[i] == '\t')) i++;
	return i == n;
}

static int row_add(md_state *m, const char *s, size_t n)
{
	size_t a, b, i, start;
	trow *r;

	trim(s, n, &a, &b);
	if (m->nrows == m->caprows) {
		m->caprows = m->caprows ? m->caprows * 2 : 16;
		m->rows = xrealloc(m->rows, (size_t)m->caprows * sizeof *m->rows);
	}
	r = &m->rows[m->nrows];
	memset(r, 0, sizeof *r);
	/* 去掉首尾的 | 再按 | 切 */
	start = a;
	while (start < b && s[start] == '|') start++;
	i = start;
	while (i < b && r->ncell < MAXCOL) {
		size_t e = i;

		while (e < b && s[e] != '|') e++;
		{
			size_t ca, cb;

			trim(s + i, e - i, &ca, &cb);
			r->cell[r->ncell++] = xstrndup(s + i + ca, cb - ca);
		}
		i = e + 1;
	}
	/* 全是分隔符的行 */
	r->is_sep = r->ncell > 0;
	for (i = 0; i < (size_t)r->ncell; i++)
		if (!cell_is_sep(r->cell[i], strlen(r->cell[i]))) r->is_sep = 0;
	m->nrows++;
	return 1;
}


/* 按显示宽度截断一段已解析好的行（收在字符边界上），超出就补省略号 */
static void ml_cut(mline *l, int maxw)
{
	mline o;
	int i, col = 0, dropped = 0;

	if (mline_width(l) <= maxw) return;
	mline_init(&o);
	for (i = 0; i < l->n && !dropped; i++) {
		const char *s = l->r[i].s;
		size_t n = strlen(s), p = 0;
		int st = l->r[i].st;

		while (p < n) {
			uint32_t cp;
			int k = u8_decode(s + p, n - p, &cp);
			int cw;

			if (k <= 0) break;
			cw = u8_width(cp);
			if (col + cw > maxw - 1) { /* 留一列给 … */
				mline_push(&o, s, p, st);
				dropped = 1;
				break;
			}
			col += cw;
			p += (size_t)k;
		}
		if (!dropped) mline_push(&o, s, n, st);
	}
	mline_push(&o, "\xe2\x80\xa6", 3, l->n ? l->r[l->n - 1].st : 0); /* … */
	mline_free(l);
	*l = o;
}

/* 把一行 cell 摆成对齐的显示行 */
static void emit_table(md_state *m, md_emit_fn emit, void *ud)
{
	int w[MAXCOL] = {0};
	int align[MAXCOL] = {0}; /* 0 左 1 右 2 中 */
	int ncol = 0, i, j, total;
	int hdr = -1, sep = -1;

	if (!m->nrows) return;
	for (i = 0; i < m->nrows; i++) {
		if (m->rows[i].ncell > ncol) ncol = m->rows[i].ncell;
		if (m->rows[i].is_sep && sep < 0) sep = i;
	}
	if (sep == 0) {
		md_clear_rows(m);
		return;
	}
	if (sep > 0) hdr = sep - 1;
	if (sep > 0 && m->rows[sep].ncell == ncol) {
		for (i = 0; i < ncol; i++) {
			const char *c = m->rows[sep].cell[i];
			size_t l = strlen(c), a2 = 0, b2 = l;

			trim(c, l, &a2, &b2);
			if (b2 > a2 && c[b2 - 1] == ':' && c[a2] == ':') align[i] = 2;
			else if (b2 > a2 && c[b2 - 1] == ':') align[i] = 1;
		}
	}
	/* 量宽必须量「渲染之后」的宽度：**粗体**、`代码`、[文字](url) 里的标记
	   不会显示出来，按原文本量会把列算宽，表头就跟内容对不上了 */
	for (i = 0; i < m->nrows; i++) {
		int base = (hdr >= 0 && i == hdr) ? RS_BOLD : 0;

		if (m->rows[i].is_sep) continue;
		for (j = 0; j < m->rows[i].ncell; j++) {
			mline tmp;
			int w2;

			mline_init(&tmp);
			inline_push(&tmp, m->rows[i].cell[j], strlen(m->rows[i].cell[j]), base);
			w2 = mline_width(&tmp);
			if (w2 > w[j]) w[j] = w2;
			mline_free(&tmp);
		}
	}
	for (j = 0; j < ncol; j++) if (w[j] < 1) w[j] = 1;
	/* 总宽 = 每列 + 分隔符 " │ " 共 3 列 */
	for (;;) {
		int widest = 0;

		total = 0;
		for (j = 0; j < ncol; j++) total += w[j];
		total += 3 * (ncol - 1);
		if (total <= m->width) break;
		for (j = 1; j < ncol; j++)
			if (w[j] > w[widest]) widest = j;
		if (w[widest] <= 4) break;
		w[widest]--;
	}

	for (i = 0; i < m->nrows; i++) {
		mline ln;
		trow *r = &m->rows[i];

		if (r->is_sep) {
			mline_init(&ln);
			for (j = 0; j < ncol; j++) {
				int k;

				if (j) mline_push(&ln, "\xe2\x94\x80\xe2\x94\xbc\xe2\x94\x80", 9, RS_MARK); /* ─┼─ */
				for (k = 0; k < w[j]; k++) mline_push(&ln, "\xe2\x94\x80", 3, RS_MARK); /* ─ */
			}
			emit(ud, &ln);
			mline_free(&ln);
			continue;
		}
		mline_init(&ln);
		for (j = 0; j < ncol; j++) {
			const char *c = j < r->ncell ? r->cell[j] : "";
			/* 表头加粗 */
			int base = (hdr >= 0 && i == hdr) ? RS_BOLD : 0;
			mline cell;
			int cw, pad, left = 0, right, k;

			mline_init(&cell);
			inline_push(&cell, c, strlen(c), base);
			if (w[j] > 0) ml_cut(&cell, w[j]);
			cw = mline_width(&cell);
			pad = w[j] - cw;
			if (pad < 0) pad = 0;
			if (align[j] == 1) {
				left = pad;
			} else if (align[j] == 2) {
				left = pad / 2;
			}
			right = pad - left;
			if (j) mline_push(&ln, " \xe2\x94\x82 ", 5, RS_MARK); /* │ */
			if (left) {
				char sp[64];

				if (left > 63) left = 63;
				memset(sp, ' ', (size_t)left);
				mline_push(&ln, sp, (size_t)left, base);
			}
			for (k = 0; k < cell.n; k++)
				mline_push(&ln, cell.r[k].s, strlen(cell.r[k].s), cell.r[k].st);
			mline_free(&cell);
			if (right) {
				char sp[64];

				if (right > 63) right = 63;
				memset(sp, ' ', (size_t)right);
				mline_push(&ln, sp, (size_t)right, base);
			}
		}
		emit(ud, &ln);
		mline_free(&ln);
	}
	md_clear_rows(m);
}

/* ---------- 行 ---------- */

static void parse_line(md_state *m, const char *line, size_t len, md_emit_fn emit, void *ud)
{
	size_t a, b, i;
	mline ln;

	trim(line, len, &a, &b);

	if (m->in_fence) {
		char f[MAXFENCE];

		if (is_fence(line, len, f, sizeof f) && starts(line + a, b - a, m->fence)) {
			m->in_fence = 0;
			return;
		}
		if (m->in_fence == 1) { /* 普通代码块：原样吐 */
			mline_init(&ln);
			if (b > a) mline_push(&ln, line + a, b - a, RS_CODE);
			emit(ud, &ln);
			mline_free(&ln);
			return;
		}
		/* ```markdown 里的内容照常解析，一路往下走 */
	}
	if (!m->in_fence && is_fence_open(line, len, m->fence, sizeof m->fence)) {
		size_t q = a;

		emit_table(m, emit, ud);
		while (q < b && line[q] == m->fence[0]) q++;
		while (q < b && (line[q] == ' ' || line[q] == '\t')) q++;
		/* 围栏写了 markdown / md 就当普通文本解析，别原样吐 */
		m->in_fence = (starts(line + q, b - q, "markdown") || starts(line + q, b - q, "md"))
				      ? 2
				      : 1;
		return;
	}
	if (is_table_row(line, len)) {
		row_add(m, line, len);
		return;
	}
	emit_table(m, emit, ud); /* 表格结束了 */

	if (b == a) { /* 空行 */
		mline_init(&ln);
		emit(ud, &ln);
		mline_free(&ln);
		return;
	}

	mline_init(&ln);
	if (is_rule(line + a, b - a)) {
		int k, n = m->width < 40 ? m->width : 40;

		for (k = 0; k < n; k++) mline_push(&ln, "\xe2\x94\x80", 3, RS_MARK);
		emit(ud, &ln);
		mline_free(&ln);
		return;
	}
	/* 标题 */
	{
		size_t h = 0;

		while (a + h < b && line[a + h] == '#') h++;
		if (h >= 1 && h <= 6 && a + h < b && line[a + h] == ' ') {
			int st = h == 1 ? RS_H1 : h == 2 ? RS_H2 : RS_H3;

			while (a + h < b && line[a + h] == ' ') h++;
			inline_push(&ln, line + a + h, b - a - h, RS_BOLD | st);
			emit(ud, &ln);
			mline_free(&ln);
			return;
		}
	}
	/* 引用 */
	if (starts(line + a, b - a, "> ") || (b - a == 1 && line[a] == '>')) {
		size_t k = (b - a == 1) ? 1 : 2;

		mline_push(&ln, "\xe2\x94\x82 ", 4, RS_QUOTE);
		inline_push(&ln, line + a + k, b - a - k, RS_QUOTE | RS_DIM);
		emit(ud, &ln);
		mline_free(&ln);
		return;
	}
	/* 无序列表 */
	if (b - a >= 2 && (line[a] == '-' || line[a] == '*' || line[a] == '+') &&
	    line[a + 1] == ' ') {
		mline_push(&ln, "  \xe2\x80\xa2 ", 6, 0); /* • */
		inline_push(&ln, line + a + 2, b - a - 2, 0);
		emit(ud, &ln);
		mline_free(&ln);
		return;
	}
	/* 有序列表：原样保留 "1. " */
	{
		size_t d = 0;

		while (a + d < b && line[a + d] >= '0' && line[a + d] <= '9') d++;
		if (d && a + d + 1 < b && line[a + d] == '.' && line[a + d + 1] == ' ') {
			mline_push(&ln, line + a, d + 1, RS_BOLD);
			mline_push(&ln, " ", 1, 0);
			inline_push(&ln, line + a + d + 2, b - a - d - 2, 0);
			emit(ud, &ln);
			mline_free(&ln);
			return;
		}
	}
	(void)i;
	inline_push(&ln, line + a, b - a, 0);
	emit(ud, &ln);
	mline_free(&ln);
}

void md_parse_line(md_state *m, const char *line, size_t n, md_emit_fn emit, void *ud)
{
	parse_line(m, line, n, emit, ud);
}

void md_feed(md_state *m, const char *s, size_t n, md_emit_fn emit, void *ud)
{
	size_t i = 0;

	while (i < n) {
		const char *nl = memchr(s + i, '\n', n - i);

		if (!nl) {
			bstr_addn(&m->pending, s + i, n - i);
			return;
		}
		bstr_addn(&m->pending, s + i, (size_t)(nl - (s + i)));
		parse_line(m, m->pending.s ? m->pending.s : "", m->pending.len, emit, ud);
		bstr_reset(&m->pending);
		i = (size_t)(nl - s) + 1;
	}
}

void md_flush(md_state *m, md_emit_fn emit, void *ud)
{
	if (m->pending.len) {
		parse_line(m, m->pending.s, m->pending.len, emit, ud);
		bstr_reset(&m->pending);
	}
	emit_table(m, emit, ud);
	m->in_fence = 0;
}