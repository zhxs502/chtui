#include "ui_curses.h"

#include <curses.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "compat.h"
#include "sig.h"
#include "md.h"
#include "text.h"
#include "ui_stream.h"
#include "util.h"

/* 主线程每 100ms 调一次：检查后台对话有没有新内容/完成（由 main.c 装） */
static void (*g_tick)(ui *u);
static void (*g_on_switch)(ui *u, int dir);

void ui_curses_set_tick(void (*fn)(ui *u))
{
	g_tick = fn;
}

void ui_curses_set_switch(void (*fn)(ui *u, int dir))
{
	g_on_switch = fn;
}

#define CP_CODE 1
#define CP_H1 2
#define CP_H2 3
#define CP_H3 4
#define CP_LINK 5
#define CP_NOTICE 7
#define CP_USER 8

static int attr_of(int st)
{
	int a = 0;

	if (st & RS_REASON) a |= A_DIM;
	if (st & RS_BOLD) a |= A_BOLD;
#ifdef A_ITALIC
	if (st & RS_ITAL) a |= A_ITALIC;
#endif
	if (st & RS_DIM) a |= A_DIM;
	if (st & RS_STRIKE) a |= A_DIM;
	if (st & RS_QUOTE) a |= A_DIM;
	if (st & RS_CODE) a |= COLOR_PAIR(CP_CODE);
	if (st & RS_LINK) a |= COLOR_PAIR(CP_LINK) | A_UNDERLINE;
	if (st & RS_H1) a |= COLOR_PAIR(CP_H1) | A_BOLD;
	if (st & RS_H2) a |= COLOR_PAIR(CP_H2) | A_BOLD;
	if (st & RS_H3) a |= COLOR_PAIR(CP_H3);
	if (st & RS_MARK) a |= A_DIM; /* 不指定颜色：黑底上黑色边框等于没画 */
	if (st & RS_TOOL) a |= A_BOLD;
	if (st & RS_NOTICE) a |= COLOR_PAIR(CP_NOTICE) | A_BOLD;
	if (st & RS_USER) a |= COLOR_PAIR(CP_USER) | A_BOLD;
	return a;
}

static int run_width(const char *s)
{
	int w = 0;
	size_t p = 0, n = strlen(s);

	while (p < n) {
		uint32_t cp;
		int k = u8_decode(s + p, n - p, &cp);

		if (k <= 0) break;
		w += u8_width(cp);
		p += (size_t)k;
	}
	return w;
}

typedef struct {
	ui base;
	ui_stream *view; /* 当前显示的对话的 transcript 缓冲 */
	ui_stream *own; /* 没绑外部对话时的默认缓冲 */
	char banner[512]; /* 状态栏横幅（对话编号/模型/运行状态），空则显示 cur->status */
	int rows, cols;
	int top;   /* 视口第一行 */
	int follow; /* 1 = 跟着新内容走 */
	int throttle_ms;
	long last_ms;

	/* 输入行 */
	bstr in;
	size_t cur; /* 字节位置，永远落在字符边界上 */

	/* 历史 */
	char **hist;
	int hn, hcap, hpos;
	char *hsave;

	/* "/" 命令菜单 */
	int menu_n, menu_sel, menu_off;
	int menu_match[24];
} cui;

/* 输入框里打 / 就弹这个 */
static const char *k_cmd[] = {"/help", "/id",    "/usage",   "/sessions", "/resume",
			      "/new",  "/compact", "/fork",  "/regen",    "/policy",
			      "/del",  "/exit", "/model", "/thinking", "/pull"};
static const char *k_desc[] = {"看有哪些命令",
			       "会话 id 和文件路径",
			       "累计 token 和耗时",
			       "列出所有会话",
			       "切到别的会话（弹列表）",
			       "开一个新会话",
			       "手动压缩上下文",
			       "从某条消息处分叉（弹列表）",
			       "重发某个提问（弹列表）",
			       "换审批强度 allow/ask/deny",
			       "删掉一个会话（要确认）",
			       "退出（^D 也行）",
			       "选供应商 / 模型（弹列表）",
			       "选思考强度 auto/off/low/medium/high",
			       "向所有供应商拉模型清单（成功才覆盖）"};
#define NCMD ((int)(sizeof k_cmd / sizeof k_cmd[0]))

