#include "sess.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "compat.h"
#include "hash.h"
#include "json.h"
#include "util.h"

/* ---------- 小工具 ---------- */

static void write_all(int fd, const char *p, size_t n)
{
	while (n) {
		ssize_t w = write(fd, p, n);

		if (w <= 0) {
			if (errno == EINTR) continue;
			die("写会话文件失败：%s", strerror(errno));
		}
		p += w;
		n -= (size_t)w;
	}
}

static int mkdir_p(const char *path)
{
	char *p = xstrdup(path);
	size_t i, n = strlen(p);
	int rc = 0;

	for (i = 0; i < n; i++)
		if (p[i] == '\\') p[i] = '/';
	for (i = 1; i <= n; i++) {
		if (p[i] != '/' && p[i]) continue;
		p[i] = 0;
#ifdef _WIN32
		if (_mkdir(p) && GetFileAttributesA(p) == INVALID_FILE_ATTRIBUTES) rc = -1;
#else
		if (mkdir(p, 0700) && errno != EEXIST) rc = -1;
#endif
		p[i] = '/';
		if (rc) break;
	}
	free(p);
	return rc;
}

static void rand_hex(char *out, size_t nhex)
{
	unsigned char b[8] = {0};
#ifdef _WIN32
	unsigned long long v = GetTickCount64() ^ ((unsigned long long)_getpid() << 32) ^
			       ((unsigned long long)rand() << 7);

	memcpy(b, &v, sizeof b);
#else
	int fd = open("/dev/urandom", O_RDONLY);

	if (fd >= 0) {
		if (read(fd, b, sizeof b) != (ssize_t)sizeof b) memset(b, 0, sizeof b);
		close(fd);
	} else {
		time_t t = time(NULL);

		memcpy(b, &t, sizeof b < sizeof t ? sizeof b : sizeof t);
	}
#endif
	hash_tohex(b, (nhex + 1) / 2, out);
}

/* ---------- 写一行 ---------- */

static void msg_line(bstr *b, const smsg *m)
{
	bstr_adds(b, "{\"t\":\"msg\",\"role\":");
	jw_str(b, m->role ? m->role : "user");
	bstr_adds(b, ",\"content\":");
	if (m->content)
		jw_str(b, m->content);
	else
		bstr_adds(b, "null");
	if (m->reasoning) {
		bstr_adds(b, ",\"reasoning\":");
		jw_str(b, m->reasoning);
	}
	if (m->tool_calls) {
		bstr_adds(b, ",\"tool_calls\":");
		bstr_adds(b, m->tool_calls);
	}
	if (m->tool_call_id) {
		bstr_adds(b, ",\"tool_call_id\":");
		jw_str(b, m->tool_call_id);
	}
	if (m->name) {
		bstr_adds(b, ",\"name\":");
		jw_str(b, m->name);
	}
	if (m->images && *m->images) {
		bstr_adds(b, ",\"images\":");
		bstr_adds(b, m->images);
	}
	bstr_addc(b, '}');
}


/* 一句话 → 显示名：换行压成空格，超长在字符边界上截断 */
static char *title_make(const char *raw)
{
	size_t n = strlen(raw), i, cut;
	char *t = xstrdup(raw);

	for (i = 0; i < n; i++)
		if (t[i] == '\n' || t[i] == '\t' || t[i] == '\r') t[i] = ' ';
	cut = n > 42 ? 42 : n;
	while (cut > 0 && ((unsigned char)t[cut] & 0xC0) == 0x80) cut--;
	if (n <= 42) return t;
	t[cut] = 0;
	{
		char *o = xasprintf("%s…", t);

		free(t);
		return o;
	}
}

