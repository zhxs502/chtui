#include "tool.h"

#include <errno.h>
#include <stdarg.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>
#ifndef _WIN32
#include <poll.h>
#include <sys/wait.h>
#endif

#include "compat.h"
#include "hash.h"
#include "text.h"
#include "json.h"
#include "sec.h"
#include "sig.h"

#define GUARD_SLOTS 1024
#define PATHBUF 4096

/* ---------- 守卫表：realpath → 上次 read 时的 sha256 ---------- */

typedef struct {
	char *path;
	uint8_t sha[32];
	size_t size;
	long mtime_ns;
	int used;
} gslot;

/* 每个对话一个线程，各管各的守卫表：A 对话读过的文件不算 B 对话读过 */
static _Thread_local gslot g_tab[GUARD_SLOTS];
static _Thread_local int g_count;

static unsigned int str_hash(const char *s)
{
	unsigned int h = 2166136261u;

	while (*s) {
		h ^= (unsigned char)*s++;
		h *= 16777619u;
	}
	return h;
}

void guard_put(const char *path, const uint8_t sha[32], size_t size, long mtime_ns)
{
	unsigned int i = str_hash(path) % GUARD_SLOTS;
	unsigned int n = 0;

	while (n++ < GUARD_SLOTS) {
		gslot *s = &g_tab[i];

		if (!s->used) {
			s->used = 1;
			s->path = xstrdup(path);
			g_count++;
			goto fill;
		}
		if (!strcmp(s->path, path)) goto fill;
		i = (i + 1) % GUARD_SLOTS;
	}
	return;
fill:
	memcpy(g_tab[i].sha, sha, 32);
	g_tab[i].size = size;
	g_tab[i].mtime_ns = mtime_ns;
}

int guard_lookup(const char *path, uint8_t sha[32])
{
	unsigned int i = str_hash(path) % GUARD_SLOTS;
	unsigned int n = 0;

	while (n++ < GUARD_SLOTS) {
		gslot *s = &g_tab[i];

		if (!s->used) return 0;
		if (!strcmp(s->path, path)) {
			if (sha) memcpy(sha, s->sha, 32);
			return 1;
		}
		i = (i + 1) % GUARD_SLOTS;
	}
	return 0;
}

int guard_count(void)
{
	return g_count;
}

void tool_init(void)
{
	int i;

	for (i = 0; i < GUARD_SLOTS; i++) {
		if (g_tab[i].used) free(g_tab[i].path);
		memset(&g_tab[i], 0, sizeof g_tab[i]);
	}
	g_count = 0;
}

/* ---------- 路径 ---------- */

/* 解析成规范绝对路径。目标不存在时解父目录再拼上文件名。 */
static int resolve(const char *p, char *out, int *exists)
{
#ifdef _WIN32
	char tmp[PATHBUF];
	char *q;

	if (!p || !*p) return -1;
	snprintf(tmp, sizeof tmp, "%s", p);
	for (q = tmp; *q; q++)
		if (*q == '\\') *q = '/';
	if (!_fullpath(out, tmp, PATHBUF)) return -1;
	for (q = out; *q; q++)
		if (*q == '\\') *q = '/';
	*exists = GetFileAttributesA(out) != INVALID_FILE_ATTRIBUTES;
	return 0;
#else
	char tmp[PATHBUF], *slash;

	if (!p || !*p) return -1;
	if (realpath(p, out)) {
		*exists = 1;
		return 0;
	}
	if (errno != ENOENT) return -1;
	snprintf(tmp, sizeof tmp, "%s", p);
	slash = strrchr(tmp, '/');
	if (slash) {
		*slash = 0;
		if (!realpath(*tmp ? tmp : "/", out)) return -1;
		if (strlen(out) + strlen(slash + 1) + 2 > PATHBUF) return -1;
		if (strcmp(out, "/")) strcat(out, "/");
		strcat(out, slash + 1);
	} else {
		if (!realpath(".", out)) return -1;
		if (strlen(out) + strlen(tmp) + 2 > PATHBUF) return -1;
		strcat(out, "/");
		strcat(out, tmp);
	}
	*exists = 0;
	return 0;
#endif
}

/* 读整个文件进内存。返回 0 成功 */
static int slurp(const char *path, bstr *out, struct stat *st)
{
	int fd = open(path, O_RDONLY | O_BINARY);
	char buf[65536];
	ssize_t r;

	if (fd < 0) return -1;
	bstr_init(out);
	while ((r = read(fd, buf, sizeof buf)) > 0) bstr_addn(out, buf, (size_t)r);
	if (r < 0) {
		close(fd);
		bstr_free(out);
		return -1;
	}
	if (st && fstat(fd, st)) {
		close(fd);
		bstr_free(out);
		return -1;
	}
	close(fd);
	return 0;
}

static void stat_key(const struct stat *st, size_t *size, long *mtime_ns)
{
	*size = (size_t)st->st_size;
#ifdef _WIN32
	*mtime_ns = (long)st->st_mtime;
#else
	*mtime_ns = (long)st->st_mtime * 1000000000L + (long)st->st_mtim.tv_nsec;
#endif
}