/* ncurses 是 getmouse(ev)；PDCursesMod 这版里 getmouse() 是另取按键，事件要用 nc_getmouse */
static int u_getmouse(MEVENT *ev)
{
#ifdef _WIN32
	return nc_getmouse(ev);
#else
	return getmouse(ev);
#endif
}

/* ---------- 画 ---------- */

static int iabs_max(int a, int b)
{
	return a > b ? a : b;
}

static void draw_status(cui *c)
{
	char pad[1024];
	int n;

	memset(pad, ' ', sizeof pad - 1);
	pad[sizeof pad - 1] = 0;
	n = c->cols < (int)sizeof pad - 1 ? c->cols : (int)sizeof pad - 1;
	pad[n] = 0;
	attron(A_REVERSE);
	mvaddstr(0, 0, pad);
	{
		const char *src = c->banner[0] ? c->banner
					       : (c->view && c->view->status[0] ? c->view->status : "");

		if (src[0]) {
			char disp[1024];
			size_t nb;

			snprintf(disp, sizeof disp, " %s", src);
			nb = strlen(disp);
			if (c->cols > 1 && nb > (size_t)c->cols) {
				nb = (size_t)c->cols - 1;
				while (nb > 0 && ((unsigned char)disp[nb] & 0xC0) == 0x80) nb--;
				disp[nb] = 0;
			}
			mvaddstr(0, 0, disp);
		}
	}
	attroff(A_REVERSE);
}

static void draw_input(cui *c)
{
	int row = c->rows - 1;
	int avail = c->cols - 3;
	size_t start = 0, p;
	int totalw = 0, col = 3;
	bstr shown;

	if (avail < 4) avail = 4;

	/* 光标前的字符总宽；超了就从头吃掉，保证光标看得见 */
	for (p = 0; p < c->cur;) {
		uint32_t cp;
		int k = u8_decode(c->in.s + p, c->in.len - p, &cp);

		if (k <= 0) break;
		totalw += u8_width(cp);
		p += (size_t)k;
	}
	while (start < c->cur && totalw > avail) {
		uint32_t cp;
		int k = u8_decode(c->in.s + start, c->in.len - start, &cp);

		if (k <= 0) break;
		totalw -= u8_width(cp);
		start += (size_t)k;
	}

	/* 从 start 起装到装不下为止 */
	bstr_init(&shown);
	{
		int used = 0;

		for (p = start; p < c->in.len;) {
			uint32_t cp;
			int k = u8_decode(c->in.s + p, c->in.len - p, &cp);
			int cw;

			if (k <= 0) break;
			cw = u8_width(cp);
			if (used + cw > avail) break;
			bstr_addn(&shown, c->in.s + p, (size_t)k);
			used += cw;
			p += (size_t)k;
		}
	}
	mvaddstr(row, 0, ">> ");
	clrtoeol();
	if (shown.len) mvaddstr(row, 3, shown.s);

	for (p = start; p < c->cur;) {
		uint32_t cp;
		int k = u8_decode(c->in.s + p, c->in.len - p, &cp);

		if (k <= 0) break;
		col += u8_width(cp);
		p += (size_t)k;
	}
	if (col > c->cols - 1) col = c->cols - 1;
	move(row, col);
	bstr_free(&shown);
}

static void menu_update(cui *c)
{
	int i;

	c->menu_n = 0;
	if (c->menu_off) return;
	if (!c->in.len || c->in.s[0] != '/' || memchr(c->in.s, ' ', c->in.len)) return;
	for (i = 0; i < NCMD && c->menu_n < 24; i++)
		if (!strncmp(k_cmd[i], c->in.s, c->in.len)) c->menu_match[c->menu_n++] = i;
	if (c->menu_sel >= c->menu_n) c->menu_sel = c->menu_n ? c->menu_n - 1 : 0;
	if (c->menu_sel < 0) c->menu_sel = 0;
}

static void draw_menu(cui *c)
{
	int i, n = c->menu_n;
	int base;

	if (!n) return;
	if (n > 24) n = 24;
	base = c->rows - 1 - n;
	if (base < 1) base = 1;
	for (i = 0; i < n; i++) {
		int idx = c->menu_match[i];
		int row = base + i;

		move(row, 0);
		clrtoeol();
		if (i == c->menu_sel) attron(A_REVERSE);
		mvaddstr(row, 1, k_cmd[idx]);
		mvaddstr(row, 13, k_desc[idx]);
		if (i == c->menu_sel) attroff(A_REVERSE);
	}
}