/* 第一句用户输入 → 显示名。读 64KB 就够 */
static char *title_of(const char *path)
{
	FILE *f = fopen(path, "rb");
	char *buf;
	size_t r, pos = 0;
	char *out = NULL;

	if (!f) return NULL;
	buf = xmalloc(65536);
	r = fread(buf, 1, 65535, f);
	fclose(f);
	buf[r] = 0;
	while (pos < r) {
		char *nl = memchr(buf + pos, '\n', r - pos);
		size_t len = nl ? (size_t)(nl - (buf + pos)) : r - pos;
		jdoc d;

		if (len && !jdoc_parse(&d, buf + pos, len)) {
			const jsmntok_t *t = jo_get(d.js, d.t, "t");
			const jsmntok_t *role = jo_get(d.js, d.t, "role");

			if (t && jt_eq(d.js, t, "msg") && role && jt_eq(d.js, role, "user")) {
				const jsmntok_t *c = jo_get(d.js, d.t, "content");

				if (c && c->type == JSMN_STRING) {
					char *raw = jt_dup(d.js, c);

					out = title_make(raw);
					free(raw);
				}
				jdoc_free(&d);
				break;
			}
			jdoc_free(&d);
		}
		if (!nl) break;
		pos = (size_t)(nl - buf) + 1;
	}
	free(buf);
	return out;
}

/* ---------- 建会话 ---------- */

sess *sess_create(const char *dir, const char *parent, const cfg *cf, const char *sys)
{
	sess *s = xmalloc(sizeof *s);
	bstr b;
	char stamp[32], hex[8];
	struct tm tm;
	time_t now = time(NULL);

	memset(s, 0, sizeof *s);
	s->fd = -1;
	if (dir) {
		s->dir = xstrdup(dir);
		if (mkdir_p(dir)) die("建不了会话目录：%s (%s)", dir, strerror(errno));
	}
	chtui_localtime_r(&now, &tm);
	strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
	rand_hex(hex, 4);
	s->id = xasprintf("%s-%s", stamp, hex);
	if (parent) s->parent = xstrdup(parent);

	if (dir) s->path = xasprintf("%s/%s.jsonl", s->dir, s->id);

	bstr_init(&b);
	bstr_adds(&b, "{\"t\":\"head\",\"v\":1,\"id\":");
	jw_str(&b, s->id);
	bstr_adds(&b, ",\"parent\":");
	if (s->parent)
		jw_str(&b, s->parent);
	else
		bstr_adds(&b, "null");
	bstr_addf(&b, ",\"created\":%ld,\"model\":", (long)now);
	jw_str(&b, cf->model ? cf->model : "");
	bstr_adds(&b, ",\"base\":");
	jw_str(&b, cf->url ? cf->url : "");
	bstr_adds(&b, ",\"sys_sha\":");
	if (sys && *sys) {
		uint8_t d[32];
		char hx[65];

		if (!hash_sha256(sys, strlen(sys), d)) {
			hash_tohex(d, 32, hx);
			jw_str(&b, hx);
		} else {
			bstr_adds(&b, "\"\"");
		}
	} else {
		bstr_adds(&b, "\"\"");
	}
	bstr_addc(&b, '}');
	/* 先不落盘：一句没说就退出的话不该留个空会话文件 */
	s->head = b;
	return s;
}

/* 真要写东西了才建文件（写 head + 打开 append） */
static void sess_open_file(sess *s)
{
	if (s->fd >= 0 || !s->dir) return;
	s->fd = open(s->path, O_WRONLY | O_CREAT | O_APPEND | O_BINARY, 0600);
	if (s->fd < 0) die("建不了会话文件：%s (%s)", s->path, strerror(errno));
	if (s->head.len) {
		write_all(s->fd, s->head.s, s->head.len);
		write_all(s->fd, "\n", 1);
	}
	s->nlines = 1;
}

/* ---------- 加载 ---------- */

static void smsg_free(smsg *m)
{
	free(m->role);
	free(m->content);
	free(m->reasoning);
	free(m->tool_calls);
	free(m->tool_call_id);
	free(m->name);
	free(m->images);
	memset(m, 0, sizeof *m);
}

static void sess_push(sess *s, const smsg *m)
{
	if (s->n == s->cap) {
		s->cap = s->cap ? s->cap * 2 : 16;
		s->m = xrealloc(s->m, (size_t)s->cap * sizeof *s->m);
	}
	s->m[s->n++] = *m;
}

static char *tok_slice(const char *js, const jsmntok_t *t)
{
	return t ? xstrndup(js + t->start, (size_t)(t->end - t->start)) : NULL;
}

