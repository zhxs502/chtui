#include <locale.h>
#include <dirent.h>
#include <errno.h>
#include <sys/stat.h>
#include <signal.h>
#include <stdlib.h>
#include <stdio.h>
#include <unistd.h>
#include <string.h>
#include <time.h>

#include "api.h"
#include "cfg.h"
#include "compat.h"
#include "hash.h"
#include "http.h"
#include "json.h"
#include "sec.h"
#include "sess.h"
#include "sig.h"
#include "sse.h"
#include "text.h"
#include "tool.h"
#include "ui.h"
#include "ui_curses.h"
#include "util.h"

static int g_fail;

static int test_stream(const char *bindir);
static int test_sess(const char *tmpdir);
static int test_tools(const char *tmpdir);
static int test_text(void);
static int test_parse_multi(void);
static int test_multi(void);
static int parse_model_list(const char *js, size_t len, char ***out);
/* 把一行显示文本拼回普通字符串（自检用） */
static void ok(int cond, const char *what)
{
	if (cond) {
		printf("  [ok]   %s\n", what);
	} else {
		printf("  [FAIL] %s\n", what);
		g_fail++;
	}
}

static void ok_str(const char *got, const char *want, const char *what)
{
	if (got && want && !strcmp(got, want)) {
		printf("  [ok]   %s\n", what);
	} else {
		printf("  [FAIL] %s\n    得到 %s\n    应得 %s\n", what, got ? got : "(null)",
		       want ? want : "(null)");
		g_fail++;
	}
}

/* 序列化再解回来，验证转义往返 */
static char *roundtrip(const char *src)
{
	bstr w;
	jdoc d;
	char *out = NULL;

	bstr_init(&w);
	bstr_adds(&w, "{\"k\":");
	jw_str(&w, src);
	bstr_addc(&w, '}');
	if (!jdoc_parse(&d, w.s, w.len)) {
		out = jt_dup(d.js, jo_get(d.js, d.t, "k"));
		jdoc_free(&d);
	}
	bstr_free(&w);
	return out;
}

/* ---------- hash ---------- */

static int test_hash(void)
{
	uint8_t d[32];
	char hx[65], err[256];
	struct {
		size_t n;
		const char *hex;
	} pad[] = {
		{55, "9f4390f8d30c2dd9"}, {56, "b35439a4ac6f0948"}, {63, "7d3e74a05d7db15b"},
		{64, "ffe054fe7ae0cb6d"}, {65, "635361c48bb9eab1"}, {111, "6374f73208854473"},
		{112, "f54353008a255326"}, {119, "31eba51c313a5c08"}, {120, "2f3d335432c70b58"},
		{127, "c57e9278af78fa3c"}, {128, "6836cf13bac400e9"}, {129, "c12cb024a2e5551c"},
	};
	size_t i;

	ok(hash_selftest(err, sizeof err), "hash_selftest 内嵌向量全过");
	if (!hash_selftest(err, sizeof err)) printf("     %s\n", err);

	hash_sha256("abc", 3, d);
	hash_tohex(d, 32, hx);
	ok_str(hx, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
	       "sha256(\"abc\")");
	hash_sha256("", 0, d);
	hash_tohex(d, 32, hx);
	ok_str(hx, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
	       "sha256(\"\")");

	for (i = 0; i < sizeof pad / sizeof pad[0]; i++) {
		char *buf = xmalloc(pad[i].n + 1);
		char what[64];

		memset(buf, 'a', pad[i].n);
		hash_sha256(buf, pad[i].n, d);
		hash_tohex(d, 32, hx);
		snprintf(what, sizeof what, "padding 边界：%zu 个 a", pad[i].n);
		ok(!strncmp(hx, pad[i].hex, 16), what);
		free(buf);
	}
	return 1;
}

/* ---------- json ---------- */

static int test_json(void)
{
	const char *js = "{\"a\":1,\"b\":[1,2,3],\"c\":{\"d\":\"中\"},\"e\":true}";
	jdoc d;
	const char *cases[] = {"纯文本", "引号\"和反斜杠\\", "换行\n制表\t回车\r",
			       "control \x01\x02\x1f", "中文 + emoji 😀 + café", ""};

	ok(!jdoc_parse(&d, js, strlen(js)), "jsmn：解析对象");
	ok(ja_len(jo_get(d.js, d.t, "b")) == 3, "jsmn：数组长度");
	ok(jt_int(d.js, jo_get(d.js, d.t, "a"), 0) == 1, "jsmn：取整数");
	ok(jt_bool(d.js, jo_get(d.js, d.t, "e"), 0) == 1, "jsmn：取布尔");
	{
		char *s = jt_dup(d.js, jo_get(d.js, jo_get(d.js, d.t, "c"), "d"));

		ok_str(s, "中", "jsmn：\\u 转义还原成中文");
		free(s);
	}
	jdoc_free(&d);

	/* 5000 个元素，token 得能自动扩容 */
	{
		bstr b;
		int i;

		bstr_init(&b);
		bstr_addc(&b, '[');
		for (i = 0; i < 5000; i++) {
			if (i) bstr_addc(&b, ',');
			bstr_addf(&b, "%d", i);
		}
		bstr_addc(&b, ']');
		ok(!jdoc_parse(&d, b.s, b.len), "jsmn：5000 元素自动扩容");
		ok(ja_len(d.t) == 5000, "jsmn：5000 个元素都在");
		jdoc_free(&d);
		bstr_free(&b);
	}

	printf("\n-- 转义往返 --\n");
	for (size_t i = 0; i < sizeof cases / sizeof cases[0]; i++) {
		char *r = roundtrip(cases[i]);

		ok_str(r, cases[i], cases[i][0] ? cases[i] : "(空串)");
		free(r);
	}
	return 1;
}

/* ---------- 非流式响应 ---------- */

static int test_fixtures(void)
{
	const char *ok_body =
		"{\"model\":\"m\",\"choices\":[{\"message\":{\"role\":\"assistant\","
		"\"content\":\"你好\"},\"finish_reason\":\"stop\"}],"
		"\"usage\":{\"prompt_tokens\":3,\"completion_tokens\":4,\"total_tokens\":7}}";
	api_reply r;
	char err[512];

	printf("\n-- 响应解析（非流式）--\n");
	memset(&r, 0, sizeof r);
	if (!api_parse_completion(ok_body, strlen(ok_body), &r, err, sizeof err)) {
		ok_str(r.content, "你好", "正常响应：content");
		ok(r.ptok == 3 && r.ctok == 4 && r.ttok == 7, "正常响应：usage 三个数");
		ok(!r.truncated, "正常响应：finish_reason=stop");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	api_reply_free(&r);

	{
		const char *b = "{\"detail\":{\"error\":{\"message\":\"模型不存在\"}}}";
		char *e = api_extract_error(b, strlen(b));

		ok_str(e, "模型不存在", "错误体：detail.error.message");
		free(e);
	}
	{
		const char *b = "{\"detail\":\"没授权\"}";
		char *e = api_extract_error(b, strlen(b));

		ok_str(e, "没授权", "错误体：detail 是字符串");
		free(e);
	}
	{
		const char *b = "{\"choices\":[{\"message\":{\"content\":\"\"},"
				"\"finish_reason\":\"length\"}],\"usage\":{}}";
		api_reply r2;
		int rc;

		memset(&r2, 0, sizeof r2);
		rc = api_parse_completion(b, strlen(b), &r2, err, sizeof err);
		ok(rc != 0 && (strstr(err, "空") != NULL || strstr(err, "length") != NULL),
		   "content 为空 + length 被当成错误报出来");
		api_reply_free(&r2);
	}
	return 1;
}

static char *lt(const mline *l)
{
	bstr b;
	int i;

	bstr_init(&b);
	for (i = 0; i < l->n; i++) bstr_adds(&b, l->r[i].s);
	return bstr_steal(&b);
}

static int run_has(const mline *l, const char *text, int st)
{
	int i;

	for (i = 0; i < l->n; i++)
		if ((l->r[i].st & st) == st && strstr(l->r[i].s, text)) return 1;
	return 0;
}

static int test_text(void)
{
	uint32_t cp;
	transcript t;
	char *x;

	printf("\n-- UTF-8 / 折行 / markdown --\n");
	ok(u8_decode("a", 1, &cp) == 1 && cp == 'a', "u8：ASCII");
	ok(u8_decode("中", 3, &cp) == 3 && cp == 0x4E2D, "u8：三字节汉字");
	ok(u8_decode("😀", 4, &cp) == 4 && cp == 0x1F600, "u8：四字节 emoji");
	ok(u8_decode("\xff", 1, &cp) == 1 && cp == 0xFFFD, "u8：坏字节退化成 U+FFFD");
	ok(u8_decode("\xe4\xb8", 2, &cp) == 1, "u8：截断的多字节只吃 1 字节");
	ok(u8_width('a') == 1, "宽度：ASCII = 1");
	ok(u8_width(0x4E2D) == 2, "宽度：中文 = 2");
	ok(u8_width(0x1F600) == 2, "宽度：emoji = 2");
	ok(u8_width(0x0301) == 0, "宽度：组合符 = 0");
	ok(u8_len("a中😀") == 3, "字符数不是字节数");
	{
		const char *s = "a中";

		ok(u8_prev(s, 4) == 1, "u8_prev：从末尾退一个字符");
		ok(u8_prev(s, 1) == 0, "u8_prev：退到开头");
	}

	/* 折行 */
	tr_init(&t, 10);
	tr_add(&t, "一二三四五六\n", strlen("一二三四五六\n"), ST_TEXT);
	tr_rewrap(&t);
	ok(t.ndisp == 2, "折行：10 列宽装 5 个汉字，剩下 1 个字另起一行");
	x = lt(&t.disp[0]);
	ok(!strcmp(x, "一二三四五"), "折行：第一行 5 个字");
	free(x);
	x = lt(&t.disp[1]);
	ok(!strcmp(x, "六"), "折行：第二行 1 个字");
	free(x);
	tr_free(&t);

	tr_init(&t, 20);
	tr_add(&t, "abc\ndef\n", 8, ST_TEXT);
	tr_rewrap(&t);
	ok(t.ndisp == 2, "折行：\\n 强制断行");

	/* markdown：粗体 / 斜体 / 行内代码 */
	{
		int base = t.ndisp;

		tr_add(&t, "前面 **粗体** 和 *斜* 还有 `code`\n",
		       strlen("前面 **粗体** 和 *斜* 还有 `code`\n"), ST_TEXT);
		tr_rewrap(&t);
		ok(run_has(&t.disp[base], "粗体", RS_BOLD), "md：**粗体** 带粗体属性");
		ok(run_has(&t.disp[base], "粗体", RS_BOLD) && !run_has(&t.disp[base], "**", 0),
		   "md：星号被吃掉");
		ok(run_has(&t.disp[base], "斜", RS_ITAL), "md：*斜体* 带斜体属性");
		{
			int k, hit = 0;

			for (k = base; k < t.ndisp; k++)
				if (run_has(&t.disp[k], "code", RS_CODE)) hit = 1;
			ok(hit, "md：`行内代码` 带代码属性（可能折到下一行）");
		}
		x = lt(&t.disp[base]);
		ok(strstr(x, "前面 ") == x, "md：正文前缀保留");
		free(x);
	}

	/* 标题 */
	{
		int base = t.ndisp;

		tr_add(&t, "# 一级\n## 二级\n", strlen("# 一级\n## 二级\n"), ST_TEXT);
		tr_rewrap(&t);
		ok(run_has(&t.disp[base], "一级", RS_H1), "md：# 是 H1");
		ok(run_has(&t.disp[base + 1], "二级", RS_H2), "md：## 是 H2");
		x = lt(&t.disp[base]);
		ok(!strcmp(x, "一级"), "md：标题的 # 被去掉");
		free(x);
	}

	/* 列表 / 引用 / 分隔线 */
	{
		int base = t.ndisp;

		tr_add(&t, "- 第一项\n> 引用\n---\n", strlen("- 第一项\n> 引用\n---\n"), ST_TEXT);
		tr_rewrap(&t);
		ok(run_has(&t.disp[base], "\xe2\x80\xa2", 0), "md：无序列表换成圆点");
		ok(run_has(&t.disp[base + 1], "\xe2\x94\x82", RS_QUOTE), "md：引用行左边有竖线");
		ok(run_has(&t.disp[base + 2], "\xe2\x94\x80", RS_MARK), "md：--- 画成分隔线");
	}
	tr_free(&t);

	/* 代码块 */
	tr_init(&t, 40);
	{
		const char *src = "```\nx = 1;\n**不解析**\n```\n";

		tr_add(&t, src, strlen(src), ST_TEXT);
	}
	tr_rewrap(&t);
	ok(t.ndisp == 2, "md：代码块收进 2 行（围栏本身不显示）");
	ok(run_has(&t.disp[0], "x = 1;", RS_CODE), "md：代码块内容是代码属性");
	x = lt(&t.disp[1]);
	ok(!strcmp(x, "**不解析**"), "md：代码块里的 markdown 不当真");
	free(x);
	tr_free(&t);

	/* 表格 */
	tr_init(&t, 40);
	{
		const char *src = "| 名字 | 值 |\n|:---|---:|\n| read | 读文件 |\n| write | 写 |\n";

		tr_add(&t, src, strlen(src), ST_TEXT);
	}
	tr_flush(&t);
	tr_rewrap(&t);
	ok(t.ndisp == 4, "md 表格：表头 + 分隔 + 2 行数据");
	ok(run_has(&t.disp[0], "名字", RS_BOLD), "md 表格：表头加粗");
	ok(run_has(&t.disp[1], "\xe2\x94\xbc", RS_MARK), "md 表格：分隔行有 ┼");
	x = lt(&t.disp[3]);
	ok(strstr(x, "write") != NULL && strstr(x, "写") != NULL, "md 表格：数据行两列都在");
	free(x);
	{
		char *hdr = lt(&t.disp[0]);

		ok(strstr(hdr, " 值") != NULL, "md 表格：右对齐列前面补空格");
		free(hdr);
		ok(mline_width(&t.disp[0]) == mline_width(&t.disp[1]),
		   "md 表格：分隔行和数据行一样宽");
		ok(mline_width(&t.disp[0]) == mline_width(&t.disp[3]),
		   "md 表格：数据行宽度对齐");
	}
	tr_free(&t);

	/* 单元格里有 markdown 标记时，量宽必须按「渲染之后」算：
	   **名字** 只占 4 列，不能按 8 列去撑列宽，否则表头比内容窄一截 */
	tr_init(&t, 40);
	{
		const char *src = "| **名字** | `值` |\n|---|---|\n| a | **b** |\n| 长一点 | c |\n";

		tr_add(&t, src, strlen(src), ST_TEXT);
	}
	tr_flush(&t);
	tr_rewrap(&t);
	ok(t.ndisp == 4, "md 表格（带标记）：4 行");
	ok(mline_width(&t.disp[0]) == mline_width(&t.disp[1]),
	   "md 表格（带标记）：表头和分隔行一样宽");
	ok(mline_width(&t.disp[0]) == mline_width(&t.disp[2]), "md 表格（带标记）：数据行不窄");
	ok(run_has(&t.disp[0], "名字", RS_BOLD), "md 表格（带标记）：表头还是粗体");
	tr_free(&t);

	/* 宽度变窄要能重排（表格是提前画好的，不跟着重排，这条只测普通文本） */
	tr_init(&t, 40);
	tr_add(&t, "一二三四五六七八九十\n", strlen("一二三四五六七八九十\n"), ST_TEXT);
	tr_rewrap(&t);
	ok(t.ndisp == 1, "折行：40 列装得下 10 个汉字");
	t.width = 10;
	t.dirty = 1;
	tr_rewrap(&t);
	x = lt(&t.disp[0]);
	ok(t.ndisp == 2 && !strcmp(x, "一二三四五"), "折行：宽度变窄后重排出 2 行");
	free(x);
	tr_free(&t);
	return 1;
}

/* ---------- 沙箱 / 审计自检 ---------- */

static int yes_confirm(const char *msg)
{
	(void)msg;
	return 1;
}

static int no_confirm(const char *msg)
{
	(void)msg;
	return 0;
}

/* ---------- 自测用的临时目录清理 ---------- */

static void t_clean_dir(const char *path)
{
#ifdef _WIN32
	WIN32_FIND_DATAA fd;
	HANDLE h;
	char pat[700];

	snprintf(pat, sizeof pat, "%s/*", path);
	h = FindFirstFileA(pat, &fd);
	if (h != INVALID_HANDLE_VALUE) {
		do {
			char sub[700];

			if (!strcmp(fd.cFileName, ".") || !strcmp(fd.cFileName, "..")) continue;
			snprintf(sub, sizeof sub, "%s/%s", path, fd.cFileName);
			if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) t_clean_dir(sub);
			else DeleteFileA(sub);
		} while (FindNextFileA(h, &fd));
		FindClose(h);
	}
	RemoveDirectoryA(path);
#else
	char *cmd = xasprintf("rm -rf %s", path);

	if (system(cmd)) { }
	free(cmd);
#endif
}