static void draw_now(cui *c)
{
	int vis, i, row;
	ui_stream *st;

	chtui_lock();
	st = c->view;
	if (!st) {
		chtui_unlock();
		return;
	}
	if (st->tr.dirty) tr_rewrap(&st->tr);
	/* 整屏重画：不依赖 ncurses 自己对屏幕的记账，免得宽字符边界上留残影 */
	clearok(stdscr, TRUE);
	vis = c->rows - 2;
	if (vis < 1) vis = 1;
	if (c->follow) c->top = st->tr.ndisp > vis ? st->tr.ndisp - vis : 0;
	if (c->top > st->tr.ndisp - vis) c->top = iabs_max(0, st->tr.ndisp - vis);
	if (c->top < 0) c->top = 0;

	erase();
	draw_status(c);
	for (i = 0; i < vis; i++) {
		int idx = c->top + i;

		row = i + 1;
		move(row, 0);
		clrtoeol();
		if (idx >= st->tr.ndisp) continue;
		{
			const mline *l = &st->tr.disp[idx];
			int x = 0, k;

			for (k = 0; k < l->n; k++) {
				int a = attr_of(l->r[k].st);

				if (a) attron(a);
				mvaddstr(row, x, l->r[k].s);
				if (a) attroff(a);
				x += run_width(l->r[k].s);
			}
		}
	}
	draw_menu(c);
	draw_input(c);
	refresh();
	chtui_unlock();
}

static void draw_maybe(cui *c, int force)
{
	long ms;
	long now = chtui_now_ms();

	ms = now - c->last_ms;
	if (!force && ms >= 0 && ms < c->throttle_ms) return;
	c->last_ms = now;
	draw_now(c);
}

/* ---------- vtable ---------- */

static void cu_reasoning(ui *u, const char *s, size_t n)
{
	cui *c = (cui *)u;

	ui_stream_reasoning(c->view, s, n);
	draw_maybe(c, 0);
}

static void cu_content(ui *u, const char *s, size_t n)
{
	cui *c = (cui *)u;

	ui_stream_content(c->view, s, n);
	draw_maybe(c, 0);
}

static void cu_tool(ui *u, const char *name, const char *args)
{
	cui *c = (cui *)u;

	ui_stream_tool(c->view, name, args);
	draw_maybe(c, 1);
}

static void cu_result(ui *u, const char *name, const char *args, int ok, const char *note,
		      const char *out)
{
	cui *c = (cui *)u;

	ui_stream_result(c->view, name, args, ok, note, out);
	draw_maybe(c, 1);
}

static void cu_notice(ui *u, const char *msg)
{
	cui *c = (cui *)u;

	ui_stream_notice(c->view, msg);
	draw_maybe(c, 1);
}

static void cu_status(ui *u, const char *msg)
{
	cui *c = (cui *)u;

	ui_stream_status(c->view, msg);
	draw_maybe(c, 1);
}

static void cu_user(ui *u, const char *text)
{
	cui *c = (cui *)u;

	ui_stream_user(c->view, text);
	draw_maybe(c, 1);
}

static int cu_confirm(ui *u, const char *msg)
{
	cui *c = (cui *)u;
	char *m = xasprintf("\n! %s  [y/N] ", msg);
	int ch;

	ui_stream_add(c->view, m, strlen(m), ST_NOTICE);
	free(m);
	draw_now(c);
	do {
		ch = wgetch(stdscr); /* wgetch 有 100ms 超时，超时要接着等 */
	} while (ch == ERR);
	ui_stream_add(c->view, (ch == 'y' || ch == 'Y') ? "y\n" : "n\n", 2, ST_NOTICE);
	draw_now(c);
	return ch == 'y' || ch == 'Y';
}