void sess_free(sess *s)
{
	int i;

	if (!s) return;
	if (s->fd >= 0) close(s->fd);
	for (i = 0; i < s->n; i++) smsg_free(&s->m[i]);
	free(s->m);
	free(s->cm.summary);
	bstr_free(&s->head);
	free(s->title);
	free(s->dir);
	free(s->path);
	free(s->id);
	free(s->parent);
	free(s);
}

sess *sess_load(const char *path, char *err, size_t errsz)
{
	FILE *f = fopen(path, "rb");
	bstr all;
	long lineno = 0;
	size_t pos = 0;
	sess *s = xmalloc(sizeof *s);

	memset(s, 0, sizeof *s);
	s->fd = -1;
	s->path = xstrdup(path);
	if (!f) {
		snprintf(err, errsz, "打不开 %s：%s", path, strerror(errno));
		free(s->path);
		free(s);
		return NULL;
	}
	bstr_init(&all);
	{
		char buf[8192];
		size_t r;

		while ((r = fread(buf, 1, sizeof buf, f)) > 0) bstr_addn(&all, buf, r);
	}
	fclose(f);
	if (!all.s) {
		bstr_free(&all);
		snprintf(err, errsz, "%s 是空文件", path);
		free(s->path);
		free(s);
		return NULL;
	}

	while (pos <= all.len) {
		size_t end = pos;
		char *line;
		jdoc d;
		const jsmntok_t *t;

		while (end < all.len && all.s[end] != '\n') end++;
		if (end == pos && end == all.len) break;
		lineno++;
		line = xstrndup(all.s + pos, end - pos);
		pos = end + 1;
		if (!*line) {
			free(line);
			continue;
		}
		if (jdoc_parse(&d, line, strlen(line))) {
			/* 无末尾换行的最后一行 → 崩在半路，忽略 */
			if (end == all.len) {
				fprintf(stderr, "chtui: 注意：%s 第 %ld 行不完整（像是崩溃残尾），已忽略\n",
					path, lineno);
				free(line);
				break;
			}
			snprintf(err, errsz, "%s 第 %ld 行不是合法 JSON", path, lineno);
			free(line);
			sess_free(s);
			bstr_free(&all);
			return NULL;
		}
		t = jo_get(d.js, d.t, "t");
		if (t && jt_eq(d.js, t, "head")) {
			const jsmntok_t *v;

			v = jo_get(d.js, d.t, "id");
			if (v) s->id = jt_dup(d.js, v);
			v = jo_get(d.js, d.t, "parent");
			if (v && v->type == JSMN_STRING) s->parent = jt_dup(d.js, v);
			v = jo_get(d.js, d.t, "ptok");
			s->ptok = jt_int(d.js, v, 0);
		} else if (t && jt_eq(d.js, t, "msg")) {
			smsg m;
			const jsmntok_t *v;

			memset(&m, 0, sizeof m);
			m.line = lineno;
			v = jo_get(d.js, d.t, "role");
			m.role = jt_dup(d.js, v);
			v = jo_get(d.js, d.t, "content");
			if (v && v->type == JSMN_STRING) m.content = jt_dup(d.js, v);
			v = jo_get(d.js, d.t, "reasoning");
			if (v && v->type == JSMN_STRING) m.reasoning = jt_dup(d.js, v);
			v = jo_get(d.js, d.t, "tool_calls");
			if (v && v->type == JSMN_ARRAY) m.tool_calls = tok_slice(d.js, v);
			v = jo_get(d.js, d.t, "tool_call_id");
			if (v && v->type == JSMN_STRING) m.tool_call_id = jt_dup(d.js, v);
			v = jo_get(d.js, d.t, "name");
			if (v && v->type == JSMN_STRING) m.name = jt_dup(d.js, v);
			v = jo_get(d.js, d.t, "images");
			if (v && v->type == JSMN_ARRAY) m.images = tok_slice(d.js, v);
			if (!m.role) m.role = xstrdup("user");
			sess_push(s, &m);
		} else if (t && jt_eq(d.js, t, "compact")) {
			const jsmntok_t *v = jo_get(d.js, d.t, "summary");

			free(s->cm.summary);
			s->cm.from = (int)jt_int(d.js, jo_get(d.js, d.t, "from"), 0);
			s->cm.to = (int)jt_int(d.js, jo_get(d.js, d.t, "to"), 0);
			s->cm.summary = v ? jt_dup(d.js, v) : NULL;
			s->has_cm = 1;
		} else if (t && jt_eq(d.js, t, "meta")) {
			const jsmntok_t *u = jo_get(d.js, d.t, "usage");

			long lp = jt_int(d.js, jo_get(d.js, u, "prompt_tokens"), 0);

			if (lp > s->last_prompt) s->last_prompt = lp;
			s->ptok += lp;
			s->ctok += jt_int(d.js, jo_get(d.js, u, "completion_tokens"), 0);
			s->ttok += jt_int(d.js, jo_get(d.js, u, "total_tokens"), 0);
			s->ms_total += jt_int(d.js, jo_get(d.js, d.t, "ms"), 0);
		}
		/* 其余（tool / compact）留给 M4/M6，遇到不认识的 t 就当无事发生 */
		jdoc_free(&d);
		free(line);
	}
	bstr_free(&all);
	s->nlines = lineno;
	s->title = title_of(path);
	if (!s->id) {
		const char *b = strrchr(path, '/');
		const char *dot;

		b = b ? b + 1 : path;
		dot = strrchr(b, '.');
		s->id = dot && dot > b ? xstrndup(b, (size_t)(dot - b)) : xstrdup(b);
	}
	/* 续写：重新以 append 方式打开 */
	s->fd = open(path, O_WRONLY | O_APPEND | O_BINARY);
	{
		const char *b = strrchr(path, '/');

		s->dir = b ? xstrndup(path, (size_t)(b - path)) : xstrdup(".");
	}
	return s;
}

