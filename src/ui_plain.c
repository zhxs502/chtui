#include "ui.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "text.h"
#include "util.h"

typedef struct {
	ui base;
	int fd;
	int color;
	int in_reasoning;
	transcript tr; /* 非终端也要能画表格，所以正文一样走 markdown */
	int tr_ready;
	int printed;
} plain;

static void raw(int fd, const char *s, size_t n)
{
	if (fd < 0) return;
	while (n > 0) {
		ssize_t w = write(fd, s, n);

		if (w <= 0) return;
		s += w;
		n -= (size_t)w;
	}
}

/* 把已经排好版、还没吐出去的行吐出去 */
static void p_out_lines(plain *p)
{
	int i, k, nd = p->tr.nlog ? p->tr.ndisp : 0;

	for (i = p->printed; i < nd; i++) {
		mline *l = &p->tr.disp[i];
		int last = l->n - 1;
		size_t cut = 0;

		/* 行尾的补白没必要吐给管道/文件 */
		while (last >= 0) {
			const char *s = l->r[last].s;
			size_t n = strlen(s);

			while (n > 0 && s[n - 1] == ' ') n--;
			if (n > 0) {
				cut = n;
				break;
			}
			last--;
		}
		for (k = 0; k < last; k++)
			raw(p->fd, l->r[k].s, strlen(l->r[k].s));
		if (last >= 0) raw(p->fd, l->r[last].s, cut);
		raw(p->fd, "\n", 1);
	}
	p->printed = nd;
}

/* 换通道（正文→推理/工具/状态）时收尾：flush 掉半行、把攒着的表格画出来 */
static void p_md_end(plain *p)
{
	if (!p->tr_ready) return;
	tr_flush(&p->tr);
	tr_rewrap(&p->tr);
	p_out_lines(p);
	tr_free(&p->tr);
	p->tr_ready = 0;
	p->printed = 0;
}

static void p_reasoning(ui *u, const char *s, size_t n)
{
	plain *p = (plain *)u;

	if (!p->in_reasoning) {
		p->in_reasoning = 1;
		if (p->color)
			raw(p->fd, "\033[2m", 4);
		else
			raw(p->fd, "[推理] ", 9);
	}
	raw(p->fd, s, n);
}

static void p_content(ui *u, const char *s, size_t n)
{
	plain *p = (plain *)u;

	if (p->in_reasoning) {
		p->in_reasoning = 0;
		if (p->color)
			raw(p->fd, "\033[0m\n", 5);
		else
			raw(p->fd, "\n", 1);
	}
	if (!p->tr_ready) { /* 宽度给个够大的数，管道输出不折行 */
		tr_init(&p->tr, 1 << 20);
		p->printed = 0;
		p->tr_ready = 1;
	}
	tr_add(&p->tr, s, n, ST_TEXT);
	tr_rewrap(&p->tr);
	p_out_lines(p);
}

static void p_tool(ui *u, const char *name, const char *args)
{
	plain *p = (plain *)u;
	char *line;

	p_md_end(p);
	line = xasprintf("\n\xe2\x9a\x99 %s %s\n", name, args ? args : "");

	raw(p->fd, line, strlen(line));
	free(line);
}

static void p_result(ui *u, const char *name, const char *args, int ok, const char *note,
		     const char *out)
{
	plain *p = (plain *)u;
	char *line;

	p_md_end(p);
	line = xasprintf("\n  %s %s %s\n     %s\n", ok ? "\xe2\x9c\x93" : "\xe2\x9c\x97",
			       name, args ? args : "", note ? note : "");

	raw(p->fd, line, strlen(line));
	free(line);
	(void)out;
}

/* stdin 不是终端时一律拒绝：管道模式下没有「人」可以回答，
 * 而且读一行会把后面排队的命令吃掉 */
static int p_confirm(ui *u, const char *msg)
{
	plain *p = (plain *)u;
	char buf[64];
	char *line = xasprintf("\n! %s [y/N] ", msg);

	raw(p->fd, line, strlen(line));
	free(line);
	if (!isatty(STDIN_FILENO)) {
		const char *m = "默认拒绝（stdin 不是终端）\n";

		raw(p->fd, m, strlen(m));
		return 0;
	}
	if (!fgets(buf, sizeof buf, stdin)) return 0;
	return buf[0] == 'y' || buf[0] == 'Y';
}

/* 非终端一律返回 -1，让调用方提示「请直接用参数」 */
static int p_pick(ui *u, const char *title, const char **items, int n)
{
	plain *p = (plain *)u;
	char buf[64];
	char *line;
	int i;

	if (!isatty(STDIN_FILENO)) return -1;
	line = xasprintf("\n%s\n", title);
	raw(p->fd, line, strlen(line));
	free(line);
	for (i = 0; i < n; i++) {
		line = xasprintf("  %2d) %s\n", i + 1, items[i]);
		raw(p->fd, line, strlen(line));
		free(line);
	}
	raw(p->fd, "选哪个（回车取消）: ", 33);
	if (!fgets(buf, sizeof buf, stdin)) return -1;
	i = atoi(buf);
	if (i < 1 || i > n) return -1;
	return i - 1;
}

static void p_notice(ui *u, const char *msg)
{
	plain *p = (plain *)u;
	char *line;

	p_md_end(p);
	line = xasprintf("\n! %s\n", msg);

	raw(p->fd, line, strlen(line));
	free(line);
}

static void p_status(ui *u, const char *msg)
{
	plain *p = (plain *)u;

	p_md_end(p);
	if (p->in_reasoning) {
		p->in_reasoning = 0;
		raw(p->fd, p->color ? "\033[0m\n" : "\n", p->color ? 5 : 1);
	}
	if (p->color) {
		char *line = xasprintf("\033[2m%s\033[0m\n", msg);

		raw(p->fd, line, strlen(line));
		free(line);
	} else {
		char *line = xasprintf("%s\n", msg);

		raw(p->fd, line, strlen(line));
		free(line);
	}
}

static void p_destroy(ui *u)
{
	plain *p = (plain *)u;

	if (p->tr_ready) tr_free(&p->tr);
	free(u);
}

static const ui_ops k_plain_ops = {
	.reasoning = p_reasoning,
	.content = p_content,
	.tool = p_tool,
	.result = p_result,
	.confirm = p_confirm,
	.pick = p_pick,
	.notice = p_notice,
	.status = p_status,
	.destroy = p_destroy,
};

ui *ui_plain_new(int fd, int color)
{
	plain *p = xmalloc(sizeof *p);

	memset(p, 0, sizeof *p);
	p->base.ops = &k_plain_ops;
	p->fd = fd;
	p->color = color;
	return &p->base;
}

void ui_destroy(ui *u)
{
	if (u && u->ops->destroy) u->ops->destroy(u);
}