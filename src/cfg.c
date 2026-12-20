#include "cfg.h"

#include <errno.h>
#include <unistd.h>

#include "json.h"
#include "util.h"

static const char k_default[] =
	"{\n"
	"  \"api\": {\n"
	"    \"provider\": \"openai\",\n"
	"    \"url\": \"https://developer.amd.com.cn/radeon/api/v1/chat/completions\",\n"
	"    \"model\": \"MiniCPM5-2B\",\n"
	"    \"key\": \"\",\n"
	"    \"key_env\": \"CHTUI_API_KEY\",\n"
	"    \"stream\": true,\n"
	"    \"timeout\": 300,\n"
	"    \"max_tokens\": 4096,\n"
	"    \"headers\": [],\n"
	"    \"params\": { \"temperature\": 0.7, \"max_tokens\": 4096 }\n"
	"  },\n"
	"  \"prompt\": { \"system\": \"\", \"system_file\": \"\", \"system_dir\": \"mem\",\n"
	"               \"override\": \"\", \"override_file\": \"\" },\n"
	"  \"shell\": {\n"
	"    \"bin\": \"/data/data/com.termux/files/usr/bin/bash\",\n"
	"    \"prefix\": \"\",\n"
	"    \"timeout\": 60,\n"
	"    \"max_output_bytes\": 32768\n"
	"  },\n"
	"  \"tools\": {\n"
	"    \"enabled\": [\"read\", \"write\", \"edit\", \"shell\"],\n"
	"    \"max_rounds\": 25,\n"
	"    \"read_slice_bytes\": 65536,\n"
	"    \"read_max_bytes\": 4194304,\n"
	"    \"schema_file\": \"\"\n"
	"  },\n"
	"  \"context\": { \"compact_at\": 0.6, \"keep_recent_tokens\": 8000,\n"
	"                 \"summary_model\": \"\", \"ctx_limit\": 131072 },\n"
	"  \"session\": { \"dir\": \"sessions\" },\n"
	"  \"security\": {\n"
	"    \"sandbox_roots\": [],\n"
	"    \"outside_policy\": \"ask\",\n"
	"    \"audit\": \"audit.jsonl\",\n"
	"    \"audit_inside_roots\": false,\n"
	"    \"deny_patterns\": [\"rm -rf /\", \"mkfs\", \"dd of=/dev/block\", \":(){:|:&};:\"]\n"
	"  },\n"
	"  \"ui\": { \"show_reasoning\": true, \"throttle_ms\": 30 }\n"
	"}\n";

static char *path_dir(const char *p)
{
	const char *s = strrchr(p, '/');

	if (!s) return xstrdup(".");
	if (s == p) return xstrdup("/");
	return xstrndup(p, (size_t)(s - p));
}

char *cfg_bindir(void)
{
	char buf[4096];
	ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);

	if (n > 0) {
		buf[n] = 0;
		return path_dir(buf);
	}
	return xstrdup(getcwd(buf, sizeof buf) ? buf : ".");
}

/* ---- 取值小工具 ---- */

static const jsmntok_t *sub(const jdoc *d, const jsmntok_t *o, const char *k)
{
	const jsmntok_t *v = jo_get(d->js, o, k);

	return (v && v->type == JSMN_OBJECT) ? v : NULL;
}

static const jsmntok_t *arr(const jdoc *d, const jsmntok_t *o, const char *k)
{
	const jsmntok_t *v = jo_get(d->js, o, k);

	return (v && v->type == JSMN_ARRAY) ? v : NULL;
}

static char *g_s(const jdoc *d, const jsmntok_t *o, const char *k, const char *def)
{
	const jsmntok_t *v = jo_get(d->js, o, k);

	if (!v) return def ? xstrdup(def) : NULL;
	if (v->type == JSMN_STRING) return jt_dup(d->js, v);
	if (v->type == JSMN_PRIMITIVE) return xstrndup(d->js + v->start, (size_t)(v->end - v->start));
	return def ? xstrdup(def) : NULL;
}