/* 单选列表：画在输入行上方，↑↓ 移动，Enter 选，Esc/q 取消 */
static int cu_pick(ui *u, const char *title, const char **items, int n)
{
	cui *c = (cui *)u;
	int sel = 0, top = 0, vis, base, i;

	if (n <= 0) return -1;
	vis = c->rows - 5;
	if (vis < 3) vis = 3;
	if (vis > n) vis = n;
	base = c->rows - 2 - vis;

	for (;;) {
		move(base, 0);
		clrtoeol();
		attron(A_BOLD);
		mvaddstr(base, 1, title);
		attroff(A_BOLD);
		for (i = 0; i < vis; i++) {
			int idx = top + i;
			int row = base + 1 + i;

			move(row, 0);
			clrtoeol();
			if (idx >= n) continue;
			if (idx == sel) attron(A_REVERSE);
			mvaddstr(row, 2, items[idx]);
			if (idx == sel) attroff(A_REVERSE);
		}
		/* 底部提示 */
		move(base + vis + 1, 0);
		clrtoeol();
		mvaddstr(base + vis + 1, 1,
			 n > vis ? "↑↓ 移动 · Enter 选 · Esc 取消" : "Enter 选 · Esc 取消");
		refresh();
		{
			int ch = wgetch(stdscr);

			if (ch == KEY_MOUSE) {
				MEVENT ev2;

				u_getmouse(&ev2);
				continue;
			}
			if (ch == 27 || ch == 'q') return -1;
			if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) return sel;
			if (ch == KEY_UP || ch == 'k') {
				if (sel > 0) sel--;
			} else if (ch == KEY_DOWN || ch == 'j') {
				if (sel < n - 1) sel++;
			} else if (ch == KEY_HOME) {
				sel = 0;
			} else if (ch == KEY_END) {
				sel = n - 1;
			} else if (ch == KEY_PPAGE) {
				sel -= vis;
				if (sel < 0) sel = 0;
			} else if (ch == KEY_NPAGE) {
				sel += vis;
				if (sel > n - 1) sel = n - 1;
			}
		}
		if (sel < top) top = sel;
		if (sel >= top + vis) top = sel - vis + 1;
		draw_now(c);
	}
}

static void cu_destroy(ui *u)
{
	cui *c = (cui *)u;
	int i;

	if (c->own) {
		if (c->view == c->own) c->view = NULL;
		ui_stream_free(c->own);
		c->own = NULL;
	}
	bstr_free(&c->in);
	for (i = 0; i < c->hn; i++) free(c->hist[i]);
	free(c->hist);
	free(c->hsave);
	free(c);
}

static const ui_ops k_curses_ops = {
	.reasoning = cu_reasoning,
	.content = cu_content,
	.tool = cu_tool,
	.result = cu_result,
	.notice = cu_notice,
	.status = cu_status,
	.user = cu_user,
	.confirm = cu_confirm,
	.pick = cu_pick,
	.destroy = cu_destroy,
};

/* ---------- 对外 ---------- */

int ui_curses_ok(void)
{
#ifdef _WIN32
	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return 0;
	return 1; /* Windows 控制台下 PDCurses 不需要 TERM */
#else
	const char *t = getenv("TERM");

	if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO)) return 0;
	if (!t || !*t || !strcmp(t, "dumb")) return 0;
	return 1;
#endif
}

ui *ui_curses_new(int throttle_ms)
{
	cui *c = xmalloc(sizeof *c);

	memset(c, 0, sizeof *c);
	c->base.ops = &k_curses_ops;
	c->throttle_ms = throttle_ms > 0 ? throttle_ms : 30;
	c->top = 0;
	c->follow = 1;
	bstr_init(&c->in);

	initscr();
	start_color();
	use_default_colors();
	init_pair(CP_CODE, COLOR_CYAN, -1);
	init_pair(CP_H1, COLOR_MAGENTA, -1);
	init_pair(CP_H2, COLOR_BLUE, -1);
	init_pair(CP_H3, COLOR_GREEN, -1);
	init_pair(CP_LINK, COLOR_BLUE, -1);
	init_pair(CP_NOTICE, COLOR_YELLOW, -1);
	init_pair(CP_USER, COLOR_GREEN, -1);
	/* 鼠标报告默认不开：Termux 的滑动本身就发 ↑↓，开了反而可能抢走手势。
	 * CHTUI_MOUSE=1 时打开，真·滚轮事件也能滚。 */
	if (getenv("CHTUI_MOUSE")) {
		mousemask(ALL_MOUSE_EVENTS, NULL);
		mouseinterval(0);
	}
	cbreak();
	noecho();
	nonl();
	keypad(stdscr, TRUE);
	/* 100ms 轮询：Windows 下 PDCurses 不会发 KEY_RESIZE，也是主线程 tick 的心跳 */
	wtimeout(stdscr, 100);
	curs_set(1);
	getmaxyx(stdscr, c->rows, c->cols);
	c->own = ui_stream_new();
	c->view = c->own;
	c->own->tr.width = c->cols - 1;
	md_set_width(c->own->tr.md, c->own->tr.width);
	return &c->base;
}

