#ifndef UI_CURSES_H
#define UI_CURSES_H

#include "sess.h"
#include "ui.h"

/* 能不能用 TUI：得是 tty，且 TERM 不是 dumb */
int ui_curses_ok(void);

ui *ui_curses_new(int throttle_ms);
void ui_curses_end(ui *u);

/* 读一行（自己管光标/编辑/历史）。返回 malloc 的串，NULL = EOF 或 ^D */
char *ui_curses_readline(ui *u);

/* 续聊时把已有历史铺上去 */
void ui_curses_show_sess(ui *u, const sess *ss);

/* 换会话：清屏，状态栏也清掉 */
void ui_curses_reset(ui *u);

#endif