/* 同目录 mkstemp → write → fsync → rename */
static int atomic_write(const char *path, const char *data, size_t len, mode_t mode)
{
	char tmpl[PATHBUF];
	int fd;
	size_t off = 0;

	if (strlen(path) + 20 > sizeof tmpl) return -1;
	snprintf(tmpl, sizeof tmpl, "%s.chtui-XXXXXX", path);
	fd = mkstemp(tmpl);
	if (fd < 0) return -1;
	while (off < len) {
		ssize_t w = write(fd, data + off, len - off);

		if (w <= 0) {
			if (errno == EINTR) continue;
			close(fd);
			unlink(tmpl);
			return -1;
		}
		off += (size_t)w;
	}
	if (fsync(fd) || fchmod(fd, mode)) {
		close(fd);
		unlink(tmpl);
		return -1;
	}
	close(fd);
	if (rename(tmpl, path)) {
		unlink(tmpl);
		return -1;
	}
	return 0;
}

/* ---------- 小工具 ---------- */

static char *arg_str(jdoc *d, const char *key)
{
	const jsmntok_t *v = jo_get(d->js, d->t, key);

	if (!v || v->type != JSMN_STRING) return NULL;
	return jt_dup(d->js, v);
}

static long arg_int(jdoc *d, const char *key, long def)
{
	return jt_int(d->js, jo_get(d->js, d->t, key), def);
}

static void fail(tool_res *r, const char *fmt, ...)
{
	va_list ap;
	char buf[2048];

	va_start(ap, fmt);
	vsnprintf(buf, sizeof buf, fmt, ap);
	va_end(ap);
	r->ok = 0;
	r->out = xstrdup(buf);
}

/* ---------- read ---------- */

static int ci_equal(const char *a, const char *b)
{
	unsigned char ca, cb;

	do {
		ca = (unsigned char)*a++;
		cb = (unsigned char)*b++;
		if (ca >= 'A' && ca <= 'Z') ca += 'a' - 'A';
		if (cb >= 'A' && cb <= 'Z') cb += 'a' - 'A';
	} while (ca && ca == cb);
	return ca == cb;
}

/* 按扩展名认图片类型；不是图片返回 NULL */
static const char *image_mime_of(const char *path)
{
	const char *dot = strrchr(path, '.');

	if (!dot) return NULL;
	if (ci_equal(dot, ".png")) return "image/png";
	if (ci_equal(dot, ".jpg") || ci_equal(dot, ".jpeg")) return "image/jpeg";
	if (ci_equal(dot, ".gif")) return "image/gif";
	if (ci_equal(dot, ".webp")) return "image/webp";
	return NULL;
}