void ui_curses_end(ui *u)
{
	(void)u;
	endwin();
}

void ui_curses_reset(ui *u)
{
	cui *c = (cui *)u;

	ui_stream_reset(c->view);
	c->top = 0;
	c->follow = 1;
	draw_now(c);
}

void ui_curses_show_sess(ui *u, const sess *ss)
{
	cui *c = (cui *)u;

	ui_stream_show_sess(c->view, ss);
	draw_maybe(c, 1);
}

/* 切到另一个对话的缓冲区（st=NULL 回到默认）并重画 */
void ui_curses_set_view(ui *u, ui_stream *st)
{
	cui *c = (cui *)u;

	chtui_lock();
	c->view = st ? st : c->own;
	if (c->view && c->cols > 1) {
		if (c->view->tr.width != c->cols - 1 || c->view->tr.dirty) {
			c->view->tr.width = c->cols - 1;
			if (c->view->tr.md) md_set_width(c->view->tr.md, c->view->tr.width);
			c->view->tr.dirty = 1;
		}
	}
	c->top = 0;
	c->follow = 1;
	chtui_unlock();
	draw_now(c);
}

void ui_curses_redraw(ui *u)
{
	draw_now((cui *)u);
}

int ui_curses_set_banner(ui *u, const char *text)
{
	cui *c = (cui *)u;
	int changed = 0;

	if (!text) text = "";
	chtui_lock();
	if (strcmp(c->banner, text)) {
		snprintf(c->banner, sizeof c->banner, "%s", text);
		changed = 1;
	}
	chtui_unlock();
	return changed;
}

/* ---------- 输入 ---------- */

static void hist_push(cui *c, const char *s)
{
	if (!*s) return;
	if (c->hn && !strcmp(c->hist[c->hn - 1], s)) return;
	if (c->hn == c->hcap) {
		c->hcap = c->hcap ? c->hcap * 2 : 64;
		c->hist = xrealloc(c->hist, (size_t)c->hcap * sizeof *c->hist);
	}
	c->hist[c->hn++] = xstrdup(s);
	c->hpos = c->hn;
}

static void set_input(cui *c, const char *s)
{
	bstr_reset(&c->in);
	bstr_adds(&c->in, s ? s : "");
	c->cur = c->in.len;
}

static void ins_char(cui *c, const char *bytes, size_t n)
{
	if (c->cur > c->in.len) c->cur = c->in.len;
	bstr_addn(&c->in, "", 0); /* 确保可写 */
	memmove(c->in.s + c->cur + n, c->in.s + c->cur, c->in.len - c->cur);
	memcpy(c->in.s + c->cur, bytes, n);
	c->in.len += n;
	c->in.s[c->in.len] = 0;
	c->cur += n;
}

