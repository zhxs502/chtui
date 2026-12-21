#include "ui_stream.h"

#include <string.h>

#include "compat.h"
#include "sig.h"
#include "util.h"

/* 以下函数都假定调用方/自身持有全局递归锁（内部加也行，可重入） */

void ui_stream_add(ui_stream *s, const char *text, size_t n, int st)
{
	if (!s || !text || !n) return;
	chtui_lock();
	tr_add(&s->tr, text, n, st);
	s->rev++;
	chtui_unlock();
}

void ui_stream_reasoning(ui_stream *s, const char *text, size_t n)
{
	if (!s || !text || !n) return;
	chtui_lock();
	tr_add(&s->tr, text, n, ST_REASON);
	s->rev++;
	chtui_unlock();
}

void ui_stream_content(ui_stream *s, const char *text, size_t n)
{
	if (!s || !text || !n) return;
	chtui_lock();
	tr_add(&s->tr, text, n, ST_TEXT);
	s->rev++;
	chtui_unlock();
}

void ui_stream_tool(ui_stream *s, const char *name, const char *args)
{
	char *m;

	if (!s) return;
	m = xasprintf("\n\xe2\x9a\x99 %s %s\n", name, args ? args : "");
	chtui_lock();
	tr_add(&s->tr, m, strlen(m), ST_TOOL);
	s->rev++;
	chtui_unlock();
	free(m);
}

void ui_stream_result(ui_stream *s, const char *name, const char *args, int ok, const char *note,
		      const char *out)
{
	char *m;

	(void)args;
	(void)out;
	if (!s) return;
	m = xasprintf("  %s %s：%s\n", ok ? "\xe2\x9c\x93" : "\xe2\x9c\x97", name, note ? note : "");
	chtui_lock();
	tr_add(&s->tr, m, strlen(m), ok ? ST_TOOL : ST_NOTICE);
	s->rev++;
	chtui_unlock();
	free(m);
}

void ui_stream_notice(ui_stream *s, const char *msg)
{
	char *m;

	if (!s || !msg) return;
	m = xasprintf("\n! %s\n", msg);
	chtui_lock();
	tr_add(&s->tr, m, strlen(m), ST_NOTICE);
	s->rev++;
	chtui_unlock();
	free(m);
}

void ui_stream_status(ui_stream *s, const char *msg)
{
	if (!s) return;
	chtui_lock();
	tr_flush(&s->tr);
	snprintf(s->status, sizeof s->status, "%s", msg ? msg : "");
	s->status_set = 1;
	tr_add(&s->tr, "\n", 1, ST_TEXT);
	s->rev++;
	chtui_unlock();
}

void ui_stream_user(ui_stream *s, const char *text)
{
	bstr m;

	if (!s) return;
	bstr_init(&m);
	bstr_adds(&m, "\n> ");
	bstr_adds(&m, text ? text : "");
	bstr_adds(&m, "\n");
	chtui_lock();
	tr_add(&s->tr, m.s, m.len, ST_USER);
	s->rev++;
	chtui_unlock();
	bstr_free(&m);
}

void ui_stream_show_sess(ui_stream *s, const sess *ss)
{
	int i;

	if (!s || !ss) return;
	chtui_lock();
	for (i = 0; i < ss->n; i++) {
		const smsg *m = &ss->m[i];

		if (!strcmp(m->role, "user")) {
			bstr b;

			bstr_init(&b);
			bstr_adds(&b, "\n> ");
			bstr_adds(&b, m->content ? m->content : "");
			bstr_adds(&b, "\n");
			tr_add(&s->tr, b.s, b.len, ST_USER);
			bstr_free(&b);
		} else if (!strcmp(m->role, "assistant") && m->content && *m->content) {
			tr_add(&s->tr, m->content, strlen(m->content), ST_TEXT);
			tr_add(&s->tr, "\n", 1, ST_TEXT);
		} else if (!strcmp(m->role, "tool")) {
			char *t = xasprintf("  [%s 结果] %s\n", m->name ? m->name : "tool",
					    m->content ? m->content : "");

			tr_add(&s->tr, t, strlen(t), ST_TOOL);
			free(t);
		}
	}
	tr_flush(&s->tr);
	s->rev++;
	chtui_unlock();
}

void ui_stream_reset(ui_stream *s)
{
	if (!s) return;
	chtui_lock();
	tr_clear(&s->tr);
	s->status[0] = 0;
	s->status_set = 0;
	s->rev++;
	chtui_unlock();
}

/* ---------- ui_ops：供 run_turn 在后台线程调用 ---------- */

static void sts_reasoning(ui *u, const char *s, size_t n)
{
	ui_stream_reasoning((ui_stream *)u, s, n);
}

static void sts_content(ui *u, const char *s, size_t n)
{
	ui_stream_content((ui_stream *)u, s, n);
}

static void sts_tool(ui *u, const char *name, const char *args)
{
	ui_stream_tool((ui_stream *)u, name, args);
}

static void sts_result(ui *u, const char *name, const char *args, int ok, const char *note,
		       const char *out)
{
	ui_stream_result((ui_stream *)u, name, args, ok, note, out);
}

static void sts_notice(ui *u, const char *msg)
{
	ui_stream_notice((ui_stream *)u, msg);
}

static void sts_status(ui *u, const char *msg)
{
	ui_stream_status((ui_stream *)u, msg);
}

static void sts_user(ui *u, const char *text)
{
	ui_stream_user((ui_stream *)u, text);
}

static int sts_confirm(ui *u, const char *msg)
{
	(void)u;
	(void)msg;
	return 0; /* 后台线程没有可交互的人，需要确认的一律拒绝 */
}

static int sts_pick(ui *u, const char *title, const char **items, int n)
{
	(void)u;
	(void)title;
	(void)items;
	(void)n;
	return -1;
}

static void sts_destroy(ui *u)
{
	(void)u; /* 由 ui_stream_free 统一释放 */
}

static const ui_ops k_stream_ops = {
	.reasoning = sts_reasoning,
	.content = sts_content,
	.tool = sts_tool,
	.result = sts_result,
	.notice = sts_notice,
	.status = sts_status,
	.user = sts_user,
	.confirm = sts_confirm,
	.pick = sts_pick,
	.destroy = sts_destroy,
};

ui_stream *ui_stream_new(void)
{
	ui_stream *s = xmalloc(sizeof *s);

	memset(s, 0, sizeof *s);
	s->base.ops = &k_stream_ops;
	chtui_lock();
	tr_init(&s->tr, 1 << 20);
	chtui_unlock();
	return s;
}

void ui_stream_free(ui_stream *s)
{
	if (!s) return;
	chtui_lock();
	tr_free(&s->tr);
	chtui_unlock();
	free(s);
}