static char *b64_encode(const unsigned char *p, size_t n)
{
	static const char tb[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
	char *out = xmalloc(((n + 2) / 3) * 4 + 1);
	char *q = out;
	size_t i = 0;

	while (i + 2 < n) {
		unsigned long v = ((unsigned long)p[i] << 16) | ((unsigned long)p[i + 1] << 8) | p[i + 2];

		*q++ = tb[(v >> 18) & 63];
		*q++ = tb[(v >> 12) & 63];
		*q++ = tb[(v >> 6) & 63];
		*q++ = tb[v & 63];
		i += 3;
	}
	if (i + 1 == n) {
		unsigned long v = (unsigned long)p[i] << 16;

		*q++ = tb[(v >> 18) & 63];
		*q++ = tb[(v >> 12) & 63];
		*q++ = '=';
		*q++ = '=';
	} else if (i + 2 == n) {
		unsigned long v = ((unsigned long)p[i] << 16) | ((unsigned long)p[i + 1] << 8);

		*q++ = tb[(v >> 18) & 63];
		*q++ = tb[(v >> 12) & 63];
		*q++ = tb[(v >> 6) & 63];
		*q++ = '=';
	}
	*q = 0;
	return out;
}

static int tool_read(const cfg *cf, jdoc *d, tool_res *r)
{
	char path[PATHBUF];
	int exists;
	char *p = arg_str(d, "path");
	long offset = arg_int(d, "offset", 0);
	long limit = arg_int(d, "limit", 0);
	bstr data;
	struct stat st, st2;
	size_t size;
	long mtime_ns;
	uint8_t sha[32];
	long i;
	bstr out;
	char errbuf[512];
	const char *mime;

	if (!p) {
		fail(r, "缺少 path 参数");
		return -1;
	}
	if (resolve(p, path, &exists)) {
		fail(r, "路径解析不了：%s", p);
		free(p);
		return -1;
	}
	free(p);
	r->path = xstrdup(path);
	r->inside = sec_inside(cf, path);
	if (!r->inside) r->audit = 1;
	if (!sec_check_path(cf, r->inside, path, errbuf, sizeof errbuf)) {
		fail(r, "%s", errbuf);
		r->guard = xstrdup("denied");
		return -1;
	}
	if (!exists) {
		fail(r, "文件不存在：%s", path);
		return -1;
	}
	if (stat(path, &st)) {
		fail(r, "stat 失败：%s (%s)", path, strerror(errno));
		return -1;
	}
	if (!S_ISREG(st.st_mode)) {
		fail(r, "%s 不是普通文件", path);
		return -1;
	}
	mime = image_mime_of(path);
	if (mime) {
		size_t lim = cf->read_image_max ? cf->read_image_max : 5 * 1024 * 1024;

		if ((size_t)st.st_size > lim) {
			fail(r, "%s 有 %lld 字节，超过图片上限 %zu，不给读", path,
			     (long long)st.st_size, lim);
			return -1;
		}
	} else if ((size_t)st.st_size > cf->read_max) {
		fail(r, "%s 有 %lld 字节，超过读入上限 %zu，不给读（这纯粹是防手滑）", path,
		     (long long)st.st_size, cf->read_max);
		return -1;
	}
	if (slurp(path, &data, &st)) {
		fail(r, "读不了 %s (%s)", path, strerror(errno));
		return -1;
	}
	/* 读前读后 stat 一致，否则可能读到半个文件 */
	if (stat(path, &st2) || st2.st_size != st.st_size ||
	    st2.st_mtime != st.st_mtime
#ifndef _WIN32
	    || st2.st_mtim.tv_nsec != st.st_mtim.tv_nsec
#endif
	) {
		bstr_free(&data);
		fail(r, "读取期间 %s 被改了，重试一次", path);
		return -1;
	}
	if (hash_sha256(data.s ? data.s : "", data.len, sha)) {
		bstr_free(&data);
		fail(r, "哈希算不了（文件过大）");
		return -1;
	}
	stat_key(&st, &size, &mtime_ns);
	guard_put(path, sha, size, mtime_ns);
	r->guard = xstrdup("hash_ok");

	if (mime) {
		/* 图片：编码成 data URL，文本只给一句说明 */
		char *b64 = b64_encode((const unsigned char *)(data.s ? data.s : ""), data.len);
		bstr img;

		bstr_init(&img);
		bstr_adds(&img, "[\"data:");
		bstr_adds(&img, mime);
		bstr_adds(&img, ";base64,");
		bstr_adds(&img, b64);
		bstr_adds(&img, "\"]");
		free(b64);
		r->images = bstr_steal(&img);
		r->out = xasprintf("读了图片 %s（%s，%zu 字节）。图片内容已经随这条工具结果一起发给你了。",
				   path, mime, size);
		r->ok = 1;
		bstr_free(&data);
		return 0;
	}

	/* 按字符偏移切：offset 是 0 起的第几个字符，limit 是取多少个字符 */
	bstr_init(&out);
	{
		size_t cp = 0, pos2 = 0, total_cp = 0, emitted = 0;
		size_t budget = limit > 0 ? cf->read_max : cf->read_slice;
		size_t used = 0;
		long start_cp = offset > 0 ? offset : 0;

		for (i = 0; i < (long)data.len;) {
			uint32_t ch;
			int k = u8_decode(data.s + i, data.len - (size_t)i, &ch);

			if (k <= 0) break;
			total_cp++;
			i += k;
		}
		while (pos2 < data.len && cp < (size_t)start_cp) {
			uint32_t ch;
			int k = u8_decode(data.s + pos2, data.len - pos2, &ch);

			if (k <= 0) break;
			pos2 += (size_t)k;
			cp++;
		}
		while (pos2 < data.len) {
			uint32_t ch;
			int k = u8_decode(data.s + pos2, data.len - pos2, &ch);

			if (k <= 0) break;
			if (limit > 0 && emitted >= (size_t)limit) break;
			if (used + (size_t)k > budget && emitted > 0) break;
			bstr_addn(&out, data.s + pos2, (size_t)k);
			used += (size_t)k;
			pos2 += (size_t)k;
			emitted++;
		}
		if (start_cp == 0 && pos2 >= data.len) {
			char *head = xasprintf("%zu 字符 / %zu 字节：\n", total_cp, size);

			bstr_free(&out);
			bstr_init(&out);
			bstr_adds(&out, head);
			bstr_addn(&out, data.s ? data.s : "", data.len);
			free(head);
		} else if (emitted == 0) {
			char *m = xasprintf("\n--- 共 %zu 字符 / %zu 字节，offset=%ld 已经到末尾或超出",
					    total_cp, size, start_cp);

			bstr_adds(&out, m);
			bstr_adds(&out, "\n");
			free(m);
		} else {
			bstr_addf(&out,
				  "\n--- 共 %zu 字符 / %zu 字节，上面是第 %ld-%ld 个字符，"
				  "接着读用 offset=%ld%s\n",
				  total_cp, size, start_cp, start_cp + (long)emitted - 1,
				  start_cp + (long)emitted, limit > 0 ? " limit=…" : "");
		}
	}
	r->ok = 1;
	r->out = bstr_steal(&out);
	bstr_free(&data);
	return 0;
}

/* ---------- 写之前过守卫 ---------- */

/* 返回 NULL 表示可以写；否则返回拒绝理由（malloc） */
static char *guard_check(const char *path, int exists)
{
	uint8_t have[32], disk[32];
	struct stat st;
	size_t sz;

	if (!exists) return NULL; /* 新建：不需要守卫 */
	if (!guard_lookup(path, have)) return xstrdup("这个文件你还没用 read 读过，先 read 一遍再改");
	if (stat(path, &st)) return xasprintf("stat 失败：%s", strerror(errno));
	if (hash_file(path, disk, &sz)) return xstrdup("重新算哈希失败（文件太大？）");
	if (memcmp(have, disk, 32)) {
		char h1[17], h2[17];

		hash_tohex(have, 8, h1);
		hash_tohex(disk, 8, h2);
		return xasprintf("磁盘上的文件和上次 read 时不一样了（%s → %s），先重新 read", h1, h2);
	}
	return NULL;
}

/* ---------- write ---------- */

static int tool_write(const cfg *cf, jdoc *d, tool_res *r)
{
	char path[PATHBUF];
	int exists;
	char *p = arg_str(d, "path");
	char *content = arg_str(d, "content");
	char *why;
	struct stat st;
	mode_t mode = 0644;
	uint8_t sha[32];
	char errbuf[512];
	if (!p || !content) {
		fail(r, "缺少 path 或 content");
		free(p);
		free(content);
		return -1;
	}
	if (resolve(p, path, &exists)) {
		fail(r, "路径解析不了：%s", p);
		goto out;
	}
	r->path = xstrdup(path);
	r->inside = sec_inside(cf, path);
	if (!r->inside) r->audit = 1;
	if (!sec_check_path(cf, r->inside, path, errbuf, sizeof errbuf)) {
		fail(r, "%s", errbuf);
		r->guard = xstrdup("denied");
		goto out;
	}
	if ((why = guard_check(path, exists))) {
		fail(r, "%s", why);
		free(why);
		r->guard = xstrdup("mismatch");
		goto out;
	}
	r->guard = xstrdup(exists ? "hash_ok" : "new");
	if (exists && !stat(path, &st)) mode = st.st_mode & 0777;
	if (atomic_write(path, content, strlen(content), mode)) {
		fail(r, "写 %s 失败：%s", path, strerror(errno));
		goto out;
	}
	if (hash_sha256(content, strlen(content), sha)) {
		r->ok = 1;
		r->out = xasprintf("写了 %zu 字节到 %s（哈希算不了，守卫未更新）", strlen(content), path);
		goto out;
	}
	if (!stat(path, &st)) {
		size_t sz;
		long mt;

		stat_key(&st, &sz, &mt);
		guard_put(path, sha, sz, mt);
	}
	r->ok = 1;
	r->out = xasprintf("写了 %zu 字节到 %s", strlen(content), path);
out:
	free(p);
	free(content);
	return r->ok ? 0 : -1;
}

/* ---------- edit ---------- */

static int tool_edit(const cfg *cf, jdoc *d, tool_res *r)
{
	char path[PATHBUF];
	int exists;
	char *p = arg_str(d, "path");
	char *old = arg_str(d, "old_text");
	char *neo = arg_str(d, "new_text");
	char *why, *hit, *nxt;
	bstr data, out;
	struct stat st;
	mode_t mode = 0644;
	int cnt = 0;
	size_t in_len = 0;
	uint8_t sha[32];
	char errbuf[512];
	if (!p || !old || !neo) {
		fail(r, "缺少 path / old_text / new_text");
		goto out;
	}
	if (!*old) {
		fail(r, "old_text 是空串，没法定位");
		goto out;
	}
	if (resolve(p, path, &exists)) {
		fail(r, "路径解析不了：%s", p);
		goto out;
	}
	if (!exists) {
		fail(r, "文件不存在：%s", path);
		r->guard = xstrdup("missing");
		goto out;
	}
	r->path = xstrdup(path);
	r->inside = sec_inside(cf, path);
	if (!r->inside) r->audit = 1;
	if (!sec_check_path(cf, r->inside, path, errbuf, sizeof errbuf)) {
		fail(r, "%s", errbuf);
		r->guard = xstrdup("denied");
		goto out;
	}
	if ((why = guard_check(path, 1))) {
		fail(r, "%s", why);
		free(why);
		r->guard = xstrdup("mismatch");
		goto out;
	}
	if (slurp(path, &data, &st)) {
		fail(r, "读不了 %s (%s)", path, strerror(errno));
		goto out;
	}
	mode = st.st_mode & 0777;

	for (hit = strstr(data.s ? data.s : "", old); hit; hit = strstr(hit + 1, old)) {
		if (++cnt > 1) break;
	}
	if (cnt == 0) {
		bstr_free(&data);
		fail(r, "文件里没找到 old_text");
		r->guard = xstrdup("no_match");
		goto out;
	}
	if (cnt > 1) {
		bstr_free(&data);
		fail(r, "old_text 在文件里出现了不止一次，多给点上下文让它唯一");
		r->guard = xstrdup("multi_match");
		goto out;
	}
	hit = strstr(data.s ? data.s : "", old);
	bstr_init(&out);
	bstr_addn(&out, data.s, (size_t)(hit - data.s));
	bstr_adds(&out, neo);
	nxt = hit + strlen(old);
	bstr_adds(&out, nxt);
	in_len = data.len;
	bstr_free(&data);

	if (atomic_write(path, out.s, out.len, mode)) {
		bstr_free(&out);
		fail(r, "写 %s 失败：%s", path, strerror(errno));
		goto out;
	}
	r->guard = xstrdup("hash_ok");
	if (!hash_sha256(out.s, out.len, sha) && !stat(path, &st)) {
		size_t sz;
		long mt;

		stat_key(&st, &sz, &mt);
		guard_put(path, sha, sz, mt);
	}
	r->ok = 1;
	r->out = xasprintf("改了 1 处，%zu 字节 → %zu 字节（%s）", in_len, out.len, path);
	bstr_free(&out);
out:
	free(p);
	free(old);
	free(neo);
	return r->ok ? 0 : -1;
}

/* ---------- shell ---------- */

#ifdef _WIN32

/* 按 MSVCRT 的规则给 argv 转义 */
static void win_quote(bstr *b, const char *s)
{
	size_t i, n = strlen(s), bs = 0, k;

	bstr_addc(b, '"');
	for (i = 0; i < n; i++) {
		char c = s[i];

		if (c == '\\') {
			bs++;
			continue;
		}
		if (c == '"') {
			for (k = 0; k < 2 * bs + 1; k++) bstr_addc(b, '\\');
			bstr_addc(b, '"');
			bs = 0;
			continue;
		}
		for (k = 0; k < bs; k++) bstr_addc(b, '\\');
		bs = 0;
		bstr_addc(b, c);
	}
	for (k = 0; k < 2 * bs; k++) bstr_addc(b, '\\');
	bstr_addc(b, '"');
}

static int tool_shell(const cfg *cf, jdoc *d, tool_res *r)
{
	char *cmd = arg_str(d, "command");
	char *full, *cmdline, *why;
	const char *bin, *base;
	SECURITY_ATTRIBUTES sa;
	HANDLE pr = NULL, pw = NULL, nulh = INVALID_HANDLE_VALUE;
	STARTUPINFOA si;
	PROCESS_INFORMATION pi;
	DWORD ec = 0, w;
	long long t0, deadline;
	int is_cmd, killed = 0, interrupted = 0, done = 0;
	bstr out;

	if (!cmd) {
		fail(r, "缺少 command 参数");
		return -1;
	}
	if ((why = sec_shell_check(cf, cmd)) != NULL) {
		fail(r, "%s", why);
		free(why);
		r->guard = xstrdup("denied");
		r->audit = 1;
		free(cmd);
		return -1;
	}
	full = xasprintf("%s%s", cf->shell_prefix ? cf->shell_prefix : "", cmd);
	free(cmd);
	bin = (cf->shell_bin && *cf->shell_bin) ? cf->shell_bin : "cmd.exe";
	{
		FILE *tf = fopen(bin, "rb");

		if (tf) fclose(tf);
		else if (strchr(bin, '/') || strchr(bin, '\\')) bin = "cmd.exe";
	}
	base = strrchr(bin, '/');
	if (!base) base = strrchr(bin, '\\');
	base = base ? base + 1 : bin;
	is_cmd = ci_equal(base, "cmd") || ci_equal(base, "cmd.exe");
	if (is_cmd) {
		cmdline = xasprintf("\"%s\" /d /s /c \"%s\"", bin, full);
	} else {
		bstr cb;

		bstr_init(&cb);
		win_quote(&cb, bin);
		bstr_adds(&cb, " -c ");
		win_quote(&cb, full);
		cmdline = bstr_steal(&cb);
	}

	memset(&sa, 0, sizeof sa);
	sa.nLength = sizeof sa;
	sa.bInheritHandle = TRUE;
	if (!CreatePipe(&pr, &pw, &sa, 0)) {
		fail(r, "CreatePipe 失败：%lu", (unsigned long)GetLastError());
		goto fail;
	}
	SetHandleInformation(pr, HANDLE_FLAG_INHERIT, 0);
	nulh = CreateFileA("NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
			   OPEN_EXISTING, 0, NULL);
	memset(&si, 0, sizeof si);
	si.cb = sizeof si;
	si.dwFlags = STARTF_USESTDHANDLES;
	si.hStdInput = nulh;
	si.hStdOutput = pw;
	si.hStdError = pw;
	memset(&pi, 0, sizeof pi);
	if (!CreateProcessA(NULL, cmdline, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi)) {
		fail(r, "CreateProcess 失败：%lu", (unsigned long)GetLastError());
		CloseHandle(pw);
		pw = NULL;
		if (nulh != INVALID_HANDLE_VALUE) CloseHandle(nulh);
		goto fail;
	}
	CloseHandle(pw);
	pw = NULL;
	if (nulh != INVALID_HANDLE_VALUE) CloseHandle(nulh);
	CloseHandle(pi.hThread);
	sig_child(pi.hProcess);

	bstr_init(&out);
	t0 = chtui_now_ms();
	deadline = t0 + (long long)cf->shell_timeout * 1000;
	while (!done) {
		for (;;) {
			DWORD avail = 0, got = 0;
			char buf[8192];

			if (!PeekNamedPipe(pr, NULL, 0, NULL, &avail, NULL)) {
				done = 1;
				break;
			}
			if (!avail) break;
			if (!ReadFile(pr, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &got,
				      NULL) ||
			    !got) {
				done = 1;
				break;
			}
			if (out.len < cf->shell_max_out) {
				size_t room = cf->shell_max_out - out.len;

				bstr_addn(&out, buf, (size_t)got < room ? (size_t)got : room);
			}
		}
		if (done) break;
		w = WaitForSingleObject(pi.hProcess, 15);
		if (w == WAIT_OBJECT_0) {
			done = 1;
			break;
		}
		if (sig_hit()) interrupted = 1;
		if (chtui_now_ms() >= deadline) {
			if (!killed) {
				TerminateProcess(pi.hProcess, 1);
				killed = 1;
			}
			if (WaitForSingleObject(pi.hProcess, 2000) == WAIT_OBJECT_0) {
				done = 1;
				break;
			}
		}
	}
	/* 进程收尾后管道里可能还剩一点，读完 */
	for (;;) {
		DWORD avail = 0, got = 0;
		char buf[8192];

		if (!PeekNamedPipe(pr, NULL, 0, NULL, &avail, NULL) || !avail) break;
		if (!ReadFile(pr, buf, avail < sizeof buf ? avail : (DWORD)sizeof buf, &got, NULL) ||
		    !got)
			break;
		if (out.len < cf->shell_max_out) {
			size_t room = cf->shell_max_out - out.len;

			bstr_addn(&out, buf, (size_t)got < room ? (size_t)got : room);
		}
	}
	CloseHandle(pr);
	sig_child(0);
	GetExitCodeProcess(pi.hProcess, &ec);
	CloseHandle(pi.hProcess);
	free(full);
	free(cmdline);

	r->guard = xstrdup("-");
	r->ok = 1;
	{
		int code = killed ? 143 : (interrupted ? 130 : (int)ec);
		bstr o;

		bstr_init(&o);
		bstr_addn(&o, out.s ? out.s : "", out.len);
		if (out.len >= cf->shell_max_out)
			bstr_addf(&o, "\n--- 输出被截断（上限 %zu 字节）", cf->shell_max_out);
		if (killed) bstr_addf(&o, "\n--- 超时 %d 秒，已终止", cf->shell_timeout);
		bstr_addf(&o, "\n[退出码 %d]", code);
		r->out = bstr_steal(&o);
		r->note = xasprintf("退出码 %d%s", code, killed ? " 超时" : (interrupted ? " 中断" : ""));
	}
	bstr_free(&out);
	return 0;

fail:
	free(full);
	free(cmdline);
	return -1;
}

#else

static int tool_shell(const cfg *cf, jdoc *d, tool_res *r)
{
	char *cmd = arg_str(d, "command");
	char *full;
	int pfd[2], status = 0, killed = 0;
	pid_t pid;
	bstr out;
	struct timespec t0, now;
	long long deadline_ms;

	if (!cmd) {
		fail(r, "缺少 command 参数");
		return -1;
	}
	if ((full = sec_shell_check(cf, cmd)) != NULL) {
		fail(r, "%s", full);
		free(full);
		r->guard = xstrdup("denied");
		r->audit = 1; /* 被黑名单挡下：记一笔 */
		free(cmd);
		return -1;
	}
	/* 前缀只在这里拼，永远不进上下文 */
	full = xasprintf("%s%s", cf->shell_prefix ? cf->shell_prefix : "", cmd);
	free(cmd);

	if (pipe(pfd)) {
		fail(r, "pipe 失败：%s", strerror(errno));
		free(full);
		return -1;
	}
	pid = fork();
	if (pid < 0) {
		fail(r, "fork 失败：%s", strerror(errno));
		close(pfd[0]);
		close(pfd[1]);
		free(full);
		return -1;
	}
	if (pid == 0) {
		char *argv[4];
		const char *bin = (cf->shell_bin && *cf->shell_bin) ? cf->shell_bin : "sh";

		dup2(pfd[1], 1);
		dup2(pfd[1], 2);
		close(pfd[0]);
		close(pfd[1]);
		argv[0] = (char *)bin;
		argv[1] = "-c";
		argv[2] = full;
		argv[3] = NULL;
		if (strchr(bin, '/'))
			execv(bin, argv);
		else
			execvp(bin, argv);
		_exit(127);
	}
	close(pfd[1]);
	sig_child(pid);
	bstr_init(&out);
	clock_gettime(CLOCK_MONOTONIC, &t0);
	deadline_ms = (long long)cf->shell_timeout * 1000;
	{
		int done = 0;

		while (!done) {
			struct pollfd pf = {.fd = pfd[0], .events = POLLIN};
			long long spent, left;
			int pr;

			clock_gettime(CLOCK_MONOTONIC, &now);
			spent = (now.tv_sec - t0.tv_sec) * 1000LL + (now.tv_nsec - t0.tv_nsec) / 1000000LL;
			left = deadline_ms - spent;
			if (left <= 0) {
				if (!killed) {
					kill(pid, SIGTERM);
					killed = 1;
				}
				if (waitpid(pid, &status, WNOHANG) == pid) {
					done = 1;
					break;
				}
				if (spent - deadline_ms > 2000) {
					kill(pid, SIGKILL);
					waitpid(pid, &status, 0);
					done = 1;
					break;
				}
				usleep(20000);
				continue;
			}
			pr = poll(&pf, 1, left > 200 ? 200 : (int)left);
			if (pr > 0 && (pf.revents & (POLLIN | POLLHUP))) {
				char buf[8192];
				ssize_t n = read(pfd[0], buf, sizeof buf);

				if (n > 0) {
					if (out.len < cf->shell_max_out) {
						size_t room = cf->shell_max_out - out.len;

						bstr_addn(&out, buf, (size_t)n < room ? (size_t)n : room);
					}
				} else if (n == 0) {
					done = 1; /* EOF：子进程关了管道 */
				} else if (errno != EINTR) {
					done = 1;
				}
			} else if (pr < 0 && errno != EINTR) {
				done = 1;
			}
		}
	}
	close(pfd[0]);
	sig_child(0);
	if (!killed) waitpid(pid, &status, 0);
	free(full);

	r->guard = xstrdup("-");
	r->ok = 1;
	{
		bstr o;
		int code = WIFEXITED(status) ? WEXITSTATUS(status) : (WIFSIGNALED(status) ? 128 + WTERMSIG(status) : -1);

		bstr_init(&o);
		bstr_addn(&o, out.s ? out.s : "", out.len);
		if (out.len >= cf->shell_max_out)
			bstr_addf(&o, "\n--- 输出被截断（上限 %zu 字节）", cf->shell_max_out);
		if (killed) bstr_addf(&o, "\n--- 超时 %d 秒，已终止", cf->shell_timeout);
		bstr_addf(&o, "\n[退出码 %d]", code);
		r->out = bstr_steal(&o);
		r->note = xasprintf("退出码 %d%s", code, killed ? " 超时" : "");
	}
	bstr_free(&out);
	return 0;
}
#endif

/* ---------- 分发 ---------- */

int tool_run(const cfg *cf, const char *name, const char *args, tool_res *r)
{
	jdoc d;
	int rc;
	long t0, ms;

	memset(r, 0, sizeof *r);
	r->inside = 1;
	t0 = chtui_now_ms();
	if (!args) args = "{}";
	if (jdoc_parse(&d, args, strlen(args))) {
		fail(r, "工具参数不是合法 JSON：%s", args);
		return -1;
	}
	if (!strcmp(name, "read"))
		rc = tool_read(cf, &d, r);
	else if (!strcmp(name, "write"))
		rc = tool_write(cf, &d, r);
	else if (!strcmp(name, "edit"))
		rc = tool_edit(cf, &d, r);
	else if (!strcmp(name, "shell"))
		rc = tool_shell(cf, &d, r);
	else {
		fail(r, "没有这个工具：%s（只有 read / write / edit / shell）", name);
		rc = -1;
	}
	if (!r->note && r->out) {
		/* 摘要取第一行，别太长 */
		char *nl = strchr(r->out, '\n');

		r->note = nl ? xstrndup(r->out, (size_t)(nl - r->out)) : xstrdup(r->out);
		if (strlen(r->note) > 100) {
			size_t n = 100;

			/* 收在字符边界上，别把 UTF-8 劈开 */
			while (n > 0 && ((unsigned char)r->note[n] & 0xC0) == 0x80) n--;
			r->note[n] = 0;
		}
	}
	jdoc_free(&d);
	ms = chtui_now_ms() - t0;
	sec_audit(cf, name, args, r->path, r->inside, r->audit, r->ok, r->guard, ms);
	return rc;
}

void tool_res_free(tool_res *r)
{
	free(r->out);
	free(r->note);
	free(r->guard);
	free(r->path);
	free(r->images);
	memset(r, 0, sizeof *r);
}
/* ---------- 给模型看的工具说明 ---------- */

static const struct {
	const char *name, *desc, *params;
} k_specs[] = {
	{"read",
	 "读一个文本文件（返回内容 + 总字符数/字节数；文件超过读入上限会被拒绝）；"
	 "也能读图片（.png/.jpg/.jpeg/.gif/.webp）：图片会作为图像内容发给你，"
	 "需要当前模型支持看图。"
	 "改文件之前必须先 read 一遍（守卫要求）。",
	 "{\"type\":\"object\",\"properties\":{"
	 "\"path\":{\"type\":\"string\",\"description\":\"绝对路径\"},"
	 "\"offset\":{\"type\":\"integer\",\"description\":"
	 "\"从文件开头算的第几个字符，0 起；不填从头\"},"
	 "\"limit\":{\"type\":\"integer\",\"description\":"
	 "\"读多少个字符；不填读到字节预算为止\"}},"
	 "\"required\":[\"path\"]}"},
	{"write",
	 "整份覆盖写文件。目标已存在时，必须先用 read 读过且文件没被别人改过，否则会被拒绝。",
	 "{\"type\":\"object\",\"properties\":{"
	 "\"path\":{\"type\":\"string\"},\"content\":{\"type\":\"string\"}},"
	 "\"required\":[\"path\",\"content\"]}"},
	{"edit",
	 "把文件里的一段文本换掉。old_text 必须在文件中恰好出现一次；"
	 "出现多次就多带点上下文。",
	 "{\"type\":\"object\",\"properties\":{"
	 "\"path\":{\"type\":\"string\"},\"old_text\":{\"type\":\"string\"},"
	 "\"new_text\":{\"type\":\"string\"}},"
	 "\"required\":[\"path\",\"old_text\",\"new_text\"]}"},
	{"shell",
	 "跑一条 shell 命令，返回 stdout+stderr 合并结果和退出码。有超时和输出长度上限。",
	 "{\"type\":\"object\",\"properties\":{"
	 "\"command\":{\"type\":\"string\"}},\"required\":[\"command\"]}"},
};

/* 一份工具说明：内置的或者从 schema_file 读来的 */
typedef struct {
	char *name, *desc, *params; /* params 是原始 JSON 文本 */
	char *raw;                  /* schema_file 里的整个 function 对象（含 type 之类多余键） */
} tspec;

static void tspec_free(tspec *v, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		free(v[i].name);
		free(v[i].desc);
		free(v[i].params);
	}
}