static long g_i(const jdoc *d, const jsmntok_t *o, const char *k, long def)
{
	return jt_int(d->js, jo_get(d->js, o, k), def);
}

static int g_b(const jdoc *d, const jsmntok_t *o, const char *k, int def)
{
	return jt_bool(d->js, jo_get(d->js, o, k), def);
}

static double g_d(const jdoc *d, const jsmntok_t *o, const char *k, double def)
{
	return jt_num(d->js, jo_get(d->js, o, k), def);
}

static void g_list(const jdoc *d, const jsmntok_t *a, char **dst, int max, int *n)
{
	int i, len = ja_len(a);

	*n = 0;
	if (!a) return;
	for (i = 0; i < len && *n < max; i++) {
		const jsmntok_t *v = ja_get(a, i);

		if (v && v->type == JSMN_STRING) dst[(*n)++] = jt_dup(d->js, v);
	}
}

static char *read_file_all(const char *path)
{
	FILE *f = fopen(path, "rb");
	bstr b;
	char buf[8192];
	size_t n;

	if (!f) return NULL;
	bstr_init(&b);
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) bstr_addn(&b, buf, n);
	if (ferror(f)) {
		fclose(f);
		bstr_free(&b);
		return NULL;
	}
	fclose(f);
	if (!b.s) return xstrdup("");
	return bstr_steal(&b);
}

static int write_default(const char *path)
{
	FILE *f = fopen(path, "wb");
	size_t n = strlen(k_default);

	if (!f) return -1;
	if (fwrite(k_default, 1, n, f) != n) {
		fclose(f);
		return -1;
	}
	return fclose(f);
}

int cfg_load(cfg *c, const char *bindir)
{
	jdoc d;
	const jsmntok_t *root, *api, *prompt, *sh, *tools, *ctx, *sess, *sec, *ui;
	char *txt;

	memset(c, 0, sizeof *c);
	c->bindir = xstrdup(bindir);
	c->path = xasprintf("%s/config.json", bindir);

	txt = read_file_all(c->path);
	if (!txt) {
		if (write_default(c->path)) {
			fprintf(stderr, "chtui: 无法创建 %s：%s\n", c->path, strerror(errno));
			return -1;
		}
		fprintf(stderr, "chtui: 已生成默认配置 %s\n", c->path);
		txt = read_file_all(c->path);
		if (!txt) return -1;
	}
	if (jdoc_parse(&d, txt, strlen(txt))) {
		fprintf(stderr, "chtui: %s 不是合法 JSON\n", c->path);
		free(txt);
		return -1;
	}
	free(txt);
	root = d.t;
	if (root->type != JSMN_OBJECT) {
		fprintf(stderr, "chtui: 配置根节点必须是对象\n");
		jdoc_free(&d);
		return -1;
	}

	api = sub(&d, root, "api");
	prompt = sub(&d, root, "prompt");
	sh = sub(&d, root, "shell");
	tools = sub(&d, root, "tools");
	ctx = sub(&d, root, "context");
	sess = sub(&d, root, "session");
	sec = sub(&d, root, "security");
	ui = sub(&d, root, "ui");

	c->provider = g_s(&d, api, "provider", "openai");
	c->url = g_s(&d, api, "url", "");
	c->model = g_s(&d, api, "model", "MiniCPM5-2B");
	c->key = g_s(&d, api, "key", "");
	c->key_env = g_s(&d, api, "key_env", "CHTUI_API_KEY");
	c->stream = g_b(&d, api, "stream", 1);
	c->timeout = (int)g_i(&d, api, "timeout", 300);
	c->max_tokens = (int)g_i(&d, api, "max_tokens", 4096);
	g_list(&d, arr(&d, api, "headers"), c->headers, CFG_MAX_HEADERS, &c->nheaders);
	{
		const jsmntok_t *p = jo_get(d.js, api, "params");

		if (p && p->type == JSMN_OBJECT && p->end > p->start + 2)
			c->params = xstrndup(d.js + p->start + 1, (size_t)(p->end - p->start - 2));
		else
			c->params = xstrdup("");
	}

	c->system = g_s(&d, prompt, "system", "");
	c->system_file = g_s(&d, prompt, "system_file", "");
	c->system_dir = g_s(&d, prompt, "system_dir", "");
	c->sys_override = g_s(&d, prompt, "override", "");
	c->sys_override_file = g_s(&d, prompt, "override_file", "");

	c->shell_bin = g_s(&d, sh, "bin", "/bin/sh");
	c->shell_prefix = g_s(&d, sh, "prefix", "");
	c->shell_timeout = (int)g_i(&d, sh, "timeout", 60);
	c->shell_max_out = (size_t)g_i(&d, sh, "max_output_bytes", 32768);

	g_list(&d, arr(&d, tools, "enabled"), c->tools, CFG_MAX_TOOLS, &c->ntools);
	c->max_rounds = (int)g_i(&d, tools, "max_rounds", 25);
	c->read_slice = (size_t)g_i(&d, tools, "read_slice_bytes", 65536);
	c->read_max = (size_t)g_i(&d, tools, "read_max_bytes", 4194304);
	c->schema_file = g_s(&d, tools, "schema_file", "");

	c->compact_at = g_d(&d, ctx, "compact_at", 0.6);
	c->keep_recent_tokens = (int)g_i(&d, ctx, "keep_recent_tokens", 8000);
	c->summary_model = g_s(&d, ctx, "summary_model", "");
	c->ctx_limit = (int)g_i(&d, ctx, "ctx_limit", 131072);

	c->session_dir = g_s(&d, sess, "dir", "sessions");

	g_list(&d, arr(&d, sec, "sandbox_roots"), c->roots, CFG_MAX_ROOTS, &c->nroots);
	c->outside_policy = g_s(&d, sec, "outside_policy", "ask");
	c->audit = g_s(&d, sec, "audit", "audit.jsonl");
	c->audit_inside = g_b(&d, sec, "audit_inside_roots", 0);
	g_list(&d, arr(&d, sec, "deny_patterns"), c->deny, CFG_MAX_DENY, &c->ndeny);

	c->show_reasoning = g_b(&d, ui, "show_reasoning", 1);
	c->throttle_ms = (int)g_i(&d, ui, "throttle_ms", 30);

	jdoc_free(&d);
	return 0;
}

