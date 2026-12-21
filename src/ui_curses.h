#ifndef UI_CURSES_H
#define UI_CURSES_H

#include "sess.h"
#include "ui.h"
#include "ui_stream.h"

/* 能不能用 TUI：得是 tty，且 TERM 不是 dumb */
int ui_curses_ok(void);

ui *ui_curses_new(int throttle_ms);
void ui_curses_end(ui *u);

/* 读一行（自己管光标/编辑/历史）。返回 malloc 的串，NULL = EOF 或 ^D */
char *ui_curses_readline(ui *u);

/* 续聊时把已有历史铺上去 */
void ui_curses_show_sess(ui *u, const sess *ss);

/* 换会话：清屏，状态栏也清掉（作用于当前 view） */
void ui_curses_reset(ui *u);

/* ---- 多对话 ---- */
/* 切到某个对话的输出缓冲（NULL=内置默认缓冲）并重画 */
void ui_curses_set_view(ui *u, ui_stream *st);
void ui_curses_redraw(ui *u);
/* 状态栏横幅；返回是否有变化（有变化时调用方应重画） */
int ui_curses_set_banner(ui *u, const char *text);
/* 每 100ms 的空闲回调（检查后台对话进度）与切对话按键回调（dir=+1/-1） */
void ui_curses_set_tick(void (*fn)(ui *u));
void ui_curses_set_switch(void (*fn)(ui *u, int dir));

#endif