static int t_getpid(void)
{
#ifdef _WIN32
	return (int)_getpid();
#else
	return (int)getpid();
#endif
}

/* ---------- 会话存档 ---------- */

static int test_sess(const char *tmpdir)
{
	char dir[512], bad[512], err[512];
	cfg fake;
	sess *s = NULL;
	char *real;
	FILE *f;

	printf("\n-- 会话存档 --\n");
	snprintf(dir, sizeof dir, "%s/chtui-sesstest-%d", tmpdir, t_getpid());
	t_clean_dir(dir);
	memset(&fake, 0, sizeof fake);
	fake.model = "test-model";
	fake.url = "http://example/x";

	s = sess_create(dir, NULL, &fake, "系统提示");
	ok(s->fd < 0, "建会话：先不落盘（一句没说就退出不该留空文件）");
	{
		FILE *pf = fopen(s->path, "rb");

		ok(pf == NULL, "建会话：磁盘上还没有文件");
		if (pf) fclose(pf);
	}
	{
		smsg m;

		memset(&m, 0, sizeof m);
		m.role = "user";
		m.content = "带\"引号\"和\n换行 还有中文";
		sess_add(s, &m);
		ok(s->fd >= 0, "写第一条消息时文件才建出来");
		ok(s->nlines == 2, "head 占第 1 行，消息在第 2 行");
		ok(s->m[s->n - 1].line == 2, "user 消息落在第 2 行");
		m.role = "assistant";
		m.content = "回答\n第二行";
		m.reasoning = "想一想";
		sess_add(s, &m);
		ok(s->m[s->n - 1].line == 3, "assistant 落在第 3 行");
		m.role = "assistant";
		m.content = NULL;
		m.reasoning = NULL;
		m.tool_calls = "[{\"id\":\"call_1\",\"type\":\"function\","
			       "\"function\":{\"name\":\"read\",\"arguments\":\"{}\"}}]";
		sess_add(s, &m);
		ok(s->m[s->n - 1].line == 4, "带 tool_calls 的落在第 4 行");
		sess_meta(s, 10, 20, 30, 123);
		ok(s->nlines == 5, "meta 之后共 5 行");
	}
	real = xstrdup(s->path);
	sess_free(s);

	s = sess_load(real, err, sizeof err);
	ok(s != NULL, "重新加载成功");
	if (s) {
		ok(s->n == 3, "3 条消息");
		ok(!strcmp(s->m[0].content, "带\"引号\"和\n换行 还有中文"),
		   "转义往返：引号 / 换行 / 中文都对");
		ok(s->m[1].reasoning && !strcmp(s->m[1].reasoning, "想一想"), "reasoning 存下来了");
		ok(s->m[2].tool_calls && strstr(s->m[2].tool_calls, "call_1"), "tool_calls 原样存下来了");
		ok(s->m[2].content == NULL, "content 为 null 的情况也认得");
		ok(s->ptok == 10 && s->ctok == 20 && s->ttok == 30 && s->ms_total == 123,
		   "meta 累加正确");
		ok(s->m[0].line == 2 && s->m[1].line == 3 && s->m[2].line == 4,
		   "重载后行号不变（regen 要用）");
		ok(s->fd >= 0, "续写模式重新打开");
		ok(s->title && strstr(s->title, "带") != NULL, "标题取第一句用户输入");
		sess_free(s);
	}

	/* 回归：首轮那条 user 是 soft 进去的（文件都还没建），commit 必须把它落盘，
	   否则「退出后首轮用户输入被吞、模型回复还在」 */
	{
		sess *q = sess_create(dir, NULL, &fake, "");
		char *qp = xstrdup(q->path), e2[512];
		smsg m1, m2;
		sess *r2;

		memset(&m1, 0, sizeof m1);
		m1.role = "user";
		m1.content = "第一句";
		sess_add_soft(q, &m1);
		memset(&m2, 0, sizeof m2);
		m2.role = "assistant";
		m2.content = "回答";
		sess_commit(q);
		sess_add(q, &m2);
		sess_free(q);

		r2 = sess_load(qp, e2, sizeof e2);
		ok(r2 && r2->n == 2, "首轮：soft 进去的 user 也落了盘（2 条）");
		ok(r2 && r2->n == 2 && r2->m[0].role && !strcmp(r2->m[0].role, "user"),
		   "首轮：user 排在 assistant 前面");
		sess_free(r2);
		free(qp);
	}

	/* compact / fork / regen */
	{
		sess *c2 = sess_create(dir, NULL, &fake, "");
		char *p2 = xstrdup(c2->path), err2[512];
		msg *mm;
		int nm, i;
		sess *fk;

		for (i = 0; i < 3; i++) {
			smsg q, a2;
			char *t = xasprintf("问题%d", i), *t2 = xasprintf("回答%d", i);

			memset(&q, 0, sizeof q);
			q.role = "user";
			q.content = t;
			sess_add(c2, &q);
			memset(&a2, 0, sizeof a2);
			a2.role = "assistant";
			a2.content = t2;
			sess_add(c2, &a2);
			free(t);
			free(t2);
		}
		ok(c2->n == 6, "压缩前 6 条消息");
		ok(sess_est_tokens(c2, 0, 6) > 0, "token 估算不是 0");

		sess_compact_add(c2, 0, 4, "前面四条的摘要", 999);
		mm = sess_to_msgs(c2, &nm);
		ok(nm == 3, "压缩后只送 3 条（摘要 + 后两条）");
		ok(nm == 3 && mm[0].role && strstr(mm[0].content, "摘要") != NULL,
		   "压缩后第一条是摘要");
		ok(nm == 3 && !strcmp(mm[2].content, "回答2"), "摘要后面接的是没被压掉的消息");
		for (i = 0; i < nm; i++) msg_free(&mm[i]);
		free(mm);

		fk = sess_fork(c2, 4, &fake, err2, sizeof err2);
		ok(fk && fk->n == 4, "fork：留前 4 条");
		ok(fk && fk->parent && !strcmp(fk->parent, c2->id), "fork：parent 指向原会话");
		ok(fk && fk->path && strcmp(fk->path, c2->path), "fork：是个新文件");
		ok(fk && !fk->has_cm, "fork：边界之后的 compact 事件没被带过来");
		sess_free(fk);

		fk = sess_fork(c2, -1, &fake, err2, sizeof err2);
		ok(fk && fk->n == 6, "fork 全部：6 条消息");
		ok(fk && fk->has_cm && fk->cm.to == 4, "fork 全部：compact 事件跟着走");
		sess_free(fk);

		{
			char *txt = sess_regen(c2, 1, err2, sizeof err2);

			ok(txt && !strcmp(txt, "问题1"), "regen：取回被撤掉的那句原文");
			ok(c2->n == 2, "regen：内存里只剩前 2 条");
			ok(!c2->has_cm, "regen：摘要覆盖的消息被截掉了，事件也作废");
			free(txt);
		}
		sess_free(c2);
		c2 = sess_load(p2, err2, sizeof err2);
		ok(c2 && c2->n == 2, "regen：重载后文件确实变短了");
		sess_free(c2);
		free(p2);
	}

	/* 坏行 */
	snprintf(bad, sizeof bad, "%s/bad.jsonl", dir);
	f = fopen(bad, "wb");
	if (f) {
		fputs("{\"t\":\"head\",\"id\":\"x\"}\n", f);
		fputs("这不是 JSON\n", f);
		fclose(f);
	}
	s = sess_load(bad, err, sizeof err);
	ok(s == NULL, "坏行：加载失败而不是猜");
	ok(strstr(err, "第 2 行") != NULL, "坏行：报出了行号 2");

	{
		char *found = sess_find(dir, "last");

		ok(found != NULL, "sess_find(last) 找到了");
		free(found);
	}

	t_clean_dir(dir);
	free(real);
	return 1;
}

/* ---------- 工具 ---------- */

static int tool_ok(const cfg *cf, const char *name, const char *args)
{
	tool_res r;
	int rc = tool_run(cf, name, args, &r);
	int ok2 = r.ok;

	if (!ok2) printf("     工具说：%s\n", r.out ? r.out : "(无)");
	tool_res_free(&r);
	return rc == 0 && ok2;
}

static int tool_fails(const cfg *cf, const char *name, const char *args, const char *needle)
{
	tool_res r;
	int hit = 0;

	tool_run(cf, name, args, &r);
	if (!r.ok && r.out && strstr(r.out, needle)) hit = 1;
	else printf("     期望失败含「%s」，实际：ok=%d out=%s\n", needle, r.ok,
		    r.out ? r.out : "(无)");
	tool_res_free(&r);
	return hit;
}

static int test_tools(const char *tmpdir)
{
	char dir[512], f1[600], f2[600], f3[600];
	cfg cf;
	char args[2048];

	printf("\n-- 工具（read/write/edit/shell + 哈希守卫）--\n");
	snprintf(dir, sizeof dir, "%s/chtui-tooltest-%d", tmpdir, t_getpid());
	snprintf(f1, sizeof f1, "%s/a.txt", dir);
	snprintf(f2, sizeof f2, "%s/b.txt", dir);
	snprintf(f3, sizeof f3, "%s/c.txt", dir);
	t_clean_dir(dir);
	mkdir(dir, 0700);
	memset(&cf, 0, sizeof cf);
	cf.read_slice = 65536;
	cf.read_max = 4194304;
	cf.read_image_max = 5242880;
#ifdef _WIN32
	cf.shell_bin = "cmd.exe";
#else
	cf.shell_bin = "sh";
#endif
	cf.shell_timeout = 1;
	cf.shell_max_out = 32768;
	tool_init();

	snprintf(args, sizeof args, "{\"path\":\"%s\",\"content\":\"a\\nb\\nc\\n\"}", f1);
	ok(tool_ok(&cf, "write", args), "write：不存在的文件可以直接建");
	ok(guard_count() == 1, "write 之后守卫表里有它");

	tool_init();
	ok(tool_fails(&cf, "write", args, "还没用 read 读过"), "write：没 read 过就改 → 拒绝");

	snprintf(args, sizeof args, "{\"path\":\"%s\"}", f1);
	ok(tool_ok(&cf, "read", args), "read：读成功并入守卫");
	{
		FILE *ap = fopen(f1, "ab");

		if (ap) {
			fputs("zzz", ap);
			fclose(ap);
		}
	}
	snprintf(args, sizeof args, "{\"path\":\"%s\",\"content\":\"新内容\\n\"}", f1);
	ok(tool_fails(&cf, "write", args, "不一样了"), "write：read 之后文件被外部改了 → 拒绝");

	snprintf(args, sizeof args, "{\"path\":\"%s\"}", f1);
	tool_ok(&cf, "read", args);
	snprintf(args, sizeof args, "{\"path\":\"%s\",\"content\":\"a\\nb\\nc\\n\"}", f1);
	ok(tool_ok(&cf, "write", args), "write：重新 read 之后可以覆盖");

	/* offset / limit：按字符切（0 起） */
	snprintf(args, sizeof args, "{\"path\":\"%s\",\"offset\":2,\"limit\":1}", f1);
	{
		tool_res r;

		tool_run(&cf, "read", args, &r);
		ok(r.ok && r.out && strstr(r.out, "第 2-2 个字符") != NULL, "read：offset/limit 按字符切");
		ok(r.ok && r.out && strncmp(r.out, "b", 1) == 0, "read：offset=2 落在字符 b 上");
		tool_res_free(&r);
	}
	/* 中文按字符算，不按字节 */
	{
		char *p2 = xasprintf("%s/cn.txt", dir);

		snprintf(args, sizeof args, "{\"path\":\"%s\",\"content\":\"你好世界\"}", p2);
		tool_ok(&cf, "write", args);
		snprintf(args, sizeof args, "{\"path\":\"%s\",\"offset\":1,\"limit\":2}", p2);
		{
			tool_res r;

			tool_run(&cf, "read", args, &r);
			ok(r.ok && r.out && strncmp(r.out, "好世", strlen("好世")) == 0,
			   "read：中文按字符偏移，不会劈开字节");
			ok(r.ok && r.out && strstr(r.out, "第 1-2 个字符") != NULL, "read：中文的字符计数也对");
			tool_res_free(&r);
		}
		free(p2);
	}

	snprintf(args, sizeof args, "{\"path\":\"%s\",\"old_text\":\"b\",\"new_text\":\"B\"}", f1);
	ok(tool_ok(&cf, "edit", args), "edit：唯一匹配可以换");
	snprintf(args, sizeof args, "{\"path\":\"%s\"}", f1);
	{
		tool_res r;

		tool_run(&cf, "read", args, &r);
		ok(r.ok && r.out && strstr(r.out, "a\nB\nc\n") != NULL, "edit：内容确实换了");
		tool_res_free(&r);
	}

	snprintf(args, sizeof args, "{\"path\":\"%s\",\"old_text\":\"不存在的段落\",\"new_text\":\"x\"}", f1);
	ok(tool_fails(&cf, "edit", args, "没找到"), "edit：old_text 不存在 → 报没找到");
	{
		FILE *fp = fopen(f2, "w");

		if (fp) {
			fputs("xx\n", fp);
			fclose(fp);
		}
	}
	snprintf(args, sizeof args, "{\"path\":\"%s\"}", f2);
	tool_ok(&cf, "read", args);
	snprintf(args, sizeof args, "{\"path\":\"%s\",\"old_text\":\"x\",\"new_text\":\"y\"}", f2);
	ok(tool_fails(&cf, "edit", args, "不止一次"), "edit：多处匹配 → 要求给更多上下文");

	snprintf(args, sizeof args, "{\"path\":\"%s/nope.txt\"}", dir);
	ok(tool_fails(&cf, "read", args, "不存在"), "read：文件不存在 → 报错");

	/* 图片：按扩展名识别，返回 data URL 而不是乱码文本 */
	{
		char *img = xasprintf("%s/pic.png", dir);
		FILE *fp = fopen(img, "wb");
		tool_res r;
		static const unsigned char png[] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a,
						   0, 0, 0, 0x0d, 'I', 'H', 'D', 'R', 0, 0, 0, 1, 0, 0, 0, 1,
						   8, 6, 0, 0, 0, 0x1f, 0x15, 0xc4, 0x89, 0, 0, 0, 0x0a, 'I',
						   'D', 'A', 'T', 0x78, 0x9c, 0x63, 0x00, 0x01, 0x00, 0x00,
						   0x05, 0x00, 0x01, 0x0d, 0x0a, 0x2d, 0xb4, 0, 0, 0, 0x49, 'E',
						   'N', 'D', 0xae, 0x42, 0x60, 0x82};

		if (fp) {
			fwrite(png, 1, sizeof png, fp);
			fclose(fp);
		}
		snprintf(args, sizeof args, "{\"path\":\"%s\"}", img);
		tool_run(&cf, "read", args, &r);
		ok(r.ok && r.images && strstr(r.images, "\"data:image/png;base64,iVBORw0KGgo") != NULL,
		   "read：png 当图片读，产出 data URL");
		ok(r.ok && r.out && strstr(r.out, "读了图片") && strchr(r.out, '\n') == NULL,
		   "read：图片的文本说明不带乱码");
		tool_res_free(&r);
		snprintf(args, sizeof args, "{\"path\":\"%s\",\"content\":\"x\"}", img);
		ok(tool_ok(&cf, "write", args), "write：看过的图片也能被覆盖（守卫里有哈希）");
		free(img);
	}