/* ---------- 追加 ---------- */

/* 复制一份进内存；落盘时 line 才被填成真行号 */
static smsg *push_copy(sess *s, const smsg *m)
{
	smsg k;

	memset(&k, 0, sizeof k);
	k.role = xstrdup(m->role ? m->role : "user");
	k.content = m->content ? xstrdup(m->content) : NULL;
	k.reasoning = m->reasoning ? xstrdup(m->reasoning) : NULL;
	k.tool_calls = m->tool_calls ? xstrdup(m->tool_calls) : NULL;
	k.tool_call_id = m->tool_call_id ? xstrdup(m->tool_call_id) : NULL;
	k.name = m->name ? xstrdup(m->name) : NULL;
	k.images = m->images ? xstrdup(m->images) : NULL;
	/* line==0 表示「还没落盘」。不落盘的纯内存会话（dir==NULL）没有真行号，
	   给个虚拟序号，省得 sess_commit 把它当成待写的一直留着 */
	k.line = s->dir ? 0 : s->n + 1;
	sess_push(s, &k);
	return &s->m[s->n - 1];
}

static void write_msg(sess *s, smsg *m)
{
	bstr b;

	if (!s->dir) return; /* 纯内存会话 */
	if (s->fd < 0) sess_open_file(s);
	bstr_init(&b);
	msg_line(&b, m);
	write_all(s->fd, b.s, b.len);
	write_all(s->fd, "\n", 1);
	s->nlines++;
	m->line = s->nlines;
	bstr_free(&b);
}

int sess_add(sess *s, const smsg *m)
{
	sess_open_file(s);
	write_msg(s, push_copy(s, m));
	if (!s->title && m->role && !strcmp(m->role, "user") && m->content)
		s->title = title_make(m->content);
	return 0;
}

int sess_add_soft(sess *s, const smsg *m)
{
	push_copy(s, m);
	return 0;
}

int sess_commit(sess *s)
{
	int i, any = 0;

	for (i = 0; i < s->n; i++)
		if (s->m[i].line == 0) {
			any = 1;
			break;
		}
	if (!any) return 0;
	/* 第一条消息是 soft 进来的时候文件还没建，这里必须先把 head 落盘，
	   否则 write_msg 看见 fd<0 就静默跳过——首轮用户输入就这么丢了 */
	sess_open_file(s);
	for (i = 0; i < s->n; i++)
		if (s->m[i].line == 0) write_msg(s, &s->m[i]);
	return 0;
}

