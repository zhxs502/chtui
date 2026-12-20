#ifndef UI_H
#define UI_H

#include <stddef.h>

/* 界面后端接口。M2 只有 plain（curses 在 M5 挂同一个 vtable） */
typedef struct ui ui;

typedef struct {
	void (*reasoning)(ui *u, const char *s, size_t n);
	void (*content)(ui *u, const char *s, size_t n);
	void (*tool)(ui *u, const char *name, const char *args);
	void (*result)(ui *u, const char *name, const char *args, int ok, const char *note,
		       const char *out);
	void (*user)(ui *u, const char *text); /* 把用户那句话画进历史（plain 不用，终端自己回显了） */
	int (*confirm)(ui *u, const char *msg); /* 沙箱外操作的 y/N；返回 1 允许 */
	int (*pick)(ui *u, const char *title, const char **items, int n); /* 单选，返回下标；-1 取消 */
	void (*notice)(ui *u, const char *msg);
	void (*status)(ui *u, const char *msg);
	void (*destroy)(ui *u);
} ui_ops;

struct ui {
	const ui_ops *ops;
};

/* color=1 时推理段用暗淡色输出 */
ui *ui_plain_new(int fd, int color);
void ui_destroy(ui *u);

static inline void ui_reasoning(ui *u, const char *s, size_t n)
{
	if (u && u->ops->reasoning) u->ops->reasoning(u, s, n);
}

static inline void ui_content(ui *u, const char *s, size_t n)
{
	if (u && u->ops->content) u->ops->content(u, s, n);
}

static inline void ui_tool(ui *u, const char *name, const char *args)
{
	if (u && u->ops->tool) u->ops->tool(u, name, args);
}

static inline void ui_result(ui *u, const char *name, const char *args, int ok,
			     const char *note, const char *out)
{
	if (u && u->ops->result) u->ops->result(u, name, args, ok, note, out);
}

static inline void ui_user(ui *u, const char *text)
{
	if (u && u->ops->user) u->ops->user(u, text);
}

static inline int ui_pick(ui *u, const char *title, const char **items, int n)
{
	if (u && u->ops->pick) return u->ops->pick(u, title, items, n);
	return -1;
}

static inline int ui_confirm(ui *u, const char *msg)
{
	if (u && u->ops->confirm) return u->ops->confirm(u, msg);
	return 0;
}

static inline void ui_notice(ui *u, const char *msg)
{
	if (u && u->ops->notice) u->ops->notice(u, msg);
}

static inline void ui_status(ui *u, const char *msg)
{
	if (u && u->ops->status) u->ops->status(u, msg);
}

#endif