/* 从 JSON 数组里抠出 name/description/parameters，认 openai 形状也认裸的 */
static int read_schema_file(const char *path, tspec *out, int max)
{
	char *text = NULL;
	jdoc d;
	int i, n = 0;
	const jsmntok_t *arr, *v;

	{
		FILE *f = fopen(path, "rb");

		if (!f) return -1;
		bstr b;

		bstr_init(&b);
		{
			char buf[4096];
			size_t r;

			while ((r = fread(buf, 1, sizeof buf, f)) > 0) bstr_addn(&b, buf, r);
		}
		fclose(f);
		text = bstr_steal(&b);
	}
	if (jdoc_parse(&d, text, strlen(text)) || d.t->type != JSMN_ARRAY) {
		free(text);
		return -1;
	}
	arr = d.t;
	for (i = 0; i < ja_len(arr) && n < max; i++) {
		const jsmntok_t *e = ja_get(arr, i);
		const jsmntok_t *fn = jo_get(d.js, e, "function");

		/* openai: {"type":"function","function":{...}}；裸的: {"name":...} */
		if (!fn) fn = e;
		v = jo_get(d.js, fn, "name");
		if (!v || v->type != JSMN_STRING) continue;
		out[n].name = jt_dup(d.js, v);
		v = jo_get(d.js, fn, "description");
		out[n].desc = (v && v->type == JSMN_STRING) ? jt_dup(d.js, v) : xstrdup("");
		v = jo_get(d.js, fn, "parameters");
		if (!v) v = jo_get(d.js, fn, "input_schema");
		out[n].params = v ? xstrndup(d.js + v->start, (size_t)(v->end - v->start))
				  : xstrdup("{\"type\":\"object\",\"properties\":{}}");
		n++;
	}
	jdoc_free(&d);
	free(text);
	return n;
}