void sess_drop_pending(sess *s)
{
	while (s->n > 0 && s->m[s->n - 1].line == 0) smsg_free(&s->m[--s->n]);
}

int sess_meta(sess *s, long ptok, long ctok, long ttok, long ms)
{
	bstr b;

	s->ptok += ptok;
	s->ctok += ctok;
	s->ttok += ttok;
	s->ms_total += ms;
	if (ptok > s->last_prompt) s->last_prompt = ptok; /* 上轮实测的上下文长度 */
	sess_open_file(s);
	if (s->fd < 0) return 0;
	bstr_init(&b);
	bstr_addf(&b, "{\"t\":\"meta\",\"usage\":{\"prompt_tokens\":%ld,", ptok);
	bstr_addf(&b, "\"completion_tokens\":%ld,\"total_tokens\":%ld},\"ms\":%ld}", ctok, ttok, ms);
	write_all(s->fd, b.s, b.len);
	write_all(s->fd, "\n", 1);
	s->nlines++;
	bstr_free(&b);
	return 0;
}

/* ---------- 转成 api 数组 ---------- */

/* ---------- 压缩 / fork / regen ---------- */

int sess_compact_add(sess *s, int from, int to, const char *summary, long tokens_before)
{
	bstr b;

	if (from < 0) from = 0;
	if (to > s->n) to = s->n;
	if (to <= from || !summary) return -1;
	sess_open_file(s);
	bstr_init(&b);
	bstr_addf(&b, "{\"t\":\"compact\",\"from\":%d,\"to\":%d,\"tokens_before\":%ld,\"summary\":",
		  from, to, tokens_before);
	jw_str(&b, summary);
	bstr_addc(&b, '}');
	if (s->fd >= 0) {
		write_all(s->fd, b.s, b.len);
		write_all(s->fd, "\n", 1);
		s->nlines++;
	}
	bstr_free(&b);
	free(s->cm.summary);
	s->cm.from = from;
	s->cm.to = to;
	s->cm.summary = xstrdup(summary);
	s->has_cm = 1;
	return 0;
}

/* 整文件拷一份做备份 */
static int backup_file(const char *path, char *dst, size_t dstsz)
{
	FILE *in = fopen(path, "rb"), *o;
	char buf[8192];
	size_t r;

	snprintf(dst, dstsz, "%s.bak-%ld", path, (long)time(NULL));
	o = fopen(dst, "wb");
	if (!in || !o) {
		if (in) fclose(in);
		if (o) fclose(o);
		return -1;
	}
	while ((r = fread(buf, 1, sizeof buf, in)) > 0)
		if (fwrite(buf, 1, r, o) != r) {
			fclose(in);
			fclose(o);
			return -1;
		}
	fclose(in);
	fclose(o);
	return 0;
}

/* 只留 head + 前 maxline 行里的非 head 行，原子替换 */
static int truncate_file(const char *path, long maxline, char *err, size_t errsz)
{
	FILE *in = fopen(path, "rb");
	char *line = NULL, *tmp;
	size_t cap = 0;
	ssize_t r;
	long lineno = 0;
	int fd, ok = 0;
	bstr head, body;

	if (!in) {
		snprintf(err, errsz, "打不开 %s", path);
		return -1;
	}
	bstr_init(&head);
	bstr_init(&body);
	while ((r = getline(&line, &cap, in)) > 0) {
		lineno++;
		if (lineno == 1 && !strncmp(line, "{\"t\":\"head\"", 11)) {
			bstr_addn(&head, line, (size_t)r);
			continue;
		}
		if (lineno > maxline) break;
		bstr_addn(&body, line, (size_t)r);
		if (line[r - 1] != '\n') bstr_addc(&body, '\n');
	}
	fclose(in);
	free(line);

	tmp = xasprintf("%s.rewrite-XXXXXX", path);
	fd = mkstemp(tmp);
	if (fd < 0) {
		snprintf(err, errsz, "建临时文件失败：%s", strerror(errno));
		goto out;
	}
	if ((head.len && write(fd, head.s, head.len) != (ssize_t)head.len) ||
	    (body.len && write(fd, body.s, body.len) != (ssize_t)body.len)) {
		snprintf(err, errsz, "写临时文件失败：%s", strerror(errno));
		close(fd);
		unlink(tmp);
		free(tmp);
		goto out;
	}
	fsync(fd);
	close(fd);
	if (rename(tmp, path)) {
		snprintf(err, errsz, "替换 %s 失败：%s", path, strerror(errno));
		unlink(tmp);
	}
	else ok = 1;
	free(tmp);
out:
	bstr_free(&head);
	bstr_free(&body);
	return ok ? 0 : -1;
}