char *ui_curses_readline(ui *u)
{
	cui *c = (cui *)u;

	for (;;) {
		int ch;

		/* 先清残留标记再读：否则刚敲进去的那个字符会被当成"打断残留"丢掉 */
		if (sig_hit()) {
			sig_clear();
			bstr_reset(&c->in);
			c->cur = 0;
		}
		if (g_tick) g_tick(u);
		draw_now(c);
		ch = wgetch(stdscr);
		if (ch == ERR) {
			if (sig_hit()) {
				sig_clear();
				bstr_reset(&c->in);
				c->cur = 0;
			}
#ifdef _WIN32
			if (is_termresized()) {
				resize_term(0, 0);
				getmaxyx(stdscr, c->rows, c->cols);
				c->view->tr.width = c->cols - 1;
				md_set_width(c->view->tr.md, c->view->tr.width);
				c->view->tr.dirty = 1;
				c->follow = 1;
			}
#endif
			continue;
		}
#ifdef _WIN32
		if (ch == 3) { /* PDCurses 把 ^C 当按键送进来 */
			sig_clear();
			bstr_reset(&c->in);
			c->cur = 0;
			continue;
		}
#endif
		/* 切对话：^T 下一个，F2 下一个，F3 上一个 */
		if (g_on_switch && (ch == 20 || ch == KEY_F(2))) {
			g_on_switch(u, 1);
			continue;
		}
		if (g_on_switch && ch == KEY_F(3)) {
			g_on_switch(u, -1);
			continue;
		}
		if (ch == KEY_MOUSE) {
			MEVENT ev;

			if (u_getmouse(&ev) == OK) {
				int step = c->rows > 8 ? c->rows / 3 : 3;

				if (ev.bstate & (BUTTON4_PRESSED | BUTTON4_CLICKED)) {
					c->follow = 0;
					c->top = iabs_max(0, c->top - step);
				} else if (ev.bstate & (BUTTON5_PRESSED | BUTTON5_CLICKED)) {
					int vis = c->rows - 2;

					if (c->top + vis < c->view->tr.ndisp) {
						c->follow = 0;
						c->top += step;
					} else {
						c->follow = 1;
					}
				}
			}
			continue;
		}
		if (ch == KEY_RESIZE) {
			getmaxyx(stdscr, c->rows, c->cols);
			c->view->tr.width = c->cols - 1;
			md_set_width(c->view->tr.md, c->view->tr.width);
			c->view->tr.dirty = 1;
			c->follow = 1;
			continue;
		}
		if (ch == 27 /* Esc */) {
			c->menu_off = 1;
			c->menu_n = 0;
			continue;
		}
		if (ch == '\t') {
			if (c->menu_n) {
				int idx = c->menu_match[c->menu_sel];

				set_input(c, k_cmd[idx]);
				/* 带参数的命令顺手补个空格 */
				if (!strcmp(k_cmd[idx], "/fork") || !strcmp(k_cmd[idx], "/regen"))
					bstr_addc(&c->in, ' ');
				c->cur = c->in.len;
				c->menu_off = 1;
				c->menu_n = 0;
			}
			continue;
		}
		if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
			char *s;

			/* 输入还只是个前缀（比如 "/" 或 "/co"）就补全，别把半截命令发出去 */
			if (c->menu_n && strcmp(c->in.s ? c->in.s : "", k_cmd[c->menu_match[c->menu_sel]])) {
				int idx = c->menu_match[c->menu_sel];

				set_input(c, k_cmd[idx]);
				if (!strcmp(k_cmd[idx], "/fork") || !strcmp(k_cmd[idx], "/regen"))
					bstr_addc(&c->in, ' ');
				c->cur = c->in.len;
				c->menu_off = 1;
				c->menu_n = 0;
				continue;
			}
			s = xstrdup(c->in.s ? c->in.s : "");

			hist_push(c, s);
			bstr_reset(&c->in);
			c->cur = 0;
			c->menu_n = 0;
			c->menu_off = 0;
			return s;
		}
		if (ch == 4 /* ^D */) {
			if (!c->in.len) return NULL;
			continue;
		}
		if (ch == 11 /* ^K */) {
			c->in.len = c->cur;
			if (c->in.s) c->in.s[c->cur] = 0;
			continue;
		}
		if (ch == 21 /* ^U */) {
			bstr_reset(&c->in);
			c->cur = 0;
			c->menu_off = 0;
			menu_update(c);
			continue;
		}
		if (ch == 23 /* ^W */) {
			size_t p = c->cur;

			while (p > 0 && (c->in.s[p - 1] == ' ' || c->in.s[p - 1] == '\t')) p--;
			while (p > 0 && c->in.s[p - 1] != ' ' && c->in.s[p - 1] != '\t')
				p = u8_prev(c->in.s, p);
			memmove(c->in.s + p, c->in.s + c->cur, c->in.len - c->cur);
			c->in.len -= c->cur - p;
			c->in.s[c->in.len] = 0;
			c->cur = p;
			continue;
		}
		if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
			if (c->cur == 0) continue;
			c->menu_off = 0;
			{
				size_t p = u8_prev(c->in.s, c->cur);

				memmove(c->in.s + p, c->in.s + c->cur, c->in.len - c->cur);
				c->in.len -= c->cur - p;
				c->in.s[c->in.len] = 0;
				c->cur = p;
			}
			menu_update(c);
			continue;
		}
		if (ch == KEY_LEFT) {
			c->cur = u8_prev(c->in.s, c->cur);
			continue;
		}
		if (ch == KEY_RIGHT) {
			if (c->cur < c->in.len) {
				uint32_t cp;
				int k = u8_decode(c->in.s + c->cur, c->in.len - c->cur, &cp);

				if (k > 0) c->cur += (size_t)k;
			}
			continue;
		}
		if (ch == KEY_HOME || ch == 1 /* ^A */) {
			c->cur = 0;
			continue;
		}
		if (ch == KEY_END || ch == 5 /* ^E */) {
			c->cur = c->in.len;
			continue;
		}
		if (ch == KEY_UP && c->menu_n) {
			c->menu_sel = iabs_max(0, c->menu_sel - 1);
			continue;
		}
		if (ch == KEY_DOWN && c->menu_n) {
			if (c->menu_sel < c->menu_n - 1) c->menu_sel++;
			continue;
		}
		/* 输入框是空的时候，↑↓ 滚正文（Termux 里滑动屏幕就是这两个键）；
		 * 正在打字时 ↑↓ 还是翻历史。^P / ^N 任何时候都是历史。 */
		if ((ch == KEY_UP && c->in.len == 0) || ch == KEY_PPAGE) {
			int step = c->rows > 8 ? c->rows / 3 : 3;

			c->follow = 0;
			c->top = iabs_max(0, c->top - (ch == KEY_PPAGE ? c->rows - 3 : step));
			continue;
		}
		if ((ch == KEY_DOWN && c->in.len == 0) || ch == KEY_NPAGE) {
			int vis = c->rows - 2;
			int step = c->rows > 8 ? c->rows / 3 : 3;

			if (c->top + vis < c->view->tr.ndisp) {
				c->follow = 0;
				c->top += (ch == KEY_NPAGE ? vis : step);
			} else {
				c->follow = 1;
			}
			continue;
		}
		if (ch == KEY_UP || ch == 16 /* ^P */) {
			if (!c->hn) continue;
			if (c->hpos == c->hn) {
				free(c->hsave);
				c->hsave = xstrdup(c->in.s ? c->in.s : "");
			}
			if (c->hpos > 0) c->hpos--;
			set_input(c, c->hist[c->hpos]);
			continue;
		}
		if (ch == KEY_DOWN || ch == 14 /* ^N */) {
			if (!c->hn || c->hpos >= c->hn) continue;
			c->hpos++;
			set_input(c, c->hpos == c->hn ? (c->hsave ? c->hsave : "") : c->hist[c->hpos]);
			continue;
		}
		if (ch == KEY_PPAGE) {
			c->follow = 0;
			c->top = iabs_max(0, c->top - (c->rows - 3));
			continue;
		}
		if (ch == KEY_NPAGE) {
			int vis = c->rows - 2;

			if (c->top + vis < c->view->tr.ndisp) c->top += vis;
			else c->follow = 1;
			continue;
		}
		if (ch >= 32 && ch < 256) {
			char b = (char)ch;

			ins_char(c, &b, 1);
			c->menu_off = 0;
			menu_update(c);
			continue;
		}
		if (ch > 255) { /* 宽字符输入（某些终端会给 KEY_CODE_YES 的码点） */
			char buf[8];
			int n = 0;
			uint32_t cp = (uint32_t)ch;

			if (cp < 0x80) {
				buf[n++] = (char)cp;
			} else if (cp < 0x800) {
				buf[n++] = (char)(0xC0 | (cp >> 6));
				buf[n++] = (char)(0x80 | (cp & 0x3F));
			} else if (cp < 0x10000) {
				buf[n++] = (char)(0xE0 | (cp >> 12));
				buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
				buf[n++] = (char)(0x80 | (cp & 0x3F));
			} else {
				buf[n++] = (char)(0xF0 | (cp >> 18));
				buf[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
				buf[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
				buf[n++] = (char)(0x80 | (cp & 0x3F));
			}
			ins_char(c, buf, (size_t)n);
		}
	}
}