#ifdef _WIN32
	{
		const char *cm_exit3 = "{\"command\":\"echo hi & exit /b 3\"}";
		const char *cm_err = "{\"command\":\"echo out & echo err 1>&2\"}";
		const char *cm_slow = "{\"command\":\"ping -n 6 127.0.0.1 >nul\"}";
#else
	{
		const char *cm_exit3 = "{\"command\":\"echo hi; exit 3\"}";
		const char *cm_err = "{\"command\":\"echo out; echo err 1>&2\"}";
		const char *cm_slow = "{\"command\":\"sleep 5\"}";
#endif
	ok(tool_ok(&cf, "shell", cm_exit3), "shell：能跑");
	{
		tool_res r;

		tool_run(&cf, "shell", cm_exit3, &r);
		ok(r.out && strstr(r.out, "hi") && strstr(r.out, "[退出码 3]"),
		   "shell：stdout 和退出码都在");
		tool_res_free(&r);
	}
	ok(tool_ok(&cf, "shell", cm_err), "shell：stderr 合并");
	{
		tool_res r;
		long a, b;
		long ms;

		a = chtui_now_ms();
		tool_run(&cf, "shell", cm_slow, &r);
		b = chtui_now_ms();
		ms = b - a;
		ok(r.out && strstr(r.out, "超时"), "shell：超时被终止");
		ok(ms < 4000, "shell：超时真的掐断了（没等满 5 秒）");
		tool_res_free(&r);
	}
	}
	cf.deny[0] = "rm -rf /";
	cf.ndeny = 1;
	ok(tool_fails(&cf, "shell", "{\"command\":\"rm -rf /\"}", "黑名单"), "shell：黑名单拦下");
	cf.ndeny = 0;

	{
		bstr b;
		jdoc d;

		bstr_init(&b);
		cf.tools[0] = "read";
		cf.tools[1] = "write";
		cf.tools[2] = "edit";
		cf.tools[3] = "shell";
		cf.ntools = 4;
		tool_schema(&b, &cf, 0);
		ok(!jdoc_parse(&d, b.s, b.len), "tool_schema 输出是合法 JSON");
		ok(ja_len(d.t) == 4, "tool_schema：4 个工具");
		jdoc_free(&d);
		bstr_free(&b);
	}

	/* schema_file 覆盖工具提示词 */
	{
		FILE *fp = fopen(f3, "wb");

		if (fp) {
			fputs("[{\"type\":\"function\",\"function\":{\"name\":\"read\","
			      "\"description\":\"自定义的读文件说明\","
			      "\"parameters\":{\"type\":\"object\","
			      "\"properties\":{\"path\":{\"type\":\"string\"}},"
			      "\"required\":[\"path\"]}}}]",
			      fp);
			fclose(fp);
		}
		cf.schema_file = f3;
		{
			bstr b;
			char *pretty;

			bstr_init(&b);
			tool_schema(&b, &cf, 0);
			ok(strstr(b.s, "自定义的读文件说明") != NULL, "schema_file：请求里的工具说明被换掉了");
			ok(strstr(b.s, "读一个文本文件") == NULL, "schema_file：内置说明不再出现");
			bstr_free(&b);

			pretty = tool_schema_pretty(&cf);
			ok(strstr(pretty, "自定义的读文件说明") != NULL, "--sysprompt 打的是覆盖后的版本");
			free(pretty);
		}
		cf.schema_file = NULL;
	}

	tool_init();
	t_clean_dir(dir);
	return 1;
}

static int test_sec(const char *tmpdir)
{
	cfg cf;
	char root[512], in[600], out[600], why[512], audit[600];
	FILE *f;

	printf("\n-- 沙箱 / 审计 --\n");
	snprintf(root, sizeof root, "%s/chtui-sectest-%d", tmpdir, t_getpid());
	snprintf(in, sizeof in, "%s/a.txt", root);
	snprintf(out, sizeof out, "%sX/a.txt", root);
	{
		char rootx[600];
		FILE *tf;

		snprintf(rootx, sizeof rootx, "%sX", root);
		t_clean_dir(root);
		t_clean_dir(rootx);
		mkdir(root, 0700);
		mkdir(rootx, 0700);
		tf = fopen(in, "wb");
		if (tf) fclose(tf);
	}
	memset(&cf, 0, sizeof cf);
	cf.roots[0] = root;
	cf.nroots = 1;
	cf.outside_policy = "deny";
	cf.bindir = (char *)tmpdir;

	ok(sec_inside(&cf, in), "沙箱内：根目录下的文件");
	ok(sec_inside(&cf, root), "沙箱内：根目录自己");
	ok(!sec_inside(&cf, out), "沙箱外：/root 有同前缀的 /rootX 不算在内（目录边界）");
	ok(!sec_inside(&cf, "/etc/hostname"), "沙箱外：/etc/hostname");
	cf.nroots = 0;
	ok(sec_inside(&cf, "/etc/hostname"), "没配沙箱 = 全部放行");
	cf.nroots = 1;

	cf.outside_policy = "deny";
	ok(!sec_check_path(&cf, 0, out, why, sizeof why), "policy=deny：沙箱外拒绝");
	ok(strstr(why, "沙箱外") != NULL, "拒绝理由说得清");
	cf.outside_policy = "allow";
	ok(sec_check_path(&cf, 0, out, why, sizeof why), "policy=allow：沙箱外放行");
	cf.outside_policy = "ask";
	sec_set_confirm(NULL);
	ok(!sec_check_path(&cf, 0, out, why, sizeof why), "policy=ask 但没有交互界面：拒绝");
	sec_set_confirm(yes_confirm);
	ok(sec_check_path(&cf, 0, out, why, sizeof why), "policy=ask 且用户按 y：放行");
	sec_set_confirm(no_confirm);
	ok(!sec_check_path(&cf, 0, out, why, sizeof why), "policy=ask 且用户按 n：拒绝");
	ok(sec_check_path(&cf, 1, in, why, sizeof why), "沙箱内不问，直接放行");
	sec_set_confirm(NULL);

	/* 黑名单 */
	cf.deny[0] = "rm -rf /";
	cf.ndeny = 1;
	{
		char *m = sec_shell_check(&cf, "rm -rf /tmp/x");

		ok(m != NULL && strstr(m, "黑名单") != NULL, "shell 黑名单：命中");
		free(m);
		ok(sec_shell_check(&cf, "ls -l") == NULL, "shell 黑名单：没命中就放行");
	}
	cf.ndeny = 0;

	/* 审计 */
	snprintf(audit, sizeof audit, "%s/audit.jsonl", tmpdir);
	unlink(audit);
	cf.audit = audit;
	cf.audit_inside = 0;
	sec_audit(&cf, "read", "{\"path\":\"/etc/x\"}", "/etc/x", 0, 0, 0, "denied", 3);
	f = fopen(audit, "rb");
	ok(f != NULL, "沙箱外操作写了审计");
	if (f) {
		char buf[1024];
		size_t n = fread(buf, 1, sizeof buf - 1, f);

		buf[n] = 0;
		ok(strstr(buf, "\"inside\":false") && strstr(buf, "\"guard\":\"denied\""),
		   "审计行里有 inside 和 guard");
		ok(strstr(buf, "\"name\":\"read\"") != NULL, "审计行里有工具名");
		fclose(f);
	}
	{
		long before;

		before = 0;
		f = fopen(audit, "rb");
		if (f) {
			fseek(f, 0, SEEK_END);
			before = ftell(f);
			fclose(f);
		}
		sec_audit(&cf, "read", "{}", "/home/ok", 1, 0, 1, "hash_ok", 1);
		f = fopen(audit, "rb");
		if (f) {
			fseek(f, 0, SEEK_END);
			ok(ftell(f) == before, "沙箱内操作默认不记审计");
			fclose(f);
		}
		cf.audit_inside = 1;
		sec_audit(&cf, "read", "{}", "/home/ok", 1, 0, 1, "hash_ok", 1);
		f = fopen(audit, "rb");
		if (f) {
			fseek(f, 0, SEEK_END);
			ok(ftell(f) > before, "audit_inside_roots=true 时沙箱内也记");
			fclose(f);
		}
	}
	unlink(audit);
	{
		char rootx[600];

		snprintf(rootx, sizeof rootx, "%sX", root);
		t_clean_dir(root);
		t_clean_dir(rootx);
	}
	return 1;
}

/* ---------- 非流式：Anthropic / Gemini ---------- */