sess *sess_fork(const sess *src, int upto, const cfg *cf, char *err, size_t errsz)
{
	sess *n;
	FILE *f;
	char *line = NULL, *path;
	size_t cap = 0;
	ssize_t r;
	long lineno = 0, boundary = 0;
	int ok = 1;

	if (!src->path) {
		snprintf(err, errsz, "这个会话没落盘，不能 fork");
		return NULL;
	}
	/* 留全部 → 整份拷贝（连消息之后的 compact/meta 一起带走） */
	if (upto < 0 || upto >= src->n)
		boundary = (1L << 30);
	else
		boundary = upto == 0 ? 0 : src->m[upto - 1].line;

	n = sess_create(src->dir, src->id, cf, NULL);
	sess_open_file(n);
	f = fopen(src->path, "rb");
	if (!f) {
		snprintf(err, errsz, "打不开 %s", src->path);
		sess_free(n);
		return NULL;
	}
	while ((r = getline(&line, &cap, f)) > 0) {
		lineno++;
		if (lineno > boundary) break;
		if (lineno == 1 && !strncmp(line, "{\"t\":\"head\"", 11)) continue;
		write_all(n->fd, line, (size_t)r);
		if (line[r - 1] != '\n') write_all(n->fd, "\n", 1);
		n->nlines++;
	}
	fclose(f);
	free(line);
	path = xstrdup(n->path);
	sess_free(n);
	n = sess_load(path, err, errsz);
	free(path);
	if (!n) ok = 0;
	(void)ok;
	return n;
}

char *sess_regen(sess *s, int nth, char *err, size_t errsz)
{
	int i, k = 0, idx = -1;
	char *text;
	long line;

	for (i = 0; i < s->n; i++) {
		if (!strcmp(s->m[i].role, "user")) {
			if (k == nth) {
				idx = i;
				break;
			}
			k++;
		}
	}
	if (idx < 0) {
		snprintf(err, errsz, "没有第 %d 个 user 消息（一共 %d 个）", nth, k);
		return NULL;
	}
	line = s->m[idx].line;
	if (line <= 1) {
		snprintf(err, errsz, "第 %d 个 user 消息就在第一行，没法再往前截", nth);
		return NULL;
	}
	if (!s->path) {
		snprintf(err, errsz, "这个会话没落盘，不能 regen");
		return NULL;
	}
	text = s->m[idx].content ? xstrdup(s->m[idx].content) : xstrdup("");
	{
		char bak[4096];

		if (backup_file(s->path, bak, sizeof bak)) {
			snprintf(err, errsz, "备份失败，为了安全没有截断");
			free(text);
			return NULL;
		}
	}
	/* Windows 不允许替换还开着的文件，先关掉句柄再重写 */
	if (s->fd >= 0) {
		close(s->fd);
		s->fd = -1;
	}
	if (truncate_file(s->path, line - 1, err, errsz)) {
		free(text);
		s->fd = open(s->path, O_WRONLY | O_APPEND | O_BINARY);
		return NULL;
	}
	s->fd = open(s->path, O_WRONLY | O_APPEND | O_BINARY);
	if (s->fd < 0) {
		snprintf(err, errsz, "重新打开 %s 失败", s->path);
		free(text);
		return NULL;
	}
	while (s->n > idx) smsg_free(&s->m[--s->n]);
	s->nlines = line - 1;
	if (s->has_cm && s->cm.to > s->n) { /* 摘要覆盖的消息被截掉了，事件也作废 */
		free(s->cm.summary);
		memset(&s->cm, 0, sizeof s->cm);
		s->has_cm = 0;
	}
	return text;
}