static int is_prov(const cfg *c, const char *name)
{
	return c->provider && !strcmp(c->provider, name);
}

char *cfg_url(const cfg *c)
{
	if (c->url && *c->url) return xstrdup(c->url);
	if (is_prov(c, "anthropic")) return xstrdup("https://api.anthropic.com/v1/messages");
	if (is_prov(c, "gemini")) {
		const char *m = (c->model && *c->model) ? c->model : "gemini-2.0-flash";

		return xasprintf("https://generativelanguage.googleapis.com/v1beta/models/%s:%s?alt=sse",
				 m, c->stream ? "streamGenerateContent" : "generateContent");
	}
	return xstrdup("");
}

const char *cfg_apikey(const cfg *c)
{
	const char *k;

	if (c->key && *c->key) return c->key;
	if (c->key_env && *c->key_env) {
		k = getenv(c->key_env);
		if (k && *k) return k;
	}
	return NULL;
}

void cfg_free(cfg *c)
{
	int i;

	free(c->url);
	free(c->model);
	free(c->key);
	free(c->key_env);
	for (i = 0; i < c->nheaders; i++) free(c->headers[i]);
	free(c->params);
	free(c->system);
	free(c->system_file);
	free(c->system_dir);
	free(c->sys_override);
	free(c->sys_override_file);
	free(c->shell_bin);
	free(c->shell_prefix);
	for (i = 0; i < c->ntools; i++) free(c->tools[i]);
	free(c->summary_model);
	free(c->session_dir);
	for (i = 0; i < c->nroots; i++) free(c->roots[i]);
	free(c->outside_policy);
	free(c->audit);
	for (int i = 0; i < c->ndeny; i++) free(c->deny[i]);
	free(c->bindir);
	free(c->path);
	memset(c, 0, sizeof *c);
}