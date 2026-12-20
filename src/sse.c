#include "sse.h"

/* 每行的字段名；只认 data/event，其余（id:、注释）一律忽略 */
static int dispatch(sse_parser *p, sse_cb cb, void *ud)
{
	sse_ev ev;
	int r = 0;

	if (p->has_data) {
		ev.event = p->event;
		ev.data = p->data.s ? p->data.s : "";
		ev.datalen = p->data.len;
		r = cb(ud, &ev);
	}
	bstr_reset(&p->data);
	p->has_data = 0;
	free(p->event);
	p->event = NULL;
	if (r) p->stopped = 1;
	return r;
}

void sse_parser_init(sse_parser *p)
{
	bstr_init(&p->pending);
	bstr_init(&p->data);
	p->event = NULL;
	p->has_data = 0;
	p->stopped = 0;
}

void sse_parser_free(sse_parser *p)
{
	bstr_free(&p->pending);
	bstr_free(&p->data);
	free(p->event);
	p->event = NULL;
}

/* 处理一行（不含换行符） */
static int one_line(sse_parser *p, const char *line, size_t n, sse_cb cb, void *ud)
{
	if (n && line[n - 1] == '\r') n--;

	if (n == 0) return dispatch(p, cb, ud);
	if (n >= 5 && !memcmp(line, "data:", 5)) {
		const char *s = line + 5;
		size_t m = n - 5;

		if (m && *s == ' ') { s++; m--; }
		if (p->has_data) bstr_addc(&p->data, '\n'); /* 规范：多行 data 用 \n 拼 */
		bstr_addn(&p->data, s, m);
		p->has_data = 1;
		return 0;
	}
	if (n >= 6 && !memcmp(line, "event:", 6)) {
		const char *s = line + 6;
		size_t m = n - 6;

		if (m && *s == ' ') { s++; m--; }
		free(p->event);
		p->event = xstrndup(s, m);
	}
	return 0;
}

int sse_parser_feed(sse_parser *p, const char *buf, size_t n, sse_cb cb, void *ud)
{
	size_t start = 0, i;

	if (p->stopped) return 1;
	bstr_addn(&p->pending, buf, n);
	for (i = 0; i < p->pending.len; i++) {
		if (p->pending.s[i] != '\n') continue;
		if (one_line(p, p->pending.s + start, i - start, cb, ud)) {
			p->stopped = 1;
			return 1;
		}
		start = i + 1;
		if (p->stopped) return 1;
	}
	/* 把已消费的部分挪掉 */
	if (start) {
		memmove(p->pending.s, p->pending.s + start, p->pending.len - start);
		p->pending.len -= start;
		p->pending.s[p->pending.len] = 0;
	}
	return 0;
}

int sse_parser_finish(sse_parser *p, sse_cb cb, void *ud)
{
	if (p->stopped) return 1;
	if (p->pending.len) {
		int r = one_line(p, p->pending.s, p->pending.len, cb, ud);

		bstr_reset(&p->pending);
		if (r) return 1;
	}
	return dispatch(p, cb, ud);
}