static msg mk_msg(const smsg *m)
{
	msg o;

	o.role = xstrdup(m->role ? m->role : "user");
	o.content = m->content ? xstrdup(m->content) : NULL;
	o.tool_calls = m->tool_calls ? xstrdup(m->tool_calls) : NULL;
	o.tool_call_id = m->tool_call_id ? xstrdup(m->tool_call_id) : NULL;
	o.name = m->name ? xstrdup(m->name) : NULL;
	o.images = m->images ? xstrdup(m->images) : NULL;
	return o;
}

msg *sess_to_msgs(const sess *s, int *n)
{
	msg *out = xmalloc((size_t)(s->n + 2) * sizeof *out);
	int i, k = 0;
	int from = s->has_cm ? s->cm.from : s->n;
	int to = s->has_cm ? s->cm.to : s->n;

	if (from > s->n) from = s->n;
	if (to > s->n) to = s->n;
	if (to < from) to = from;

	for (i = 0; i < from; i++) out[k++] = mk_msg(&s->m[i]);
	if (s->has_cm && s->cm.summary) {
		msg sm;

		sm.role = xstrdup("user");
		sm.content = xasprintf("【前面 %d 条消息的摘要，细节已省略】\n%s", to - from,
				       s->cm.summary);
		sm.tool_calls = NULL;
		sm.tool_call_id = NULL;
		sm.name = NULL;
		sm.images = NULL;
		out[k++] = sm;
	}
	for (i = to; i < s->n; i++) out[k++] = mk_msg(&s->m[i]);
	*n = k;
	return out;
}

long sess_est_tokens(const sess *s, int from, int to)
{
	long est = 0;
	int i;

	if (from < 0) from = 0;
	if (to > s->n) to = s->n;
	for (i = from; i < to; i++) {
		const char *p = s->m[i].content;
		long ascii = 0, wide = 0;

		for (; p && *p; p++) {
			unsigned char c = (unsigned char)*p;

			if (c < 0x80)
				ascii++;
			else if ((c & 0xC0) != 0x80)
				wide++;
		}
		est += ascii / 4 + wide;
		if (s->m[i].tool_calls) est += (long)strlen(s->m[i].tool_calls) / 4;
		if (s->m[i].images) est += (long)strlen(s->m[i].images) / 4; /* 图片按 base64 字长粗估 */
	}
	return est;
}

const smsg *sess_last(const sess *s)
{
	return s->n ? &s->m[s->n - 1] : NULL;
}

/* ---------- 找 / 列 ---------- */

char *sess_find(const char *dir, const char *key)
{
	DIR *d;
	struct dirent *e;
	char *best = NULL;
	time_t best_t = 0;

	if (!key || !*key) return NULL;
	if (strchr(key, '/')) { /* 直接给了路径 */
		struct stat st;

		return stat(key, &st) ? NULL : xstrdup(key);
	}
	d = opendir(dir);
	if (!d) return NULL;
	while ((e = readdir(d))) {
		size_t len = strlen(e->d_name);
		char *p;
		struct stat st;

		if (len < 6 || strcmp(e->d_name + len - 6, ".jsonl")) continue;
		if (!strcmp(key, "last")) {
			p = xasprintf("%s/%s", dir, e->d_name);
			if (!stat(p, &st) && st.st_mtime >= best_t) {
				best_t = st.st_mtime;
				free(best);
				best = p;
			} else {
				free(p);
			}
			continue;
		}
		/* 先认前缀，再退一步认子串 —— 手打 005439 这种也能命中 */
		if (strncmp(e->d_name, key, strlen(key)) && !strstr(e->d_name, key)) continue;
		p = xasprintf("%s/%s", dir, e->d_name);
		if (best) free(p);
		else best = p;
	}
	closedir(d);
	return best;
}