static int test_parse_multi(void)
{
	api_reply r;
	char err[512];
	const char *ant =
		"{\"model\":\"claude-x\",\"stop_reason\":\"tool_use\",\"usage\":"
		"{\"input_tokens\":10,\"output_tokens\":5},\"content\":["
		"{\"type\":\"text\",\"text\":\"我看看\"},"
		"{\"type\":\"tool_use\",\"id\":\"toolu_9\",\"name\":\"read\","
		"\"input\":{\"path\":\"/etc/x\"}}]}";
	const char *gem =
		"{\"candidates\":[{\"content\":{\"parts\":[{\"text\":\"我看看\"},"
		"{\"functionCall\":{\"name\":\"read\",\"args\":{\"path\":\"/etc/x\"}}}]},"
		"\"finishReason\":\"STOP\"}],\"usageMetadata\":"
		"{\"promptTokenCount\":7,\"candidatesTokenCount\":3,\"totalTokenCount\":10}}";

	printf("\n-- 非流式响应（Anthropic / Gemini 形状）--\n");
	memset(&r, 0, sizeof r);
	r.prov = PROV_ANTHROPIC;
	if (!api_parse_completion(ant, strlen(ant), &r, err, sizeof err)) {
		ok(r.content && !strcmp(r.content, "我看看"), "Anthropic 非流式：text 块");
		ok(r.tool_calls && strstr(r.tool_calls, "\"toolu_9\"") != NULL,
		   "Anthropic 非流式：tool_use 有 id");
		ok(r.ptok == 10 && r.ctok == 5, "Anthropic 非流式：input/output tokens");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	api_reply_free(&r);

	memset(&r, 0, sizeof r);
	r.prov = PROV_GEMINI;
	if (!api_parse_completion(gem, strlen(gem), &r, err, sizeof err)) {
		ok(r.content && !strcmp(r.content, "我看看"), "Gemini 非流式：text part");
		ok(r.tool_calls && strstr(r.tool_calls, "read") != NULL,
		   "Gemini 非流式：functionCall 转成统一形状");
		ok(r.ptok == 7 && r.ctok == 3 && r.ttok == 10, "Gemini 非流式：usageMetadata");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	api_reply_free(&r);
	return 1;
}

/* ---------- 多供应商 / 思考强度 / 图片请求 ---------- */

static void free_names(char **v, int n)
{
	int i;

	for (i = 0; i < n; i++) free(v[i]);
	free(v);
}

static int test_multi(void)
{
	cfg c;
	msg m[2];
	bstr b;
	jdoc d;
	char *u;
	char **v = NULL;
	int n;

	printf("\n-- 多供应商 / 思考强度 / 图片请求 --\n");
	memset(&c, 0, sizeof c);
	memset(m, 0, sizeof m);
	c.provider = "openai";
	c.url = "https://x/v1/chat/completions";
	c.model = "m1";
	c.max_tokens = 4096;
	c.stream = 1;
	c.thinking = "auto";
	m[0] = msg_make("user", "看图");
	m[0].images = xstrdup("[\"data:image/png;base64,AAAA\"]");

	bstr_init(&b);
	api_build_request(&b, &c, m, 1, 1);
	{
		int pr = jdoc_parse(&d, b.s, b.len);

		ok(!pr, "OpenAI 图片请求：合法 JSON");
		if (!pr) jdoc_free(&d);
	}
	ok(strstr(b.s, "\"image_url\"") && strstr(b.s, "data:image/png;base64,AAAA"),
	   "OpenAI 图片请求：user content 里带 image_url");
	ok(!strstr(b.s, "reasoning_effort"), "OpenAI：thinking=auto 不发 reasoning_effort");
	bstr_free(&b);

	c.thinking = "high";
	bstr_init(&b);
	api_build_request(&b, &c, m, 1, 1);
	ok(strstr(b.s, "\"reasoning_effort\":\"high\"") != NULL, "OpenAI：thinking=high → reasoning_effort=high");
	bstr_free(&b);
	c.thinking = "off";
	bstr_init(&b);
	api_build_request(&b, &c, m, 1, 1);
	ok(strstr(b.s, "\"reasoning_effort\":\"none\"") != NULL, "OpenAI：thinking=off → reasoning_effort=none");
	bstr_free(&b);

	c.provider = "anthropic";
	c.url = "";
	c.model = "claude-x";
	c.thinking = "high";
	bstr_init(&b);
	api_build_request(&b, &c, m, 1, 1);
	{
		int pr = jdoc_parse(&d, b.s, b.len);

		ok(!pr, "Anthropic 图片请求：合法 JSON");
		if (!pr) jdoc_free(&d);
	}
	ok(strstr(b.s, "\"thinking\":{\"type\":\"enabled\",\"budget_tokens\":16384}") != NULL,
	   "Anthropic：high → budget_tokens 16384");
	ok(strstr(b.s, "\"type\":\"image\"") && strstr(b.s, "\"media_type\":\"image/png\"") &&
		   strstr(b.s, "\"data\":\"AAAA\""),
	   "Anthropic 图片请求：image/base64 块");
	bstr_free(&b);
	c.thinking = "auto";
	bstr_init(&b);
	api_build_request(&b, &c, m, 1, 1);
	ok(!strstr(b.s, "\"thinking\""), "Anthropic：thinking=auto 不发 thinking");
	bstr_free(&b);

	c.provider = "gemini";
	c.model = "gem-x";
	c.thinking = "medium";
	bstr_init(&b);
	api_build_request(&b, &c, m, 1, 1);
	{
		int pr = jdoc_parse(&d, b.s, b.len);

		ok(!pr, "Gemini 图片请求：合法 JSON");
		if (!pr) jdoc_free(&d);
	}
	ok(strstr(b.s, "\"thinkingConfig\":{\"thinkingBudget\":8192}") != NULL,
	   "Gemini：medium → thinkingBudget 8192");
	ok(strstr(b.s, "\"inlineData\":{\"mimeType\":\"image/png\"") && strstr(b.s, "\"data\":\"AAAA\""),
	   "Gemini 图片请求：inlineData 块");
	bstr_free(&b);
	c.thinking = "auto";
	bstr_init(&b);
	api_build_request(&b, &c, m, 1, 1);
	ok(!strstr(b.s, "thinkingConfig"), "Gemini：thinking=auto 不发 thinkingConfig");
	bstr_free(&b);
	msg_free(&m[0]);

	/* 模型列表地址推导 */
	memset(&c, 0, sizeof c);
	c.cur_pi = 0;
	c.nprovs = 0;
	c.provider = "openai";
	c.url = "https://api.deepseek.com/v1/chat/completions";
	u = cfg_models_url(&c);
	ok_str(u, "https://api.deepseek.com/v1/models", "models_url：openai 的 /chat/completions → /models");
	free(u);
	c.provider = "anthropic";
	c.url = "https://api.anthropic.com/v1/messages";
	u = cfg_models_url(&c);
	ok_str(u, "https://api.anthropic.com/v1/models", "models_url：anthropic 的 /messages → /models");
	free(u);
	c.provider = "gemini";
	c.url = "https://generativelanguage.googleapis.com/v1beta/models/gemini-2.5-pro:streamGenerateContent?alt=sse";
	c.model = "gemini-2.5-pro";
	u = cfg_models_url(&c);
	ok_str(u, "https://generativelanguage.googleapis.com/v1beta/models?pageSize=1000",
	       "models_url：gemini 从 streamGenerateContent 地址推回 /models");
	free(u);
	c.url = "";
	u = cfg_models_url(&c);
	ok_str(u, "https://generativelanguage.googleapis.com/v1beta/models?pageSize=1000",
	       "models_url：gemini 默认地址");
	free(u);

	/* 拉回来的清单解析 */
	{
		const char *oa = "{\"object\":\"list\",\"data\":[{\"id\":\"m-a\"},{\"id\":\"m-b\"}]}";
		const char *gm = "{\"models\":[{\"name\":\"models/gemini-x\"},{\"name\":\"models/gemini-y\"}]}";
		const char *bad = "{\"error\":{\"message\":\"nope\"}}";

		n = parse_model_list(oa, strlen(oa), &v);
		ok(n == 2 && !strcmp(v[0], "m-a") && !strcmp(v[1], "m-b"), "模型清单：data[].id");
		free_names(v, n);
		n = parse_model_list(gm, strlen(gm), &v);
		ok(n == 2 && !strcmp(v[0], "gemini-x") && !strcmp(v[1], "gemini-y"),
		   "模型清单：Gemini models[].name，去掉 models/ 前缀");
		free_names(v, n);
		n = parse_model_list(bad, strlen(bad), &v);
		ok(n < 0, "模型清单：错误响应解析不出清单（不覆盖）");
	}
	return 1;
}

static int cmd_selftest(void)
{
	char *bindir = cfg_bindir();

	printf("chtui selftest\n\n-- digest.h --\n");
	test_hash();
	if (!g_fail) test_json();
	if (g_fail) goto out;
	test_stream(bindir);
	if (g_fail) goto out;
	test_text();
	if (g_fail) goto out;
	{
#ifdef _WIN32
		const char *t0 = getenv("TEMP");
#else
		const char *t0 = getenv("TMPDIR");
#endif
		char tb[600], *q;

#ifdef _WIN32
		snprintf(tb, sizeof tb, "%s", t0 && *t0 ? t0 : ".");
#else
		snprintf(tb, sizeof tb, "%s", t0 && *t0 ? t0 : "/tmp");
#endif
		for (q = tb; *q; q++)
			if (*q == '\\') *q = '/'; /* 自测里路径要塞进 JSON 字符串，反斜杠得换成正斜杠 */
		test_sess(tb);
		if (!g_fail) test_tools(tb);
		if (!g_fail) test_sec(tb);
	}
	if (g_fail) goto out;
	test_fixtures();
	if (g_fail) goto out;
	test_parse_multi();
	if (g_fail) goto out;
	test_multi();
out:
	free(bindir);
	printf("\n%s（%d 项失败）\n", g_fail ? "失败" : "全部通过", g_fail);
	return g_fail ? 1 : 0;
}

/* ---------- 工具命令 ---------- */

static int cmd_hash(const char *path)
{
	uint8_t h[32];
	char hex[65];
	size_t n = 0;
	int r = hash_file(path, h, &n);

	if (r == -2) {
		fprintf(stderr, "chtui: %s 超过 512MiB（digest.h 的长度位上限），不算\n", path);
		return 1;
	}
	if (r) {
		fprintf(stderr, "chtui: 读不了 %s\n", path);
		return 1;
	}
	hash_tohex(h, 32, hex);
	printf("%s %zu\n", hex, n);
	return 0;
}

static char *read_whole_file(const char *path)
{
	FILE *f = fopen(path, "rb");
	bstr b;
	char buf[8192];
	size_t n;

	if (!f) return NULL;
	bstr_init(&b);
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) bstr_addn(&b, buf, n);
	fclose(f);
	if (!b.s) {
		bstr_free(&b);
		return xstrdup("");
	}
	return bstr_steal(&b);
}

/* 相对路径按 bin 目录算 */
static char *cfg_path(const cfg *cf, const char *p)
{
	if (!p || !*p) return NULL;
	if (chtui_path_abs(p)) return xstrdup(p);
	return xasprintf("%s/%s", cf->bindir ? cf->bindir : ".", p);
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

/* 把一个目录下所有 *.md 按文件名顺序拼进 b */
static void append_md_dir(bstr *b, const char *dir, size_t *budget)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	char *names[256];
	int n = 0, i;

	if (!d) return;
	while ((e = readdir(d)) && n < 256) {
		size_t len = strlen(e->d_name);

		if (len < 4 || strcmp(e->d_name + len - 3, ".md")) continue;
		names[n++] = xstrdup(e->d_name);
	}
	closedir(d);
	qsort(names, (size_t)n, sizeof *names, cmp_str);
	for (i = 0; i < n; i++) {
		char *full = xasprintf("%s/%s", dir, names[i]);
		struct stat st;

		if (!stat(full, &st) && S_ISREG(st.st_mode) && (size_t)st.st_size <= *budget) {
			char *body = read_whole_file(full);

			if (body) { /* 去掉尾部空白，免得拼出来一堆空行 */
				size_t bl = strlen(body);

				while (bl > 0 && (body[bl-1] == '\n' || body[bl-1] == ' ' ||
						  body[bl-1] == '\t' || body[bl-1] == '\r'))
					body[--bl] = 0;
			}
			if (body && *body) {
				const char *p2 = body;

				while (*p2 == '\n' || *p2 == ' ' || *p2 == '\r') p2++;
				if (b->len) bstr_adds(b, "\n\n");
				/* 文件自己已经有 # 标题了就别再套一层 ## 文件名 */
				if (*p2 != '#') {
					bstr_adds(b, "## ");
					bstr_adds(b, names[i]);
					bstr_adds(b, "\n\n");
				}
				bstr_adds(b, body);
				*budget -= (size_t)st.st_size;
			}
			free(body);
		}
		free(full);
		free(names[i]);
	}
}

/* 优先级：override_file > override > (system + system_dir 下的 .md + system_file) */
static char *build_system(const cfg *cf)
{
	char *f = NULL, *path;
	bstr b;

	if (cf->sys_override_file && *cf->sys_override_file) {
		path = cfg_path(cf, cf->sys_override_file);
		f = read_whole_file(path);
		free(path);
		if (f && *f) return f;
		free(f);
		f = NULL;
	}
	if (cf->sys_override && *cf->sys_override) return xstrdup(cf->sys_override);

	bstr_init(&b);
	if (cf->system && *cf->system) bstr_adds(&b, cf->system);
	if (cf->system_dir && *cf->system_dir) {
		size_t budget = 2 * 1024 * 1024; /* 2MB 封顶，别把自己撑爆 */

		path = cfg_path(cf, cf->system_dir);
		append_md_dir(&b, path, &budget);
		free(path);
	}
	if (cf->system_file && *cf->system_file) {
		path = cfg_path(cf, cf->system_file);
		f = read_whole_file(path);
		free(path);
		if (!f) die("system_file 读不了：%s", cf->system_file);
		if (f && *f) {
			if (b.len) bstr_adds(&b, "\n\n");
			bstr_adds(&b, f);
		}
		free(f);
	}
	if (!b.len) {
		bstr_free(&b);
		return NULL;
	}
	return bstr_steal(&b);
}

/* ---------- 一次请求 ---------- */

typedef struct {
	stream_acc *acc;
	ui *u;
	char err[512];
	int bad;
} stream_ctx;

static void cb_content(void *ud, const char *s, size_t n)
{
	ui_content(((stream_ctx *)ud)->u, s, n);
}

static void cb_reasoning(void *ud, const char *s, size_t n)
{
	ui_reasoning(((stream_ctx *)ud)->u, s, n);
}

static int sse_on_event(void *ud, const sse_ev *ev)
{
	stream_ctx *c = ud;

	if (!ev->datalen) return 0;
	if (ev->datalen == 6 && !memcmp(ev->data, "[DONE]", 6)) return 1;
	if (sacc_feed(c->acc, ev->data, ev->datalen, c->err, sizeof c->err)) {
		c->bad = 1;
		return 1;
	}
	return 0;
}

/* 字节来源：文件回放 或 网络流 */
typedef struct {
	FILE *f;
	http_conn *hc;
} byte_src;

static long src_read(byte_src *s, void *buf, size_t n)
{
	return s->f ? (long)fread(buf, 1, n, s->f) : http_read(s->hc, buf, n);
}

/* 把 SSE 流吃干净。返回 0 正常，-1 出错（err 有话说） */
static int run_sse(ui *u, byte_src *src, const char *first, size_t fn, stream_acc *acc,
		   char *err, size_t errsz)
{
	sse_parser sp;
	stream_ctx ctx;
	char buf[8192];
	long r;

	acc->on_content = cb_content;
	acc->on_reasoning = cb_reasoning;
	acc->ud = &ctx;
	ctx.acc = acc;
	ctx.u = u;
	ctx.bad = 0;
	ctx.err[0] = 0;
	sse_parser_init(&sp);
	if (fn) sse_parser_feed(&sp, first, fn, sse_on_event, &ctx);
	while (!ctx.bad && (r = src_read(src, buf, sizeof buf)) > 0)
		if (sse_parser_feed(&sp, buf, (size_t)r, sse_on_event, &ctx)) break;
	if (!ctx.bad) sse_parser_finish(&sp, sse_on_event, &ctx);
	sse_parser_free(&sp);
	if (ctx.bad) {
		snprintf(err, errsz, "%s", ctx.err);
		return -1;
	}
	return 0;
}

/* 工具调用在收尾后才拿得到完整 arguments，所以统一在这里显示 */
static void show_tools(ui *u, stream_acc *acc)
{
	int i;

	for (i = 0; i < acc->ntc; i++)
		ui_tool(u, acc->tc[i].name ? acc->tc[i].name : "(未命名)",
			acc->tc[i].args ? acc->tc[i].args : "");
}

/* 一次线上往返：拼 body → 请求 → 显示 → 填 rep。0 成功，-1 失败，-2 被打断 */
static int do_request(cfg *cf, msg *msgs, int n, ui *u, api_reply *rep, char *err, size_t errsz)
{
	int cstat, is_sse;
	http_conn hc;
	bstr body, raw;
	long t0;
	long r;
	char buf[8192];
	stream_acc acc;
	stream_ctx ctx;

	memset(rep, 0, sizeof *rep);
	rep->prov = api_provider(cf);
	bstr_init(&body);
	api_build_request(&body, cf, msgs, n, cf->stream);
	if (getenv("CHTUI_DUMP"))
		fprintf(stderr, "--- 请求体 (%d 条消息) ---\n%s\n---\n", n, body.s);

	t0 = chtui_now_ms();
	if (http_open(&hc, cf, body.s, body.len, err, errsz)) {
		bstr_free(&body);
		return -1;
	}
	r = http_read(&hc, buf, sizeof buf);
	if (r <= 0) {
		http_close(&hc, err, errsz);
		bstr_free(&body);
		if (sig_hit()) {
			snprintf(err, errsz, "已中断");
			return -2;
		}
		snprintf(err, errsz, "服务端没返回内容");
		return -1;
	}
	{
		long k = 0;

		while (k < r && buf[k] && strchr(" \t\r\n", buf[k])) k++;
		is_sse = !(k < r && buf[k] == '{');
	}

	if (is_sse) {
		sacc_init(&acc);
		acc.prov = rep->prov;
		ctx.u = u;
		ctx.bad = 0;
		ctx.err[0] = 0;
		{
			byte_src src = {.f = NULL, .hc = &hc};
			int sr = run_sse(u, &src, buf, (size_t)r, &acc, ctx.err, sizeof ctx.err);

			if (sr) ctx.bad = 1;
		}
		rep->ms = chtui_now_ms() - t0;
		cstat = http_close(&hc, err, errsz);
		sacc_finish(&acc);
		if (sig_hit()) {
			sacc_free(&acc);
			bstr_free(&body);
			snprintf(err, errsz, "已中断");
			return -2;
		}
		if (ctx.bad) {
			snprintf(err, errsz, "%s", ctx.err);
			sacc_free(&acc);
			bstr_free(&body);
			return -1;
		}
		if (cstat) {
			snprintf(err, errsz, "curl 退出 %d %s", cstat, err);
			sacc_free(&acc);
			bstr_free(&body);
			return -1;
		}
		if (!acc.has_content && acc.ntc == 0) {
			snprintf(err, errsz, "%s", !strcmp(acc.finish, "length") ||
					 !strcmp(acc.finish, "max_tokens") ||
					 !strcmp(acc.finish, "MAX_TOKENS")
						 ? "推理把 max_tokens 吃光了，正文为空"
						 : "没收到任何正文");
			sacc_free(&acc);
			bstr_free(&body);
			return -1;
		}
		rep->content = acc.has_content && acc.content.len ? bstr_steal(&acc.content) : NULL;
		rep->reasoning = acc.has_reasoning && acc.reasoning.len ? bstr_steal(&acc.reasoning) : NULL;
		rep->model = acc.model ? xstrdup(acc.model) : NULL;
		rep->ptok = acc.ptok;
		rep->ctok = acc.ctok;
		rep->ttok = acc.ttok ? acc.ttok : acc.ptok + acc.ctok;
		rep->tool_calls = seq_tool_calls(&acc);
		{
			char *m = xasprintf("[%s · 输入 %ld · 输出 %ld · 共 %ld · %ldms%s]",
					    acc.model ? acc.model : cf->model, acc.ptok, acc.ctok,
					    rep->ttok, rep->ms, acc.ntc ? " · 有工具调用" : "");

			ui_status(u, m);
			free(m);
		}
		sacc_free(&acc);
	} else {
		bstr_init(&raw);
		bstr_addn(&raw, buf, (size_t)r);
		while ((r = http_read(&hc, buf, sizeof buf)) > 0) bstr_addn(&raw, buf, (size_t)r);
		rep->ms = chtui_now_ms() - t0;
		cstat = http_close(&hc, err, errsz);
		if (sig_hit()) {
			bstr_free(&raw);
			bstr_free(&body);
			snprintf(err, errsz, "已中断");
			return -2;
		}
		if (cstat) {
			snprintf(err, errsz, "curl 退出 %d %s %s", cstat, err, raw.s ? raw.s : "");
			bstr_free(&raw);
			bstr_free(&body);
			return -1;
		}
		if (api_parse_completion(raw.s ? raw.s : "", raw.len, rep, err, errsz)) {
			bstr_free(&raw);
			bstr_free(&body);
			return -1;
		}
		if (rep->reasoning) ui_reasoning(u, rep->reasoning, strlen(rep->reasoning));
		ui_content(u, rep->content ? rep->content : "", rep->content ? strlen(rep->content) : 0);
		{
			char *m = xasprintf("[%s · 输入 %ld · 输出 %ld · 共 %ld · %ldms]",
					    rep->model ? rep->model : cf->model, rep->ptok, rep->ctok,
					    rep->ttok, rep->ms);

			ui_status(u, m);
			free(m);
		}
		bstr_free(&raw);
	}
	bstr_free(&body);
	return 0;
}

/* 把模型要的工具都跑一遍，结果作为 role=tool 的消息入档。返回 1 = 被打断 */
static int exec_tools(cfg *cf, sess *ss, ui *u, const char *tool_calls)
{
	jdoc d;
	int i, n;

	if (jdoc_parse(&d, tool_calls, strlen(tool_calls))) {
		ui_notice(u, "工具调用数组解析不了，跳过");
		return 0;
	}
	n = ja_len(d.t);
	for (i = 0; i < n; i++) {
		const jsmntok_t *call = ja_get(d.t, i), *fn, *v;
		char *id = jt_dup(d.js, jo_get(d.js, call, "id"));
		char *name, *args;
		tool_res tr;
		smsg tm;

		fn = jo_get(d.js, call, "function");
		name = fn ? jt_dup(d.js, jo_get(d.js, fn, "name")) : NULL;
		v = fn ? jo_get(d.js, fn, "arguments") : NULL;
		args = v && v->type == JSMN_STRING ? jt_dup(d.js, v) : xstrdup("{}");
		if (!name) name = xstrdup("?");

		tool_run(cf, name, args, &tr);
		ui_result(u, name, args, tr.ok, tr.note, tr.out);

		memset(&tm, 0, sizeof tm);
		tm.role = "tool";
		tm.content = tr.out ? tr.out : "";
		tm.tool_call_id = id;
		tm.name = name;
		tm.images = tr.images;
		if (ss) sess_add(ss, &tm);

		tool_res_free(&tr);
		free(id);
		free(name);
		free(args);
		if (sig_hit()) {
			jdoc_free(&d);
			return 1;
		}
	}
	jdoc_free(&d);
	return 0;
}

/* ---------- 压缩 ---------- */

/* 把 [from,to) 的消息拍成一段文本（供摘要用） */
static void render_range(const sess *s, int from, int to, bstr *out)
{
	int i;

	for (i = from; i < to && i < s->n; i++) {
		const smsg *m = &s->m[i];

		if (!strcmp(m->role, "tool")) {
			bstr_addf(out, "【工具结果】%.200s\n\n", m->content ? m->content : "");
			continue;
		}
		bstr_addf(out, "【%s】%s\n\n", m->role,
			  m->content ? m->content : (m->tool_calls ? "(调用了工具)" : ""));
	}
}

/* 静默调一次模型做摘要（不往界面上喷） */
static char *make_summary(cfg *cf, const char *sys, const char *text, long keep, char *err,
			  size_t errsz)
{
	msg msgs[2];
	api_reply rep;
	ui *u = ui_plain_new(-1, 0);
	char *body, *out = NULL;
	char *old_model = cf->model;

	body = xasprintf("%s\n\n请把下面的对话压缩成要点：保留事实、结论、已做的决定、还没做完的动作、"
			 "用户明确表达的偏好和要求。丢掉寒暄和重复。用中文，不要分段太碎，600 字以内。\n\n%s",
			 keep > 0 ? "后面最近的对话会原样保留，你只需要总结前面这部分。" : "", text);
	msgs[0].role = xstrdup("system");
	msgs[0].content = xstrdup(sys && *sys ? sys : "你是一个精确的对话摘要器。");
	msgs[0].tool_calls = msgs[0].tool_call_id = msgs[0].name = msgs[0].images = NULL;
	msgs[1].role = xstrdup("user");
	msgs[1].content = body;
	msgs[1].tool_calls = msgs[1].tool_call_id = msgs[1].name = msgs[1].images = NULL;

	if (cf->summary_model && *cf->summary_model) cf->model = cf->summary_model;
	if (!do_request(cf, msgs, 2, u, &rep, err, errsz)) {
		out = rep.content ? xstrdup(rep.content) : NULL;
		api_reply_free(&rep);
	}
	cf->model = old_model;
	msg_free(&msgs[0]);
	msg_free(&msgs[1]); /* body 挂在 msgs[1].content 上，别重复 free */
	ui_destroy(u);
	return out;
}

/* 压缩 [from, cut) 这段。返回 0 成功，-1 没做/失败 */
static int do_compact(cfg *cf, sess *ss, ui *u, const char *sys, int quiet)
{
	int from = ss->has_cm ? ss->cm.from : 0;
	int i, cut = ss->n;
	long acc = 0, before = ss->last_prompt;
	bstr text;
	char err[512];
	char *summary;

	/* 从末尾往前数，留住 keep_recent_tokens */
	for (i = ss->n - 1; i >= from; i--) {
		acc += sess_est_tokens(ss, i, i + 1);
		if (acc >= cf->keep_recent_tokens) {
			cut = i;
			break;
		}
	}
	/* 整段都装得下 keep_recent 时，上面会一路退到 from —— 那就至少压掉最早的一条，
	 * 否则「上下文超了」这个条件永远不会触发压缩 */
	if (cut <= from) cut = from + 1;
	if (cut >= ss->n) {
		if (!quiet) ui_notice(u, "没有可压缩的部分（要么太短，要么已经压过了）");
		return -1;
	}

	bstr_init(&text);
	if (ss->has_cm && ss->cm.summary) {
		bstr_adds(&text, "【之前的摘要】\n");
		bstr_adds(&text, ss->cm.summary);
		bstr_adds(&text, "\n\n");
	}
	render_range(ss, ss->has_cm ? ss->cm.to : from, cut, &text);

	if (!quiet) {
		char *m = xasprintf("正在压缩第 %d-%d 条消息（约 %ld token）…", from + 1, cut,
				    sess_est_tokens(ss, from, cut));

		ui_notice(u, m);
		free(m);
	}
	summary = make_summary(cf, sys, text.s ? text.s : "", cf->keep_recent_tokens, err,
			       sizeof err);
	bstr_free(&text);
	if (!summary) {
		char *m = xasprintf("压缩失败：%s", err);

		ui_notice(u, m);
		free(m);
		return -1;
	}
	sess_compact_add(ss, from, cut, summary, before);
	if (!quiet) {
		char *m = xasprintf("压缩好了：第 %d-%d 条 → %zu 字的摘要，后面 %d 条原样保留", from + 1,
				    cut, strlen(summary), ss->n - cut);

		ui_notice(u, m);
		free(m);
	}
	free(summary);
	return 0;
}

/* 自动压缩：上一轮实测输入 token 过了阈值就压 */
static void auto_compact(cfg *cf, sess *ss, ui *u, const char *sys)
{
	long limit;

	if (cf->compact_at <= 0 || cf->ctx_limit <= 0) return;
	limit = (long)(cf->compact_at * cf->ctx_limit);
	if (ss->last_prompt <= limit) return;
	if (ss->n < 4) return; /* 太短了，压了也是白压 */
	{
		char *m = xasprintf("上下文到 %ld token（阈值 %ld），自动压缩", ss->last_prompt, limit);

		ui_notice(u, m);
		free(m);
	}
	do_compact(cf, ss, u, sys, 1);
}

/* 一次完整往返：user 文本 → 请求 → （工具循环）→ 落存档 */
static int run_turn(cfg *cf, sess *ss, ui *u, const char *sys, const char *text, long *out_ms)
{
	int ret = 0, round = 0;
	long total_ms = 0;

	sig_clear();
	if (ss) auto_compact(cf, ss, u, sys);
	if (ss && text) {
		smsg um;

		memset(&um, 0, sizeof um);
		um.role = "user";
		um.content = (char *)text;
		sess_add_soft(ss, &um); /* 先不落盘：^C 时整轮回滚 */
	}
	for (round = 0; round < cf->max_rounds; round++) {
		msg *hist, *msgs;
		int nhist, n = 0, rc;
		api_reply rep;
		char err[512];

		hist = sess_to_msgs(ss, &nhist);
		msgs = xmalloc((size_t)(nhist + 2) * sizeof *msgs);
		if (sys && *sys) msgs[n++] = msg_make("system", sys);
		for (int i = 0; i < nhist; i++) msgs[n++] = hist[i];
		rc = do_request(cf, msgs, n, u, &rep, err, sizeof err);
		for (int i = 0; i < n; i++) msg_free(&msgs[i]);
		free(msgs);
		free(hist);
		if (rc) {
			if (rc == -2) {
				/* ^C：这一轮什么都没落下，把没写的消息丢掉 */
				sess_drop_pending(ss);
				ui_notice(u, "已中断，这一轮没有存档");
			} else {
				/* 普通失败：用户那句话留着，续聊时能看到自己问过什么 */
				sess_commit(ss);
				ui_notice(u, err);
			}
			api_reply_free(&rep);
			ret = 1;
			goto done;
		}
		total_ms += rep.ms;
		{
			smsg am;

			memset(&am, 0, sizeof am);
			am.role = "assistant";
			am.content = rep.content;
			am.reasoning = rep.reasoning;
			am.tool_calls = rep.tool_calls;
			sess_commit(ss);  /* 先把还没落盘的那句 user 写进去 */
			sess_add(ss, &am); /* 再写 assistant，顺序不能反 */
		}
		sess_meta(ss, rep.ptok, rep.ctok, rep.ttok, rep.ms);
		if (!rep.tool_calls) {
			api_reply_free(&rep);
			break;
		}
		{
			int cut = exec_tools(cf, ss, u, rep.tool_calls);

			api_reply_free(&rep);
			if (cut) {
				ui_notice(u, "已中断");
				ret = 1;
				goto done;
			}
		}
	}
	if (round >= cf->max_rounds) {
		char *m = xasprintf("工具调用超过 %d 轮，停了", cf->max_rounds);

		ui_notice(u, m);
		free(m);
		ret = 1;
	}
done:
	if (out_ms) *out_ms = total_ms;
	return ret;
}

static int cmd_ask(const char *prompt)
{
	char *bindir = cfg_bindir();
	cfg cf;
	char *sys;
	sess *ss;
	ui *u;
	int ret;

	if (cfg_load(&cf, bindir)) {
		free(bindir);
		return 1;
	}
	if (!cfg_apikey(&cf))
		fprintf(stderr,
			"chtui: 提示：供应商 %s 没有配 key（config.json 的 key 或环境变量 %s）；本地无鉴权服务可忽略\n",
			cf.cur_pi >= 0 ? cf.provs[cf.cur_pi].name : "?", cf.key_env);
	sys = build_system(&cf);
	ss = sess_create(NULL, NULL, &cf, sys); /* 内存会话：不落盘，但工具循环照走 */
	u = ui_plain_new(STDOUT_FILENO, isatty(STDOUT_FILENO));
	ret = run_turn(&cf, ss, u, sys, prompt, NULL);
	ui_destroy(u);
	sess_free(ss);
	free(sys);
	cfg_free(&cf);
	free(bindir);
	return ret;
}

/* ---------- 交互会话 ---------- */

static ui *g_ask_ui;

static int ask_confirm(const char *msg)
{
	return ui_confirm(g_ask_ui, msg);
}

/* 一句话截到 n 字节，收在字符边界上 */
static char *preview(const char *s, size_t n)
{
	size_t len, cut;
	char *t;

	if (!s) return xstrdup("");
	len = strlen(s);
	cut = len > n ? n : len;
	while (cut > 0 && ((unsigned char)s[cut] & 0xC0) == 0x80) cut--;
	t = xstrndup(s, cut);
	{
		char *o = xasprintf("%s%s", t, len > n ? "…" : "");

		free(t);
		return o;
	}
}

/* 从会话清单里挑一个；返回 malloc 的路径，NULL = 取消/选不了 */
static char *pick_session(ui *u, sess *cur, const char *dir, const char *title)
{
	sess_info *v;
	int n, i, sel;
	const char **items;
	char **buf = NULL;
	char *ret = NULL;

	v = sess_scan(dir, &n);
	if (!n) {
		ui_notice(u, "还没有别的会话");
		free(v);
		return NULL;
	}
	items = xmalloc((size_t)n * sizeof *items);
	buf = xmalloc((size_t)n * sizeof *buf);
	for (i = 0; i < n; i++) {
		buf[i] = xasprintf("%s  %s%s", v[i].id ? v[i].id : "?",
				   v[i].title ? v[i].title : "(空会话)",
				   (cur->path && v[i].path && !strcmp(v[i].path, cur->path)) ? "   ← 当前"
										    : "");
		items[i] = buf[i];
	}
	sel = ui_pick(u, title, items, n);
	if (sel >= 0 && sel < n) ret = xstrdup(v[sel].path);
	else if (sel < 0)
		ui_notice(u, "没选。也可以直接 /resume <id 或前缀>");
	for (i = 0; i < n; i++) free(buf[i]);
	free(buf);
	free(items);
	sess_scan_free(v, n);
	return ret;
}

/* 挑「分叉到哪一条为止」；返回保留条数，-1 = 取消 */
static int pick_fork_point(ui *u, sess *ss)
{
	int i, sel;
	const char **items;
	char **buf;

	if (ss->n <= 0) {
		ui_notice(u, "这个会话还没消息");
		return -1;
	}
	items = xmalloc((size_t)ss->n * sizeof *items);
	buf = xmalloc((size_t)ss->n * sizeof *buf);
	for (i = 0; i < ss->n; i++) {
		char *p = preview(ss->m[i].content, 40);

		buf[i] = xasprintf("%3d  %-9s %s", i + 1, ss->m[i].role ? ss->m[i].role : "?", p);
		items[i] = buf[i];
		free(p);
	}
	sel = ui_pick(u, "分叉到第几条为止？  (从这条之后砍掉)", items, ss->n);
	for (i = 0; i < ss->n; i++) free(buf[i]);
	free(buf);
	free(items);
	if (sel < 0) {
		ui_notice(u, "没选。也可以直接 /fork <条数>");
		return -1;
	}
	return sel + 1;
}

/* 挑「重发第几个提问」；返回 0 起的序号，-1 = 取消 */
static int pick_regen(ui *u, sess *ss)
{
	int i, k = 0, sel;
	const char **items;
	char **buf;

	for (i = 0; i < ss->n; i++)
		if (!strcmp(ss->m[i].role, "user")) k++;
	if (!k) {
		ui_notice(u, "这个会话里还没有你的提问");
		return -1;
	}
	items = xmalloc((size_t)k * sizeof *items);
	buf = xmalloc((size_t)k * sizeof *buf);
	k = 0;
	for (i = 0; i < ss->n; i++) {
		if (strcmp(ss->m[i].role, "user")) continue;
		{
			char *p = preview(ss->m[i].content, 46);

			buf[k] = xasprintf("%2d  %s", k + 1, p);
			items[k] = buf[k];
			free(p);
		}
		k++;
	}
	sel = ui_pick(u, "重发哪一句？  (这之后的内容会被砍掉)", items, k);
	for (i = 0; i < k; i++) free(buf[i]);
	free(buf);
	free(items);
	if (sel < 0) {
		ui_notice(u, "没选。也可以直接 /regen N");
		return -1;
	}
	return sel;
}

/* ---------- 多供应商 / 模型 / 思考强度 ---------- */

static const char *k_think_vals[] = {"auto", "off", "low", "medium", "high"};
static const char *k_think_help[] = {
	"不指定，各家默认",
	"关（OpenAI 发 none / Gemini 发 0 / Anthropic 不发）",
	"低：Anthropic 1024 / Gemini 1024",
	"中：Anthropic 4096 / Gemini 8192",
	"高：Anthropic 16384 / Gemini 24576",
};

static void show_thinking(cfg *cf, ui *u)
{
	char *m = xasprintf("思考强度：%s（auto / off / low / medium / high，只改本次运行）", cf->thinking);

	ui_notice(u, m);
	free(m);
}

static int set_thinking(cfg *cf, ui *u, const char *v)
{
	char *m;

	if (!cfg_thinking_ok(v)) {
		ui_notice(u, "只能是 auto / off / low / medium / high");
		return -1;
	}
	free(cf->thinking);
	cf->thinking = xstrdup(v);
	m = xasprintf("思考强度换成 %s（下一条请求生效）", v);
	ui_notice(u, m);
	free(m);
	return 0;
}

static void cmd_thinking(cfg *cf, ui *u, const char *arg)
{
	const char *items[5];
	char buf[5][200];
	int i, sel;

	if (arg && *arg) {
		set_thinking(cf, u, arg);
		return;
	}
	if (!isatty(STDIN_FILENO)) {
		show_thinking(cf, u);
		return;
	}
	for (i = 0; i < 5; i++) {
		snprintf(buf[i], sizeof buf[i], "%s  %s%s", k_think_vals[i], k_think_help[i],
			 !strcmp(cf->thinking, k_think_vals[i]) ? "   ← 当前" : "");
		items[i] = buf[i];
	}
	sel = ui_pick(u, "选思考强度？", items, 5);
	if (sel >= 0) set_thinking(cf, u, k_think_vals[sel]);
}

static void apply_model_choice(cfg *cf, ui *u, int pi, int mi)
{
	provider *p = &cf->provs[pi];
	char *m;

	if (cfg_apply_provider(cf, pi, p->nmodels > mi ? p->models[mi] : "")) return;
	m = xasprintf("已切到 %s / %s%s（下一条请求生效）", p->name, cf->model,
		      cfg_apikey(cf) ? "" : "（这家没配 key）");
	ui_notice(u, m);
	free(m);
}

static void cmd_model(cfg *cf, ui *u, const char *arg)
{
	int i, j, n = 0, k;
	int *pis, *mis;
	const char **items;
	char **buf;
	int sel;

	if (arg && *arg) {
		/* 直接点名：provider/model；或者只写模型名（要唯一） */
		const char *slash = strchr(arg, '/');
		int find_i = -1, find_j = -1, hits = 0;

		for (i = 0; i < cf->nprovs; i++)
			for (j = 0; j < cf->provs[i].nmodels; j++) {
				int ok;

				if (slash) {
					size_t pn = (size_t)(slash - arg);

					ok = strlen(cf->provs[i].name) == pn &&
					     !strncmp(cf->provs[i].name, arg, pn) &&
					     !strcmp(cf->provs[i].models[j], slash + 1);
				} else {
					ok = !strcmp(cf->provs[i].models[j], arg);
				}
				if (ok) {
					find_i = i;
					find_j = j;
					hits++;
				}
			}
		if (hits == 1) {
			apply_model_choice(cf, u, find_i, find_j);
		} else {
			char *m = xasprintf("没找到唯一的模型「%s」。直接写 供应商/模型，例如 amd/MiniCPM5-2B", arg);

			ui_notice(u, m);
			free(m);
		}
		return;
	}
	for (i = 0; i < cf->nprovs; i++) n += cf->provs[i].nmodels;
	if (!n) {
		ui_notice(u, "所有供应商的模型清单都是空的。先 /pull 拉一遍，或编辑 config.json 的 providers[].models");
		return;
	}
	pis = xmalloc((size_t)n * sizeof *pis);
	mis = xmalloc((size_t)n * sizeof *mis);
	items = xmalloc((size_t)n * sizeof *items);
	buf = xmalloc((size_t)n * sizeof *buf);
	k = 0;
	for (i = 0; i < cf->nprovs; i++)
		for (j = 0; j < cf->provs[i].nmodels; j++) {
			int cur = (i == cf->cur_pi && !strcmp(cf->provs[i].models[j], cf->model));

			buf[k] = xasprintf("%s / %s%s", cf->provs[i].name, cf->provs[i].models[j],
					   cur ? "   ← 当前" : "");
			items[k] = buf[k];
			pis[k] = i;
			mis[k] = j;
			k++;
		}
	if (!isatty(STDIN_FILENO)) {
		char *m;

		for (k = 0; k < n; k++) ui_notice(u, items[k]);
		m = xasprintf("当前 %s / %s，思考强度 %s。非交互模式请用 /model 供应商/模型 直接切",
			      cf->cur_pi >= 0 ? cf->provs[cf->cur_pi].name : "?", cf->model,
			      cf->thinking);
		ui_notice(u, m);
		free(m);
	} else {
		char *t = xasprintf("选模型（当前 %s / %s）",
				    cf->cur_pi >= 0 ? cf->provs[cf->cur_pi].name : "?", cf->model);

		sel = ui_pick(u, t, items, n);
		free(t);
		if (sel >= 0 && sel < n) apply_model_choice(cf, u, pis[sel], mis[sel]);
	}
	for (k = 0; k < n; k++) free(buf[k]);
	free(buf);
	free(items);
	free(mis);
	free(pis);
}

static void add_model_name(char ***arr, int *n, int *cap, const char *s)
{
	int i;

	if (!s || !*s) return;
	for (i = 0; i < *n; i++)
		if (!strcmp((*arr)[i], s)) return;
	if (*n == *cap) {
		*cap = *cap ? *cap * 2 : 16;
		*arr = xrealloc(*arr, (size_t)*cap * sizeof **arr);
	}
	(*arr)[(*n)++] = xstrdup(s);
}

/* 解析拉模型清单的响应：OpenAI/Anthropic 的 data[].id，Gemini 的 models[].name。
 * 返回模型个数；-1 = 不是预期的 JSON 或没有清单字段 */
static int parse_model_list(const char *js, size_t len, char ***out)
{
	jdoc d;
	const jsmntok_t *a;
	int i, n = 0, cap = 0;
	char **arr = NULL;

	if (!js || !len || jdoc_parse(&d, js, len)) return -1;
	a = jo_get(d.js, d.t, "data");
	if (!a || a->type != JSMN_ARRAY) a = jo_get(d.js, d.t, "models");
	if (!a || a->type != JSMN_ARRAY) {
		jdoc_free(&d);
		return -1;
	}
	for (i = 0; i < ja_len(a); i++) {
		const jsmntok_t *e = ja_get(a, i);
		const jsmntok_t *v = e;
		char *s;

		if (e->type == JSMN_OBJECT) {
			v = jo_get(d.js, e, "id");
			if (!v || v->type != JSMN_STRING) v = jo_get(d.js, e, "name");
		}
		if (!v || v->type != JSMN_STRING) continue;
		s = jt_dup(d.js, v);
		if (!strncmp(s, "models/", 7)) add_model_name(&arr, &n, &cap, s + 7);
		else add_model_name(&arr, &n, &cap, s);
		free(s);
	}
	jdoc_free(&d);
	*out = arr;
	return n;
}

/* /pull：挨个问每家的模型清单；谁成功谁覆盖，失败的原样不动；成功的落到 models.json */
static void cmd_pull(cfg *cf, ui *u)
{
	int i, ok_any = 0, save_pi = cf->cur_pi;
	char *save_model = xstrdup(cf->model ? cf->model : "");
	bstr rep;
	char *msg;

	bstr_init(&rep);
	for (i = 0; i < cf->nprovs; i++) {
		provider *p = &cf->provs[i];
		char *url, errbuf[512];
		bstr body;
		int rc, nmod, j;

		cfg_apply_provider(cf, i, p->nmodels > 0 ? p->models[0] : "");
		url = cfg_models_url(cf);
		errbuf[0] = 0;
		rc = http_get_text(cf, url, &body, errbuf, sizeof errbuf);
		if (rc) {
			char *e = preview(errbuf, 140);

			bstr_addf(&rep, "\n  ✗ %s：%s —— 保留原来 %d 个", p->name, e, p->nmodels);
			free(e);
		} else {
			char **nv = NULL;

			nmod = parse_model_list(body.s ? body.s : "", body.len, &nv);
			if (nmod <= 0) {
				bstr_addf(&rep, "\n  ✗ %s：响应里没有模型清单 —— 保留原来 %d 个",
					  p->name, p->nmodels);
			} else {
				for (j = 0; j < p->nmodels; j++) free(p->models[j]);
				free(p->models);
				p->models = nv;
				p->nmodels = nmod;
				ok_any = 1;
				bstr_addf(&rep, "\n  ✓ %s：%d 个模型（已覆盖）", p->name, nmod);
			}
			bstr_free(&body);
		}
		free(url);
	}
	if (save_pi >= 0 && save_pi < cf->nprovs) cfg_apply_provider(cf, save_pi, save_model);
	free(save_model);
	if (ok_any) {
		if (cfg_save_models(cf) == 0)
			bstr_adds(&rep, "\n  已写入 models.json（下次启动直接生效）");
		else
			bstr_adds(&rep, "\n  警告：模型清单已更新，但写 models.json 失败");
	} else {
		bstr_adds(&rep, "\n  全部失败，模型清单没有任何改动");
	}
	msg = xasprintf("拉取模型清单：%s", rep.s ? rep.s : "");
	ui_notice(u, msg);
	free(msg);
	bstr_free(&rep);
}

static void print_help(ui *u)
{
	ui_notice(u,
		  "/id · /usage · /sessions 列会话 · /resume [id] 切会话 · /new 新会话\n"
		  "/compact 压缩 · /fork [N] 分叉 · /regen [N] 重发 · /del 删会话\n"
		  "/policy allow|ask|deny 换审批强度 · /exit 退出\n"
		  "/model [供应商/模型] 选模型 · /thinking [auto|off|low|medium|high] 思考强度\n"
		  "/pull 向所有供应商拉模型清单，成功的覆盖（写 models.json），失败的不动\n"
		  "   /resume /fork /regen /del /model /thinking 不带参数就弹列表让你选");
}

/* 返回 1 表示该退出了 */
static int slash_cmd(const char *cmd, cfg *cf, sess **pss, ui *u, const char *sys)
{
	sess *ss = *pss;
	char *m;

	if (!strcmp(cmd, "/exit") || !strcmp(cmd, "/quit") || !strcmp(cmd, "/q")) return 1;
	if (!strcmp(cmd, "/id")) {
		m = xasprintf("%s\n  父会话 %s\n  文件 %s%s", ss->id,
			      ss->parent ? ss->parent : "无", ss->path ? ss->path : "(内存)",
			      ss->has_cm ? "\n  已压缩过一段" : "");
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strcmp(cmd, "/usage")) {
		m = xasprintf("累计 输入 %ld · 输出 %ld · 共 %ld · %ldms · %d 条消息 · 上轮输入 %ld",
			      ss->ptok, ss->ctok, ss->ttok, ss->ms_total, ss->n, ss->last_prompt);
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strcmp(cmd, "/sessions")) {
		char *t = sess_list_text(ss->dir ? ss->dir : ".");

		ui_notice(u, t);
		free(t);
		return 0;
	}
	if (!strcmp(cmd, "/new")) {
		sess *n = sess_create(ss->dir, NULL, cf, sys);

		sess_free(ss);
		*pss = n;
		ui_curses_reset(u);
		m = xasprintf("新会话 %s", n->id);
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strncmp(cmd, "/resume", 7)) {
		const char *key = cmd[7] == ' ' ? cmd + 8 : "last";
		char *p;

		if (cmd[7] != ' ')
			p = pick_session(u, ss, ss->dir ? ss->dir : ".", "切到哪个会话？");
		else
			p = sess_find(ss->dir ? ss->dir : ".", key);
		sess *n;
		char err2[512];

		if (!p) {
			m = xasprintf("找不到会话 %s（/sessions 看看有哪些）", key);
			ui_notice(u, m);
			free(m);
			return 0;
		}
		n = sess_load(p, err2, sizeof err2);
		free(p);
		if (!n) {
			ui_notice(u, err2);
			return 0;
		}
		sess_free(ss);
		*pss = n;
		ui_curses_reset(u);
		ui_curses_show_sess(u, n);
		m = xasprintf("切到 %s（%d 条消息，累计 %ld token）", n->id, n->n, n->ttok);
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strncmp(cmd, "/policy", 7)) {
		const char *v = cmd[7] == ' ' ? cmd + 8 : NULL;

		if (!v) {
			m = xasprintf("当前审批强度：%s（allow / ask / deny）", cf->outside_policy);
			ui_notice(u, m);
			free(m);
			return 0;
		}
		if (strcmp(v, "allow") && strcmp(v, "ask") && strcmp(v, "deny")) {
			ui_notice(u, "只能是 allow、ask 或 deny");
			return 0;
		}
		free(cf->outside_policy);
		cf->outside_policy = xstrdup(v);
		m = xasprintf("沙箱外操作现在：%s%s", v,
			      !strcmp(v, "allow") ? "（不再问你，注意）" : "");
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strncmp(cmd, "/del", 4)) {
		char *p;
		char *disp;
		int is_cur;

		if (cmd[4] == ' ')
			p = sess_find(ss->dir ? ss->dir : ".", cmd + 5);
		else
			p = pick_session(u, ss, ss->dir ? ss->dir : ".", "删哪个会话？");
		if (!p) {
			ui_notice(u, "没选到会话");
			return 0;
		}
		is_cur = ss->path && !strcmp(ss->path, p);
		disp = xasprintf("真的要删掉这个会话吗？%s\n  %s\n\n删了就找不回来（.bak-* 备份不动）",
				 is_cur ? "（就是当前这个，删完会开一个新的）" : "", p);
		if (!ui_confirm(u, disp)) {
			ui_notice(u, "已取消");
			free(disp);
			free(p);
			return 0;
		}
		free(disp);
		{
			char *newid = NULL;

			if (is_cur) {
				sess *n = sess_create(ss->dir, NULL, cf, sys);

				sess_free(ss); /* 先把 fd 关掉 */
				*pss = n;
				newid = xstrdup(n->id);
				ui_curses_reset(u);
			}
			if (unlink(p)) {
				m = xasprintf("删不掉：%s", strerror(errno));
			} else if (newid) {
				m = xasprintf("删了 %s\n当前已换成新会话 %s", p, newid);
			} else {
				m = xasprintf("删了 %s", p);
			}
			ui_notice(u, m);
			free(m);
			free(newid);
		}
		free(p);
		return 0;
	}
	if (!strcmp(cmd, "/compact")) {
		do_compact(cf, ss, u, sys, 0);
		return 0;
	}
	if (!strncmp(cmd, "/fork", 5)) {
		int upto = -1;
		sess *n;

		if (cmd[5] == ' ') upto = atoi(cmd + 6);
		else upto = pick_fork_point(u, ss);
		if (upto < 0) return 0; /* 取消了 */
		{
			char err2[512];

			n = sess_fork(ss, upto, cf, err2, sizeof err2);
			if (!n) {
				ui_notice(u, err2);
				return 0;
			}
		}
		m = xasprintf("分叉出 %s（父 %s，%d 条消息）", n->id, ss->id, n->n);
		sess_free(ss);
		*pss = n;
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strncmp(cmd, "/regen", 6)) {
		int nth = cmd[6] == ' ' ? atoi(cmd + 7) : 0;
		char err[512];
		char *text;
		int pick;

		if (nth < 1) {
			pick = pick_regen(u, ss);
			if (pick < 0) return 0;
			nth = pick + 1;
		}
		text = sess_regen(ss, nth - 1, err, sizeof err);
		if (!text) {
			ui_notice(u, err);
			return 0;
		}
		m = xasprintf("回到第 %d 个提问之前重发（原文件已备份成 .bak-*）", nth);
		ui_notice(u, m);
		free(m);
		run_turn(cf, ss, u, sys, text, NULL);
		free(text);
		return 0;
	}
	if (!strcmp(cmd, "/model") || !strncmp(cmd, "/model ", 7)) {
		cmd_model(cf, u, cmd[6] == ' ' ? cmd + 7 : NULL);
		return 0;
	}
	if (!strcmp(cmd, "/thinking") || !strncmp(cmd, "/thinking ", 10)) {
		const char *a = cmd[9] == ' ' ? cmd + 10 : NULL;

		while (a && *a == ' ') a++;
		cmd_thinking(cf, u, a);
		return 0;
	}
	if (!strcmp(cmd, "/pull")) {
		cmd_pull(cf, u);
		return 0;
	}
	print_help(u);
	return 0;
}

/* ---------- TUI 多对话：每个对话一个后台线程，主线程负责输入和画当前对话 ---------- */

#define CONV_MAX 12

typedef struct {
	sess *ss;
	ui_stream *st;
	volatile int running, cancel, finished;
	volatile int done_seq;
	volatile uintptr_t child;
	int id;
	int notified_seq;
	unsigned notified_rev;
#ifdef _WIN32
	uintptr_t th;
#else
	pthread_t th;
#endif
	int thread_ok;
} conv;

static conv *g_list[CONV_MAX];
static int g_nconv, g_curconv, g_next_conv_id;
static cfg *g_mcfg;
static const char *g_msys;
static const char *g_mdir;
static ui *g_mui;
static volatile int g_exit_armed;

typedef struct {
	conv *cv;
	char *text;
} conv_job;

static void mconv_join(conv *cv)
{
	if (!cv || !cv->thread_ok) return;
#ifdef _WIN32
	WaitForSingleObject((HANDLE)cv->th, INFINITE);
	CloseHandle((HANDLE)cv->th);
#else
	pthread_join(cv->th, NULL);
#endif
	cv->thread_ok = 0;
}

static void mconv_cancel(conv *cv)
{
	uintptr_t ch;

	chtui_lock();
	if (!cv->running) {
		chtui_unlock();
		return;
	}
	cv->cancel = 1;
	ch = cv->child;
	chtui_unlock();
	if (ch) {
#ifdef _WIN32
		TerminateProcess((HANDLE)ch, 1);
#else
		kill((pid_t)ch, SIGTERM);
#endif
	}
}

#ifdef _WIN32
static unsigned __stdcall mconv_worker(void *arg)
#else
static void *mconv_worker(void *arg)
#endif
{
	conv_job *j = arg;
	conv *cv = j->cv;

	/* 这个线程的“中断标记/当前子进程”绑到对话自己的字段；
	 * 需要确认的沙箱外操作在后台一律拒绝；工具守卫表也是线程各自的 */
	sig_thread_bind(&cv->cancel, &cv->child);
	sec_thread_quiet(1);
	tool_init();
	run_turn(g_mcfg, cv->ss, (ui *)cv->st, g_msys, j->text, NULL);
	tool_init();
	chtui_lock();
	cv->running = 0;
	cv->finished = 1;
	cv->done_seq++;
	cv->child = 0;
	chtui_unlock();
	sig_thread_bind(NULL, NULL);
	sec_thread_quiet(0);
	free(j->text);
	free(j);
#ifdef _WIN32
	return 0;
#else
	return NULL;
#endif
}

static int mconv_start(conv *cv, const char *text)
{
	conv_job *j = xmalloc(sizeof *j);

	j->cv = cv;
	j->text = xstrdup(text);
	chtui_lock();
	cv->running = 1;
	cv->cancel = 0;
	cv->finished = 0;
	cv->child = 0;
	chtui_unlock();
#ifdef _WIN32
	cv->th = _beginthreadex(NULL, 0, mconv_worker, j, 0, NULL);
	if (!cv->th) {
#else
	if (pthread_create(&cv->th, NULL, mconv_worker, j)) {
#endif
		chtui_lock();
		cv->running = 0;
		chtui_unlock();
		free(j->text);
		free(j);
		return -1;
	}
	cv->thread_ok = 1;
	return 0;
}

static conv *mconv_new(sess *ss)
{
	conv *cv;

	if (g_nconv >= CONV_MAX) return NULL;
	cv = xmalloc(sizeof *cv);
	memset(cv, 0, sizeof *cv);
	cv->ss = ss;
	cv->st = ui_stream_new();
	cv->id = ++g_next_conv_id;
	cv->notified_rev = 0;
	if (ss && ss->n > 0) ui_stream_show_sess(cv->st, ss);
	g_list[g_nconv++] = cv;
	return cv;
}

static void mconv_view(int idx)
{
	conv *cv;

	if (g_nconv <= 0) return;
	if (idx < 0) idx = 0;
	if (idx >= g_nconv) idx = g_nconv - 1;
	g_curconv = idx;
	cv = g_list[idx];
	cv->notified_seq = cv->done_seq;
	ui_curses_set_view(g_mui, cv->st);
}

static void mconv_key_switch(ui *u, int dir)
{
	(void)u;
	if (g_nconv <= 1) return;
	mconv_view((g_curconv + dir + g_nconv) % g_nconv);
}

/* 去掉第 idx 个对话（它必须已经停下并 join 过） */
static void mconv_drop(int idx)
{
	conv *cv = g_list[idx];
	int i;

	if (cv->thread_ok) {
		if (cv->running) return;
		mconv_join(cv);
	}
	ui_curses_set_view(g_mui, NULL); /* 先把屏幕从它的缓冲上摘下来 */
	chtui_lock();
	for (i = idx; i < g_nconv - 1; i++) g_list[i] = g_list[i + 1];
	g_list[g_nconv - 1] = NULL;
	g_nconv--;
	if (g_curconv >= g_nconv) g_curconv = g_nconv - 1;
	chtui_unlock();
	sess_free(cv->ss);
	ui_stream_free(cv->st);
	free(cv);
}

/* 每 100ms：看看后台对话有没有新内容/完成，更新横幅与通知，必要时重画 */
static void mconv_tick(ui *u)
{
	char banner[512];
	int need = 0, i;
	conv *cur;

	chtui_lock();
	if (g_nconv <= 0) {
		chtui_unlock();
		return;
	}
	cur = g_list[g_curconv];
	for (i = 0; i < g_nconv; i++) {
		conv *cv = g_list[i];

		if (cv == cur) {
			cv->notified_seq = cv->done_seq;
			continue;
		}
		if (cv->done_seq != cv->notified_seq && !cv->running) {
			char *m;

			cv->notified_seq = cv->done_seq;
			m = xasprintf("对话 %d 的回复好了（^T 或 F2 切过去看）", cv->id);
			ui_stream_notice(cur->st, m);
			free(m);
			need = 1;
		}
	}
	if (cur->st->rev != cur->notified_rev) {
		cur->notified_rev = cur->st->rev;
		need = 1;
	}
	snprintf(banner, sizeof banner, "[%s] 对话 %d/%d · %s · 思考 %s · ^T/F2 切下一个 · F3 上一个",
		 cur->running ? "运行中" : "空闲", g_curconv + 1, g_nconv,
		 g_mcfg->model && *g_mcfg->model ? g_mcfg->model : "(无模型)",
		 g_mcfg->thinking ? g_mcfg->thinking : "auto");
	chtui_unlock();
	if (ui_curses_set_banner(u, banner)) need = 1;
	if (need) ui_curses_redraw(u);
}

static void print_tui_help(ui *u)
{
	ui_notice(u,
		  "多对话：输入一句就直接发出去，回复在后台跑；这期间可以 /new 开别的对话，^T/F2 切下一个，F3 切上一个\n"
		  "/switch [序号|会话id片段] 弹列表/直接切 · /close 关当前对话（要没在跑）\n"
		  "/cancel 取消当前对话正在跑的请求（^C 只是清空输入）\n"
		  "/id · /usage · /sessions 列存档 · /resume [id] 把存档作为对话打开 · /new 新对话\n"
		  "/compact 压缩 · /fork [N] 分叉成新对话 · /regen [N] 重回某次提问（存后台跑） · /del 删存档\n"
		  "/policy allow|ask|deny · /model · /thinking · /pull\n"
		  "/exit：有对话在跑时要再输一次才全停并退出\n"
		  "后台对话里遇到需要确认的沙箱外操作一律拒绝（没人看着）；工具守卫表每个对话各自独立");
}

/* 处理 TUI 里的 / 命令。返回 1 = 退出 */
static int mconv_slash(const char *cmd, ui *u)
{
	cfg *cf = g_mcfg;
	conv *cur = g_list[g_curconv];
	sess *ss = cur->ss;
	char *m;
	int i, any_run = 0;

	chtui_lock();
	for (i = 0; i < g_nconv; i++)
		if (g_list[i]->running) any_run = 1;
	chtui_unlock();

	if (!strcmp(cmd, "/exit") || !strcmp(cmd, "/quit") || !strcmp(cmd, "/q")) {
		if (any_run && !g_exit_armed) {
			g_exit_armed = 1;
			ui_notice(u, "还有对话在后台跑。再输一次 /exit 就全部取消并退出（也可以等它们跑完）");
			return 0;
		}
		return 1;
	}
	g_exit_armed = 0;
	if (!strcmp(cmd, "/cancel") || !strcmp(cmd, "/stop")) {
		if (!cur->running) {
			ui_notice(u, "当前对话没有在跑");
			return 0;
		}
		mconv_cancel(cur);
		m = xasprintf("已请求取消对话 %d…（等它把这一轮收尾）", cur->id);
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strcmp(cmd, "/next")) {
		if (g_nconv > 1) mconv_view((g_curconv + 1) % g_nconv);
		return 0;
	}
	if (!strcmp(cmd, "/prev")) {
		if (g_nconv > 1) mconv_view((g_curconv - 1 + g_nconv) % g_nconv);
		return 0;
	}
	if (!strcmp(cmd, "/switch") || !strncmp(cmd, "/switch ", 8)) {
		const char *arg = cmd[7] == ' ' ? cmd + 8 : NULL;

		while (arg && *arg == ' ') arg++;
		if (arg && *arg) {
			int idx = -1;

			if (arg[0] >= '0' && arg[0] <= '9') idx = atoi(arg) - 1;
			else
				for (i = 0; i < g_nconv; i++)
					if (g_list[i]->ss->id && strstr(g_list[i]->ss->id, arg)) {
						idx = i;
						break;
					}
			if (idx >= 0 && idx < g_nconv) mconv_view(idx);
			else ui_notice(u, "没这个对话序号 / 会话 id 片段（/switch 不带参数可弹列表）");
		} else {
			const char **items = xmalloc((size_t)g_nconv * sizeof *items);
			char **buf = xmalloc((size_t)g_nconv * sizeof *buf);
			int sel;

			chtui_lock();
			for (i = 0; i < g_nconv; i++) {
				conv *cv = g_list[i];

				buf[i] = xasprintf("%d.  %-8s %s%s", cv->id,
						   cv->running ? "[运行中]" : "[空闲]",
						   (cv->ss && cv->ss->title && *cv->ss->title)
							   ? cv->ss->title
							   : (cv->ss && cv->ss->id ? cv->ss->id : "新对话"),
						   i == g_curconv ? "   ← 当前" : "");
				items[i] = buf[i];
			}
			chtui_unlock();
			sel = ui_pick(u, "切到哪个对话？", items, g_nconv);
			for (i = 0; i < g_nconv; i++) free(buf[i]);
			free(buf);
			free(items);
			if (sel >= 0 && sel < g_nconv) mconv_view(sel);
		}
		return 0;
	}
	if (!strcmp(cmd, "/new")) {
		sess *n;

		if (g_nconv >= CONV_MAX) {
			ui_notice(u, "对话太多了（这个版本上限 12 个），/close 几个再开");
			return 0;
		}
		n = sess_create(g_mdir, NULL, cf, g_msys);
		mconv_new(n);
		mconv_view(g_nconv - 1);
		m = xasprintf("新对话 %d（%s）。原来的对话留在后台，^T 切过去",
			      g_list[g_curconv]->id, n->id);
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strcmp(cmd, "/close")) {
		int oldid = cur->id;

		if (cur->running) {
			ui_notice(u, "当前对话还在跑；先 /cancel，等它停下再 /close");
			return 0;
		}
		mconv_drop(g_curconv);
		if (g_nconv == 0) {
			sess *nss = sess_create(g_mdir, NULL, cf, g_msys);

			mconv_new(nss);
		}
		mconv_view(g_curconv < 0 ? 0 : g_curconv);
		m = xasprintf("已关闭对话 %d%s", oldid, g_nconv == 1 ? "（开了个新的空对话）" : "");
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strcmp(cmd, "/model") || !strncmp(cmd, "/model ", 7)) {
		if (any_run) {
			ui_notice(u, "还有对话在跑；全局模型/思考强度现在不能换（等结束或 /cancel）");
			return 0;
		}
		cmd_model(cf, u, cmd[6] == ' ' ? cmd + 7 : NULL);
		return 0;
	}
	if (!strcmp(cmd, "/thinking") || !strncmp(cmd, "/thinking ", 10)) {
		const char *a = cmd[9] == ' ' ? cmd + 10 : NULL;

		if (any_run) {
			ui_notice(u, "还有对话在跑；全局模型/思考强度现在不能换（等结束或 /cancel）");
			return 0;
		}
		while (a && *a == ' ') a++;
		cmd_thinking(cf, u, a);
		return 0;
	}
	if (!strcmp(cmd, "/pull")) {
		if (any_run) {
			ui_notice(u, "还有对话在跑；先等它们结束再 /pull");
			return 0;
		}
		cmd_pull(cf, u);
		return 0;
	}
	if (!strcmp(cmd, "/id")) {
		m = xasprintf("对话 %d%s\n  会话 %s\n  父会话 %s\n  文件 %s%s", cur->id,
			      cur->running ? "（运行中）" : "", ss->id,
			      ss->parent ? ss->parent : "无", ss->path ? ss->path : "(内存)",
			      ss->has_cm ? "\n  已压缩过一段" : "");
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strcmp(cmd, "/usage")) {
		m = xasprintf("累计 输入 %ld · 输出 %ld · 共 %ld · %ldms · %d 条消息 · 上轮输入 %ld",
			      ss->ptok, ss->ctok, ss->ttok, ss->ms_total, ss->n, ss->last_prompt);
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strcmp(cmd, "/sessions")) {
		char *t = sess_list_text(g_mdir);

		ui_notice(u, t);
		free(t);
		return 0;
	}
	if (!strcmp(cmd, "/compact")) {
		if (any_run) {
			ui_notice(u, "有对话在跑的时候不压缩（摘要请求会动全局模型字段）");
			return 0;
		}
		do_compact(cf, ss, u, g_msys, 0);
		return 0;
	}
	if (!strncmp(cmd, "/fork", 5)) {
		int upto;
		sess *n;
		char err2[512];

		if (cur->running) {
			ui_notice(u, "当前对话还在跑，先等它结束或 /cancel");
			return 0;
		}
		if (cmd[5] == ' ') upto = atoi(cmd + 6);
		else upto = pick_fork_point(u, ss);
		if (upto < 0) return 0;
		if (g_nconv >= CONV_MAX) {
			ui_notice(u, "对话太多了（上限 12）");
			return 0;
		}
		n = sess_fork(ss, upto, cf, err2, sizeof err2);
		if (!n) {
			ui_notice(u, err2);
			return 0;
		}
		mconv_new(n);
		mconv_view(g_nconv - 1);
		m = xasprintf("分叉出对话 %d：%s（父 %s，%d 条消息）", g_list[g_curconv]->id, n->id,
			      ss->id, n->n);
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strncmp(cmd, "/regen", 6)) {
		int nth;
		char err2[512], *text;

		if (cur->running) {
			ui_notice(u, "当前对话还在跑，先等它结束或 /cancel");
			return 0;
		}
		nth = cmd[6] == ' ' ? atoi(cmd + 7) : 0;
		if (nth < 1) {
			int pick = pick_regen(u, ss);

			if (pick < 0) return 0;
			nth = pick + 1;
		}
		text = sess_regen(ss, nth - 1, err2, sizeof err2);
		if (!text) {
			ui_notice(u, err2);
			return 0;
		}
		m = xasprintf("回到第 %d 个提问之前重发（原文件已备份成 .bak-*）", nth);
		ui_notice(u, m);
		free(m);
		ui_stream_reset(cur->st);
		ui_stream_show_sess(cur->st, ss);
		ui_stream_user(cur->st, text);
		if (mconv_start(cur, text)) ui_notice(u, "开线程失败");
		free(text);
		return 0;
	}
	if (!strncmp(cmd, "/resume", 7)) {
		const char *key = cmd[7] == ' ' ? cmd + 8 : NULL;
		char *p;
		sess *n;
		char err2[512];
		int found = -1, k2;

		if (key) p = sess_find(g_mdir, key);
		else p = pick_session(u, ss, g_mdir, "切到哪个会话？");
		if (!p) {
			m = xasprintf("找不到会话 %s（/sessions 看看有哪些）", key ? key : "?");
			ui_notice(u, m);
			free(m);
			return 0;
		}
		for (k2 = 0; k2 < g_nconv; k2++)
			if (g_list[k2]->ss->path && !strcmp(g_list[k2]->ss->path, p)) {
				found = k2;
				break;
			}
		if (found >= 0) {
			free(p);
			mconv_view(found);
			return 0;
		}
		if (g_nconv >= CONV_MAX) {
			free(p);
			ui_notice(u, "对话太多了（上限 12），先 /close 一个");
			return 0;
		}
		n = sess_load(p, err2, sizeof err2);
		free(p);
		if (!n) {
			ui_notice(u, err2);
			return 0;
		}
		mconv_new(n);
		mconv_view(g_nconv - 1);
		m = xasprintf("打开 %s（%d 条消息，累计 %ld token）", n->id, n->n, n->ttok);
		ui_notice(u, m);
		free(m);
		return 0;
	}
	if (!strncmp(cmd, "/del", 4)) {
		char *p, *disp;
		int is_cur;

		if (cur->running) {
			ui_notice(u, "当前对话还在跑，先等它结束或 /cancel 再 /del");
			return 0;
		}
		if (cmd[4] == ' ') p = sess_find(g_mdir, cmd + 5);
		else p = pick_session(u, ss, g_mdir, "删哪个会话？");
		if (!p) {
			ui_notice(u, "没选到会话");
			return 0;
		}
		is_cur = ss->path && !strcmp(ss->path, p);
		disp = xasprintf("真的要删掉这个会话吗？%s\n  %s\n\n删了就找不回来（.bak-* 备份不动）",
				 is_cur ? "（就是当前这个，删完会开一个新的）" : "", p);
		if (!ui_confirm(u, disp)) {
			ui_notice(u, "已取消");
			free(disp);
			free(p);
			return 0;
		}
		free(disp);
		if (unlink(p)) {
			m = xasprintf("删不掉：%s", strerror(errno));
			ui_notice(u, m);
			free(m);
			free(p);
			return 0;
		}
		if (is_cur) {
			mconv_drop(g_curconv);
			if (g_nconv == 0) {
				sess *nss = sess_create(g_mdir, NULL, cf, g_msys);

				mconv_new(nss);
			}
			mconv_view(g_curconv < 0 ? 0 : g_curconv);
		}
		m = xasprintf("删了 %s%s", p, is_cur ? "（当前已换成新对话）" : "");
		ui_notice(u, m);
		free(m);
		free(p);
		return 0;
	}
	if (!strncmp(cmd, "/policy", 7)) {
		const char *v = cmd[7] == ' ' ? cmd + 8 : NULL;

		if (!v) {
			m = xasprintf("当前审批强度：%s（allow / ask / deny）", cf->outside_policy);
			ui_notice(u, m);
			free(m);
			return 0;
		}
		if (any_run) {
			ui_notice(u, "有对话在跑的时候不改审批策略");
			return 0;
		}
		if (strcmp(v, "allow") && strcmp(v, "ask") && strcmp(v, "deny")) {
			ui_notice(u, "只能是 allow、ask 或 deny");
			return 0;
		}
		free(cf->outside_policy);
		cf->outside_policy = xstrdup(v);
		m = xasprintf("沙箱外操作现在：%s%s", v, !strcmp(v, "allow") ? "（后台对话仍会拒绝需确认的操作）" : "");
		ui_notice(u, m);
		free(m);
		return 0;
	}
	print_tui_help(u);
	return 0;
}

static int cmd_chat_tui(cfg *cf, const char *dir, const char *sys, const char *resume)
{
	ui *u;
	sess *first = NULL;
	char err[512];
	int i;

	g_mcfg = cf;
	g_msys = sys;
	g_mdir = dir;
	g_nconv = 0;
	g_curconv = 0;
	g_next_conv_id = 0;
	g_exit_armed = 0;
	if (resume) {
		char *p = sess_find(dir, resume);

		if (!p) {
			fprintf(stderr, "chtui: 找不到会话 %s（试 --sessions 看有哪些）\n", resume);
			return 1;
		}
		first = sess_load(p, err, sizeof err);
		free(p);
		if (!first) {
			fprintf(stderr, "chtui: %s\n", err);
			return 1;
		}
	}
	tool_init();
	u = ui_curses_new(cf->throttle_ms);
	g_mui = u;
	ui_curses_set_tick(mconv_tick);
	ui_curses_set_switch(mconv_key_switch);
	if (!first) first = sess_create(dir, NULL, cf, sys);
	mconv_new(first);
	mconv_view(0);
	{
		char *m = xasprintf("%s %s · 模型 %s · 对话 1 · 直接打字就发，回复在后台；^T 切对话，/new 开新对话",
				    resume ? "续上" : "新会话", first->id, cf->model);

		ui_notice(u, m);
		free(m);
	}
	for (;;) {
		char *line = ui_curses_readline(u);
		conv *cur;

		if (!line) break;
		if (!*line) {
			free(line);
			continue;
		}
		if (line[0] == '/') {
			int rc = mconv_slash(line, u);

			free(line);
			if (rc) break;
			continue;
		}
		cur = g_list[g_curconv];
		if (cur->running) {
			ui_notice(u, "当前对话还在回复中。等它完成、/cancel，或者 /new 开一个新对话同时在后台等。");
			free(line);
			continue;
		}
		ui_stream_user(cur->st, line);
		if (mconv_start(cur, line)) ui_notice(u, "开线程失败");
		free(line);
	}
	/* 退出：取消所有还在跑的并等它们收尾，避免半截文件/野线程 */
	chtui_lock();
	for (i = 0; i < g_nconv; i++)
		if (g_list[i]->running) {
			g_list[i]->cancel = 1;
			if (g_list[i]->child) {
				uintptr_t ch = g_list[i]->child;

#ifdef _WIN32
				TerminateProcess((HANDLE)ch, 1);
#else
				kill((pid_t)ch, SIGTERM);
#endif
			}
		}
	chtui_unlock();
	for (i = 0; i < g_nconv; i++) mconv_join(g_list[i]);
	ui_curses_set_tick(NULL);
	ui_curses_set_switch(NULL);
	ui_curses_end(u);
	ui_destroy(u);
	g_mui = NULL;
	for (i = 0; i < g_nconv; i++) {
		sess_free(g_list[i]->ss);
		ui_stream_free(g_list[i]->st);
		free(g_list[i]);
		g_list[i] = NULL;
	}
	g_nconv = 0;
	return 0;
}

static int cmd_chat(const char *resume)
{
	char *bindir = cfg_bindir();
	cfg cf;
	char *sys = NULL, *dir = NULL, *line = NULL;
	size_t cap = 0;
	sess *ss = NULL;
	ui *u = NULL;
	char err[512];
	int ret = 0, tui;

	if (cfg_load(&cf, bindir)) {
		free(bindir);
		return 1;
	}
	if (!cfg_apikey(&cf))
		fprintf(stderr,
			"chtui: 提示：供应商 %s 没有配 key（config.json 的 key 或环境变量 %s）；本地无鉴权服务可忽略\n",
			cf.cur_pi >= 0 ? cf.provs[cf.cur_pi].name : "?", cf.key_env);
	dir = (cf.session_dir && chtui_path_abs(cf.session_dir))
		      ? xstrdup(cf.session_dir)
		      : xasprintf("%s/%s", bindir, cf.session_dir ? cf.session_dir : "sessions");
	{
		char *q;

		for (q = dir; *q; q++)
			if (*q == '\\') *q = '/';
	}
	sys = build_system(&cf);

	/* TUI 才有同时多对话；非终端/管道仍走下面的单对话同步循环 */
	if (ui_curses_ok() && !getenv("CHTUI_PLAIN")) {
		ret = cmd_chat_tui(&cf, dir, sys, resume);
		goto out;
	}

	if (resume) {
		char *p = sess_find(dir, resume);

		if (!p) {
			fprintf(stderr, "chtui: 找不到会话 %s（试 --sessions 看有哪些）\n", resume);
			ret = 1;
			goto out;
		}
		ss = sess_load(p, err, sizeof err);
		free(p);
		if (!ss) {
			fprintf(stderr, "chtui: %s\n", err);
			ret = 1;
			goto out;
		}
	} else {
		ss = sess_create(dir, NULL, &cf, sys);
	}

	g_ask_ui = NULL;
	tui = ui_curses_ok() && !getenv("CHTUI_PLAIN");
	if (tui) {
		u = ui_curses_new(cf.throttle_ms);
		if (resume) ui_curses_show_sess(u, ss);
	} else {
		u = ui_plain_new(STDOUT_FILENO, isatty(STDOUT_FILENO));
	}
	g_ask_ui = u;
	{
		char *m = xasprintf("%s %s · 模型 %s · %d 条消息",
				    resume ? "续上" : "新会话", ss->id, cf.model, ss->n);

		ui_notice(u, m);
		free(m);
	}

	for (;;) {
		if (tui) {
			free(line);
			line = ui_curses_readline(u);
			if (!line) break;
		} else {
			fputs(">> ", stdout);
			fflush(stdout);
			/* 提示符上按 ^C 会被 glibc 的 getline 静默重试（EINTR 不外抛），
			 * 所以这里只能把标记清掉，当作没发生。要退出用 /exit 或 ^D。 */
			sig_clear();
			{
				ssize_t got = getline(&line, &cap, stdin);

				if (got < 0) {
					printf("\n");
					break;
				}
				while (got > 0 && (line[got - 1] == '\n' || line[got - 1] == '\r'))
					line[--got] = 0;
			}
		}
		if (!*line) continue;
		if (line[0] == '/') {
			if (slash_cmd(line, &cf, &ss, u, sys)) break;
			continue;
		}
		ui_user(u, line);
		run_turn(&cf, ss, u, sys, line, NULL);
	}
out:
	if (u && tui) ui_curses_end(u);
	if (u) ui_destroy(u);
	free(line);
	sess_free(ss);
	free(dir);
	free(sys);
	cfg_free(&cf);
	free(bindir);
	return ret;
}

static int cmd_sysprompt(void)
{
	char *bindir = cfg_bindir();
	cfg cf;
	char *t;

	if (cfg_load(&cf, bindir)) {
		free(bindir);
		return 1;
	}
	t = tool_schema_pretty(&cf);
	fputs(t, stdout);
	free(t);
	cfg_free(&cf);
	free(bindir);
	return 0;
}

static int cmd_sessions(void)
{
	char *bindir = cfg_bindir();
	cfg cf;
	char *dir;

	if (cfg_load(&cf, bindir)) {
		free(bindir);
		return 1;
	}
	dir = (cf.session_dir && chtui_path_abs(cf.session_dir))
		      ? xstrdup(cf.session_dir)
		      : xasprintf("%s/%s", bindir, cf.session_dir ? cf.session_dir : "sessions");
	{
		char *q;

		for (q = dir; *q; q++)
			if (*q == '\\') *q = '/';
	}
	sess_list(dir);
	free(dir);
	cfg_free(&cf);
	free(bindir);
	return 0;
}

/* 离线回放：把录下来的 SSE 当输入喂，完全不走网络 */
static int cmd_replay(const char *path)
{
	FILE *f = fopen(path, "rb");
	ui *u;
	stream_acc acc;
	byte_src src;
	char err[512] = "";
	int rc, ret = 0;

	if (!f) {
		fprintf(stderr, "chtui: 打不开 %s\n", path);
		return 1;
	}
	u = ui_plain_new(STDOUT_FILENO, isatty(STDOUT_FILENO));
	bstr_init(&acc.content);
	bstr_init(&acc.reasoning);
	sacc_init(&acc);
	src.f = f;
	src.hc = NULL;
	rc = run_sse(u, &src, NULL, 0, &acc, err, sizeof err);
	fclose(f);
	sacc_finish(&acc);
	if (rc) {
		ui_notice(u, err);
		ret = 1;
	} else {
		char *m;

		show_tools(u, &acc);
		m = xasprintf("[回放 %s · 输入 %ld · 输出 %ld · 共 %ld · %d 个工具调用]", path,
				    acc.ptok, acc.ctok, acc.ttok, acc.ntc);

		ui_status(u, m);
		free(m);
	}
	sacc_free(&acc);
	ui_destroy(u);
	return ret;
}

/* ---------- 用真机样本验流式解析 ---------- */

static int replay_into(ui *u, const char *path, int prov, stream_acc *acc, char *err,
		       size_t errsz)
{
	FILE *f = fopen(path, "rb");
	byte_src src;
	int rc;

	if (!f) {
		snprintf(err, errsz, "打不开 %s", path);
		return -1;
	}
	src.f = f;
	src.hc = NULL;
	sacc_init(acc);
	acc->prov = prov;
	rc = run_sse(u, &src, NULL, 0, acc, err, errsz);
	fclose(f);
	sacc_finish(acc);
	return rc;
}

static int test_stream(const char *bindir)
{
	char path[1024];
	char err[512];
	ui *u;
	stream_acc acc;

	printf("\n-- 流式解析（testdata 里的真机样本）--\n");
	u = ui_plain_new(-1, 0); /* 静音 */

	snprintf(path, sizeof path, "%s/testdata/sse-minicpm5-2b-reasoning.txt", bindir);
	if (!replay_into(u, path, 0, &acc, err, sizeof err)) {
		ok(acc.has_content && acc.content.len > 0, "MiniCPM5-2B：正文累积");
		ok(acc.has_reasoning && acc.reasoning.len > 0, "MiniCPM5-2B：delta.reasoning 被认出来");
		ok(!strcmp(acc.content.s, "\n\n9.11大。"),
		   "MiniCPM5-2B：正文逐字节正确（12 字节，含开头两个空行）");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	sacc_free(&acc);

	snprintf(path, sizeof path, "%s/testdata/sse-qwen-reasoning.txt", bindir);
	if (!replay_into(u, path, 0, &acc, err, sizeof err)) {
		ok(acc.reasoning.len > 1000, "Qwen3.8：长推理段（同一套 delta.reasoning 字段）");
		ok(acc.content.s && strstr(acc.content.s, "9.9") != NULL, "Qwen3.8：正文");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	sacc_free(&acc);

	snprintf(path, sizeof path, "%s/testdata/sse-deepseek-toolcall.txt", bindir);
	if (!replay_into(u, path, 0, &acc, err, sizeof err)) {
		ok(acc.ntc == 1, "DeepSeek：解析出 1 个工具调用");
		ok(!strcmp(acc.tc[0].name, "read"), "DeepSeek：工具名 read");
		ok(acc.tc[0].id && !strncmp(acc.tc[0].id, "call_", 5), "DeepSeek：tool_call id 只在第一片，抓到了");
		ok(acc.tc[0].args && !strcmp(acc.tc[0].args, "{\"path\": \"/etc/hostname\"}"),
		   "DeepSeek：分片 arguments 拼成完整 JSON");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	sacc_free(&acc);

	snprintf(path, sizeof path, "%s/testdata/sse-minicpm5-2b-toolcall.txt", bindir);
	if (!replay_into(u, path, 0, &acc, err, sizeof err)) {
		jdoc d;

		ok(acc.ntc == 1, "MiniCPM5-2B：工具调用 1 个");
		ok(!strcmp(acc.tc[0].args, "{\"path\": \"/etc/hostname\"}"),
		   "MiniCPM5-2B：arguments 精确还原（含空格）");
		if (!jdoc_parse(&d, acc.tc[0].args, strlen(acc.tc[0].args))) {
			char *p2 = jt_dup(d.js, jo_get(d.js, d.t, "path"));

			ok_str(p2, "/etc/hostname", "arguments 能被再解析成 {path:");
			free(p2);
			jdoc_free(&d);
		}
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	sacc_free(&acc);

	/* ---- Anthropic / Gemini（按官方文档格式手写的样本，不是真机录的） ---- */
	snprintf(path, sizeof path, "%s/testdata/sse-anthropic-text.txt", bindir);
	if (!replay_into(u, path, PROV_ANTHROPIC, &acc, err, sizeof err)) {
		ok(acc.has_content && !strcmp(acc.content.s, "9.9 更大。"), "Anthropic：text_delta 累积正文");
		ok(acc.has_reasoning && !strcmp(acc.reasoning.s, "先比一比。"),
		   "Anthropic：thinking_delta 走推理段");
		ok(acc.ptok == 42 && acc.ctok == 17, "Anthropic：两处 usage 分别取到");
		ok(!strcmp(acc.finish, "end_turn"), "Anthropic：stop_reason 记下来了");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	sacc_free(&acc);

	snprintf(path, sizeof path, "%s/testdata/sse-anthropic-tool.txt", bindir);
	if (!replay_into(u, path, PROV_ANTHROPIC, &acc, err, sizeof err)) {
		ok(acc.ntc == 1, "Anthropic：解析出 1 个 tool_use");
		ok(acc.ntc == 1 && !strcmp(acc.tc[0].name, "read"), "Anthropic：工具名 read");
		ok(acc.ntc == 1 && !strcmp(acc.tc[0].id, "toolu_01ABC"), "Anthropic：工具 id 保留");
		ok(acc.ntc == 1 && !strcmp(acc.tc[0].args, "{\"path\": \"/etc/hostname\"}"),
		   "Anthropic：input_json_delta 拼成完整 JSON（不用再解转义）");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	sacc_free(&acc);

	snprintf(path, sizeof path, "%s/testdata/sse-gemini-text.txt", bindir);
	if (!replay_into(u, path, PROV_GEMINI, &acc, err, sizeof err)) {
		ok(acc.has_content && !strcmp(acc.content.s, "9.9 更大。"), "Gemini：parts.text 累积");
		ok(acc.ptok == 20 && acc.ctok == 5 && acc.ttok == 25, "Gemini：usageMetadata 三个数");
		ok(!strcmp(acc.finish, "STOP"), "Gemini：finishReason 记下来了");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	sacc_free(&acc);

	snprintf(path, sizeof path, "%s/testdata/sse-gemini-tool.txt", bindir);
	if (!replay_into(u, path, PROV_GEMINI, &acc, err, sizeof err)) {
		ok(acc.ntc == 1, "Gemini：解析出 1 个 functionCall");
		ok(acc.ntc == 1 && !strcmp(acc.tc[0].name, "read"), "Gemini：工具名 read");
		ok(acc.ntc == 1 && !strcmp(acc.tc[0].args, "{\"path\":\"/etc/hostname\"}"),
		   "Gemini：args 原样取成 JSON 文本");
	} else {
		printf("  [FAIL] %s\n", err);
		g_fail++;
	}
	sacc_free(&acc);

	ui_destroy(u);
	return 1;
}

static int cmd_config(void)
{
	char *bindir = cfg_bindir();
	cfg cf;
	int i;

	if (cfg_load(&cf, bindir)) return 1;
	printf("bindir      %s\n", cf.bindir);
	printf("config      %s\n", cf.path);
	{
		char *u = cfg_url(&cf);

		printf("provider    %s\n", cf.provider);
		printf("url         %s\n", u);
		free(u);
	}
	printf("model       %s\n", cf.model);
	printf("thinking    %s\n", cf.thinking);
	{
		int i, j;

		printf("providers   %d 家（当前 #%d）\n", cf.nprovs, cf.cur_pi);
		for (i = 0; i < cf.nprovs; i++) {
			provider *p = &cf.provs[i];

			printf("  [%s] type=%s url=%s%s key=%s models=%d\n", p->name, p->type,
			       *p->url ? p->url : "(默认)", *p->models_url ? " (自定义 models_url)" : "",
			       (p->key && *p->key) || getenv(p->key_env && *p->key_env ? p->key_env : "") ?
				       "(已设置)" : "(缺失)",
			       p->nmodels);
			for (j = 0; j < p->nmodels; j++) printf("      %s%s\n", p->models[j],
								i == cf.cur_pi && !strcmp(p->models[j], cf.model) ? "  ← 当前" : "");
		}
	}
	printf("key         %s\n", cfg_apikey(&cf) ? "(已设置)" : "(缺失！)");
	printf("stream      %d\n", cf.stream);
	printf("timeout     %d\n", cf.timeout);
	printf("params      %s\n", cf.params);
	printf("headers     %d 个\n", cf.nheaders);
	for (i = 0; i < cf.nheaders; i++) printf("            %s\n", cf.headers[i]);
	printf("shell       %s \"%s\"\n", cf.shell_bin, cf.shell_prefix);
	printf("tools       %d 个:", cf.ntools);
	for (i = 0; i < cf.ntools; i++) printf(" %s", cf.tools[i]);
	printf("  (max_rounds=%d, read_slice=%zu, read_max=%zu)\n", cf.max_rounds, cf.read_slice,
	       cf.read_max);
	printf("context     compact_at=%.2f keep_recent=%d summary_model=%s\n", cf.compact_at,
	       cf.keep_recent_tokens, *cf.summary_model ? cf.summary_model : "(同主模型)");
	printf("session     %s\n", cf.session_dir);
	printf("security    roots=%d policy=%s audit=%s\n", cf.nroots, cf.outside_policy, cf.audit);
	cfg_free(&cf);
	free(bindir);
	return 0;
}

int main(int argc, char **argv)
{
#ifndef _WIN32
	signal(SIGPIPE, SIG_IGN);
#endif
	setlocale(LC_ALL, ""); /* ncursesw 要靠它认 UTF-8 */
	sig_install();
	sec_set_confirm(ask_confirm);
	if (argc > 1 && !strcmp(argv[1], "--selftest")) return cmd_selftest();
	if (argc > 2 && !strcmp(argv[1], "--hash")) return cmd_hash(argv[2]);
	if (argc > 2 && !strcmp(argv[1], "--ask")) return cmd_ask(argv[2]);
	if (argc > 2 && !strcmp(argv[1], "--replay")) return cmd_replay(argv[2]);
	if (argc > 3 && !strcmp(argv[1], "--chat") && !strcmp(argv[2], "--resume"))
		return cmd_chat(argv[3]);
	if (argc > 2 && !strcmp(argv[1], "--resume")) return cmd_chat(argv[2]);
	if (argc > 1 && !strcmp(argv[1], "--chat")) return cmd_chat(NULL);
	if (argc > 1 && !strcmp(argv[1], "--sessions")) return cmd_sessions();
	if (argc > 1 && !strcmp(argv[1], "-sysprompt")) return cmd_sysprompt();
	if (argc > 1 && !strcmp(argv[1], "--sysprompt")) return cmd_sysprompt();
	if (argc > 1 && !strcmp(argv[1], "--config")) return cmd_config();
	if (argc == 1) return cmd_chat(NULL); /* 直接跑 = 开新对话 */
	fprintf(stderr,
		"用法:\n"
		"  chtui                          直接开始新对话\n"
		"  chtui --chat                   同上（显式）\n"
		"  chtui --resume <id|last|前缀>   接着上次聊\n"
		"  chtui --sessions               列会话\n"
		"  chtui --sysprompt              打出入装时的工具提示词（可直接当 schema_file）\n"
		"  chtui --ask \"问题\"              一次性提问，不存档\n"
		"  chtui --config                 打印解析后的配置\n"
		"  chtui --hash <文件>             sha256 + 字节数\n"
		"  chtui --replay <sse文件>        离线回放，不联网\n"
		"  chtui --selftest               自检\n");
	return 2;
}