/* 装一份说明：优先 schema_file，读不到就内置 */
static int load_specs(const cfg *cf, tspec *out, int max)
{
	int n = 0, i, j;

	if (cf->schema_file && *cf->schema_file) {
		char *p = chtui_path_abs(cf->schema_file)
				  ? xstrdup(cf->schema_file)
				  : xasprintf("%s/%s", cf->bindir ? cf->bindir : ".", cf->schema_file);

		n = read_schema_file(p, out, max);
		free(p);
		if (n < 0) n = 0;
		/* schema_file 里写了的就照它来；cf->tools 的顺序也照它 */
		return n;
	}
	for (i = 0; i < cf->ntools && n < max; i++) {
		for (j = 0; j < (int)(sizeof k_specs / sizeof k_specs[0]); j++) {
			if (strcmp(cf->tools[i], k_specs[j].name)) continue;
			out[n].name = xstrdup(k_specs[j].name);
			out[n].desc = xstrdup(k_specs[j].desc);
			out[n].params = xstrdup(k_specs[j].params);
			n++;
			break;
		}
	}
	return n;
}

static void emit_specs(bstr *b, tspec *v, int n, int prov)
{
	int i;

	if (prov == 1) bstr_addc(b, '[');
	else if (prov == 2) bstr_adds(b, "[{\"functionDeclarations\":[");
	else bstr_addc(b, '[');

	for (i = 0; i < n; i++) {
		if (i) bstr_addc(b, ',');
		if (prov == 1) {
			bstr_adds(b, "{\"name\":");
			jw_str(b, v[i].name);
			bstr_adds(b, ",\"description\":");
			jw_str(b, v[i].desc);
			bstr_adds(b, ",\"input_schema\":");
			bstr_adds(b, v[i].params);
			bstr_addc(b, '}');
		} else if (prov == 2) {
			bstr_adds(b, "{\"name\":");
			jw_str(b, v[i].name);
			bstr_adds(b, ",\"description\":");
			jw_str(b, v[i].desc);
			bstr_adds(b, ",\"parameters\":");
			bstr_adds(b, v[i].params);
			bstr_addc(b, '}');
		} else {
			bstr_adds(b, "{\"type\":\"function\",\"function\":{\"name\":");
			jw_str(b, v[i].name);
			bstr_adds(b, ",\"description\":");
			jw_str(b, v[i].desc);
			bstr_adds(b, ",\"parameters\":");
			bstr_adds(b, v[i].params);
			bstr_adds(b, "}}");
		}
	}
	if (prov == 2) bstr_adds(b, "]}]");
	else bstr_addc(b, ']');
}