sess_info *sess_scan(const char *dir, int *n)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	sess_info *v = NULL;
	int cnt = 0, cap = 0, i, j;

	*n = 0;
	if (!d) return NULL;
	while ((e = readdir(d))) {
		size_t len = strlen(e->d_name);
		char *p;
		struct stat st;
		sess_info si;

		if (len < 6 || strcmp(e->d_name + len - 6, ".jsonl")) continue;
		p = xasprintf("%s/%s", dir, e->d_name);
		if (stat(p, &st)) {
			free(p);
			continue;
		}
		memset(&si, 0, sizeof si);
		si.path = p;
		si.mtime = st.st_mtime;
		{
			FILE *f = fopen(p, "rb");
			char buf[4096];

			if (f) {
				size_t r = fread(buf, 1, sizeof buf - 1, f);

				if (r) {
					char *nl = memchr(buf, '\n', r);
					jdoc jd;

					buf[r] = 0;
					if (!jdoc_parse(&jd, buf, nl ? (size_t)(nl - buf) : r)) {
						const jsmntok_t *pt = jo_get(jd.js, jd.t, "parent");

						si.id = jt_dup(jd.js, jo_get(jd.js, jd.t, "id"));
						si.model = jt_dup(jd.js, jo_get(jd.js, jd.t, "model"));
						if (pt && pt->type == JSMN_STRING) si.parent = jt_dup(jd.js, pt);
						jdoc_free(&jd);
					}
				}
				fclose(f);
			}
		}
		si.title = title_of(p);
		if (cnt == cap) {
			cap = cap ? cap * 2 : 16;
			v = xrealloc(v, (size_t)cap * sizeof *v);
		}
		v[cnt++] = si;
	}
	closedir(d);
	for (i = 1; i < cnt; i++) { /* 新 → 旧 */
		sess_info k = v[i];

		for (j = i - 1; j >= 0 && v[j].mtime < k.mtime; j--) v[j + 1] = v[j];
		v[j + 1] = k;
	}
	*n = cnt;
	return v;
}

void sess_scan_free(sess_info *v, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		free(v[i].id);
		free(v[i].path);
		free(v[i].title);
		free(v[i].model);
		free(v[i].parent);
	}
	free(v);
}

char *sess_find_other(const char *dir, const char *skip)
{
	DIR *d = opendir(dir);
	struct dirent *e;
	char *best = NULL;
	time_t best_t = 0;

	if (!d) return NULL;
	while ((e = readdir(d))) {
		size_t len = strlen(e->d_name);
		char *p;
		struct stat st;

		if (len < 6 || strcmp(e->d_name + len - 6, ".jsonl")) continue;
		p = xasprintf("%s/%s", dir, e->d_name);
		if (stat(p, &st) || (skip && !strcmp(p, skip)) || st.st_mtime < best_t) {
			free(p);
			continue;
		}
		free(best);
		best = p;
		best_t = st.st_mtime;
	}
	closedir(d);
	return best;
}

char *sess_list_text(const char *dir)
{
	sess_info *v;
	int n, i;
	bstr b;

	bstr_init(&b);
	bstr_addf(&b, "%s\n", dir);
	v = sess_scan(dir, &n);
	if (!n) {
		bstr_adds(&b, "  （空）\n");
		free(v);
		return bstr_steal(&b);
	}
	for (i = 0; i < n; i++) {
		char tm[32];
		struct tm tmv;
		time_t mt = v[i].mtime;

		localtime_r(&mt, &tmv);
		strftime(tm, sizeof tm, "%m-%d %H:%M", &tmv);
		bstr_addf(&b, "  %s  %s  %s%s%s\n", tm, v[i].id ? v[i].id : "?",
			  v[i].title ? v[i].title : "(还没有用户消息)",
			  v[i].parent && *v[i].parent ? "  ← " : "",
			  v[i].parent && *v[i].parent ? v[i].parent : "");
	}
	sess_scan_free(v, n);
	return bstr_steal(&b);
}

void sess_list(const char *dir)
{
	char *t = sess_list_text(dir);

	fputs(t, stdout);
	free(t);
}
