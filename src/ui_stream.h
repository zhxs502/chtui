#ifndef UI_STREAM_H
#define UI_STREAM_H

#include <stddef.h>

#include "sess.h"
#include "text.h"
#include "ui.h"

/* 一个对话自己的输出缓冲区：只往自带的 transcript 里追加，不碰屏幕。
 * 后台线程用它的 ui 接口跑 run_turn；主线程把当前对话的这个 transcript
 * 交给 curses 界面去画（ui_curses_set_view）。所有访问都在全局递归锁下。 */
typedef struct ui_stream {
	ui base;
	transcript tr;
	char status[512];
	int status_set;
	unsigned rev; /* 每次内容/状态变化自增，主线程靠它判断要不要重画 */
} ui_stream;

ui_stream *ui_stream_new(void);
void ui_stream_free(ui_stream *s);
void ui_stream_reset(ui_stream *s);
void ui_stream_add(ui_stream *s, const char *text, size_t n, int st);
void ui_stream_reasoning(ui_stream *s, const char *text, size_t n);
void ui_stream_content(ui_stream *s, const char *text, size_t n);
void ui_stream_tool(ui_stream *s, const char *name, const char *args);
void ui_stream_result(ui_stream *s, const char *name, const char *args, int ok, const char *note,
		      const char *out);
void ui_stream_notice(ui_stream *s, const char *msg);
void ui_stream_status(ui_stream *s, const char *msg);
void ui_stream_user(ui_stream *s, const char *text);
void ui_stream_show_sess(ui_stream *s, const sess *ss);

#endif