void tool_schema(bstr *b, const cfg *cf, int prov)
{
	tspec v[CFG_MAX_TOOLS];
	int n;

	memset(v, 0, sizeof v);
	n = load_specs(cf, v, CFG_MAX_TOOLS);
	emit_specs(b, v, n, prov);
	tspec_free(v, n);
}

/* --sysprompt 用：内置/覆盖后的工具提示词，openai 形状，可直接当 schema_file */
char *tool_schema_pretty(const cfg *cf)
{
	tspec v[CFG_MAX_TOOLS];
	bstr b;
	int i, n;

	memset(v, 0, sizeof v);
	n = load_specs(cf, v, CFG_MAX_TOOLS);
	bstr_init(&b);
	bstr_adds(&b, "[\n");
	for (i = 0; i < n; i++) {
		if (i) bstr_adds(&b, ",\n");
		bstr_adds(&b, "  {\"type\":\"function\",\"function\":{\"name\":");
		jw_str(&b, v[i].name);
		bstr_adds(&b, ",\n   \"description\":");
		jw_str(&b, v[i].desc);
		bstr_adds(&b, ",\n   \"parameters\":");
		bstr_adds(&b, v[i].params);
		bstr_adds(&b, "}}");
	}
	bstr_adds(&b, "\n]\n");
	tspec_free(v, n);
	return bstr_steal(&b);
}
