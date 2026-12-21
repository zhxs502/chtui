#include "cfg.h"

#include <errno.h>
#include <unistd.h>

#include "compat.h"
#include "json.h"
#include "util.h"

static const char k_default[] =
	"{\n"
	"  \"providers\": [\n"
	"    {\n"
	"      \"name\": \"amd\",\n"
	"      \"type\": \"openai\",\n"
	"      \"url\": \"https://developer.amd.com.cn/radeon/api/v1/chat/completions\",\n"
	"      \"key\": \"\",\n"
	"      \"key_env\": \"CHTUI_API_KEY\",\n"
	"      \"stream\": true,\n"
	"      \"timeout\": 300,\n"
	"      \"max_tokens\": 4096,\n"
	"      \"headers\": [],\n"
	"      \"params\": { \"temperature\": 0.7, \"max_tokens\": 4096 },\n"
	"      \"models\": [\"MiniCPM5-2B\"]\n"
	"    },\n"
	"    {\n"
	"      \"name\": \"deepseek\",\n"
	"      \"type\": \"openai\",\n"
	"      \"url\": \"https://api.deepseek.com/v1/chat/completions\",\n"
	"      \"key_env\": \"DEEPSEEK_API_KEY\",\n"
	"      \"models\": [\"deepseek-chat\", \"deepseek-reasoner\"]\n"
	"    },\n"
	"    {\n"
	"      \"name\": \"anthropic\",\n"
	"      \"type\": \"anthropic\",\n"
	"      \"key_env\": \"ANTHROPIC_API_KEY\",\n"
	"      \"models\": [\"claude-sonnet-4-5\", \"claude-haiku-4-5\"]\n"
	"    },\n"
	"    {\n"
	"      \"name\": \"gemini\",\n"
	"      \"type\": \"gemini\",\n"
	"      \"key_env\": \"GEMINI_API_KEY\",\n"
	"      \"models\": [\"gemini-2.5-pro\", \"gemini-2.5-flash\"]\n"
	"    }\n"
	"  ],\n"
	"  \"active\": { \"provider\": \"amd\", \"model\": \"MiniCPM5-2B\", \"thinking\": \"auto\" },\n"
	"  \"prompt\": { \"system\": \"\", \"system_file\": \"\", \"system_dir\": \"mem\",\n"
	"               \"override\": \"\", \"override_file\": \"\" },\n"
	"  \"shell\": {\n"
#ifdef _WIN32
	"    \"bin\": \"cmd.exe\",\n"
#else
	"    \"bin\": \"/bin/sh\",\n"
#endif
	"    \"prefix\": \"\",\n"
	"    \"timeout\": 60,\n"
	"    \"max_output_bytes\": 32768\n"
	"  },\n"
	"  \"tools\": {\n"
	"    \"enabled\": [\"read\", \"write\", \"edit\", \"shell\"],\n"
	"    \"max_rounds\": 25,\n"
	"    \"read_slice_bytes\": 65536,\n"
	"    \"read_max_bytes\": 4194304,\n"
	"    \"read_image_max_bytes\": 5242880,\n"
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

/* 把 a 里的字符串全拷出来，替换 *dst 的旧内容 */
static void set_str_list(const jdoc *d, const jsmntok_t *a, char ***dst, int *n, int max)
{
	int i, len = ja_len(a), k = 0;
	char **v = NULL;

	if (!a || a->type != JSMN_ARRAY) return;
	if (len > max) len = max;
	v = xmalloc((size_t)(len ? len : 1) * sizeof *v);
	for (i = 0; i < len; i++) {
		const jsmntok_t *e = ja_get(a, i);

		if (e && e->type == JSMN_STRING) v[k++] = jt_dup(d->js, e);
	}
	for (i = 0; i < *n; i++) free((*dst)[i]);
	free(*dst);
	*dst = v;
	*n = k;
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

/* ---- 供应商 ---- */

static void provider_free(provider *p)
{
	int i;

	free(p->name);
	free(p->type);
	free(p->url);
	free(p->models_url);
	free(p->key);
	free(p->key_env);
	free(p->params);
	for (i = 0; i < p->nheaders; i++) free(p->headers[i]);
	for (i = 0; i < p->nmodels; i++) free(p->models[i]);
	free(p->models);
	memset(p, 0, sizeof *p);
}

static void parse_provider(const jdoc *d, const jsmntok_t *o, provider *p, int idx)
{
	const jsmntok_t *a;
	char *nm;

	memset(p, 0, sizeof *p);
	nm = g_s(d, o, "name", NULL);
	if (nm && *nm) {
		p->name = nm;
	} else {
		free(nm);
		p->name = xasprintf("provider%d", idx);
	}
	p->type = g_s(d, o, "type", "openai");
	p->url = g_s(d, o, "url", "");
	p->models_url = g_s(d, o, "models_url", "");
	p->key = g_s(d, o, "key", "");
	p->key_env = g_s(d, o, "key_env", "");
	p->params = g_s(d, o, "params", "");
	if (!p->params) p->params = xstrdup("");
	p->stream = g_b(d, o, "stream", 1);
	p->timeout = (int)g_i(d, o, "timeout", 300);
	p->max_tokens = (int)g_i(d, o, "max_tokens", 4096);
	g_list(d, arr(d, o, "headers"), p->headers, CFG_MAX_HEADERS, &p->nheaders);
	a = arr(d, o, "models");
	set_str_list(d, a, &p->models, &p->nmodels, CFG_MAX_MODELS);
}

/* 老配置（只有 api）→ 一个隐式供应商 */
static void legacy_provider(cfg *c, const jdoc *d, const jsmntok_t *api)
{
	provider *p = &c->provs[0];
	int i;

	memset(p, 0, sizeof *p);
	p->name = xstrdup(c->provider ? c->provider : "default");
	p->type = xstrdup(c->provider ? c->provider : "openai");
	p->url = xstrdup(c->url ? c->url : "");
	p->models_url = xstrdup("");
	p->key = xstrdup(c->key ? c->key : "");
	p->key_env = xstrdup(c->key_env ? c->key_env : "CHTUI_API_KEY");
	p->params = xstrdup(c->params ? c->params : "");
	p->stream = c->stream;
	p->timeout = c->timeout;
	p->max_tokens = c->max_tokens;
	for (i = 0; i < c->nheaders; i++) p->headers[p->nheaders++] = xstrdup(c->headers[i]);
	{
		const jsmntok_t *a = arr(d, api, "models");

		if (a) {
			set_str_list(d, a, &p->models, &p->nmodels, CFG_MAX_MODELS);
		} else if (c->model && *c->model) {
			p->models = xmalloc(sizeof *p->models);
			p->models[0] = xstrdup(c->model);
			p->nmodels = 1;
		}
	}
	c->nprovs = 1;
}

/* models.json 里的清单覆盖内存里的（只覆盖同名供应商） */
static void merge_models(cfg *c)
{
	char *path = xasprintf("%s/models.json", c->bindir ? c->bindir : ".");
	char *txt = read_file_all(path);
	jdoc d;
	int i;

	free(path);
	if (!txt) return;
	if (jdoc_parse(&d, txt, strlen(txt)) || d.t->type != JSMN_OBJECT) {
		free(txt);
		return;
	}
	for (i = 0; i < c->nprovs; i++) {
		provider *p = &c->provs[i];
		const jsmntok_t *a = jo_get(d.js, d.t, p->name);

		if (a && a->type == JSMN_ARRAY)
			set_str_list(&d, a, &p->models, &p->nmodels, CFG_MAX_MODELS);
	}
	jdoc_free(&d);
	free(txt);
}

int cfg_thinking_ok(const char *s)
{
	return s && (!strcmp(s, "auto") || !strcmp(s, "off") || !strcmp(s, "low") ||
		     !strcmp(s, "medium") || !strcmp(s, "high"));
}

int cfg_load(cfg *c, const char *bindir)
{
	jdoc d;
	const jsmntok_t *root, *api, *prompt, *sh, *tools, *ctx, *sess, *sec, *ui;
	const jsmntok_t *provs, *active;
	char *txt, *th, *ap, *am;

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

	/* ---- 多供应商 ---- */
	provs = arr(&d, root, "providers");
	if (provs && ja_len(provs) > 0) {
		int i, n = ja_len(provs);

		if (n > CFG_MAX_PROVIDERS) n = CFG_MAX_PROVIDERS;
		c->provs = xmalloc((size_t)n * sizeof *c->provs);
		c->nprovs = n;
		for (i = 0; i < n; i++) parse_provider(&d, ja_get(provs, i), &c->provs[i], i);
	} else {
		c->provs = xmalloc(sizeof *c->provs);
		legacy_provider(c, &d, api);
	}
	active = sub(&d, root, "active");
	ap = g_s(&d, active, "provider", NULL);
	am = g_s(&d, active, "model", NULL);
	th = g_s(&d, active, "thinking", NULL);
	if (!th) th = g_s(&d, root, "thinking", "auto");
	if (!cfg_thinking_ok(th)) {
		free(th);
		th = xstrdup("auto");
	}
	c->thinking = th;
	merge_models(c);
	{
		int idx = 0, i;

		if (ap)
			for (i = 0; i < c->nprovs; i++)
				if (!strcmp(c->provs[i].name, ap)) {
					idx = i;
					break;
				}
		cfg_apply_provider(c, idx, am);
	}
	free(ap);
	free(am);

	c->system = g_s(&d, prompt, "system", "");
	c->system_file = g_s(&d, prompt, "system_file", "");
	c->system_dir = g_s(&d, prompt, "system_dir", "");
	c->sys_override = g_s(&d, prompt, "override", "");
	c->sys_override_file = g_s(&d, prompt, "override_file", "");

	c->shell_bin = g_s(&d, sh, "bin", "sh");
	c->shell_prefix = g_s(&d, sh, "prefix", "");
	c->shell_timeout = (int)g_i(&d, sh, "timeout", 60);
	c->shell_max_out = (size_t)g_i(&d, sh, "max_output_bytes", 32768);

	g_list(&d, arr(&d, tools, "enabled"), c->tools, CFG_MAX_TOOLS, &c->ntools);
	c->max_rounds = (int)g_i(&d, tools, "max_rounds", 25);
	c->read_slice = (size_t)g_i(&d, tools, "read_slice_bytes", 65536);
	c->read_max = (size_t)g_i(&d, tools, "read_max_bytes", 4194304);
	c->read_image_max = (size_t)g_i(&d, tools, "read_image_max_bytes", 5242880);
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

int cfg_apply_provider(cfg *c, int idx, const char *model)
{
	provider *p;
	int i;

	if (idx < 0 || idx >= c->nprovs) return -1;
	p = &c->provs[idx];
	free(c->provider);
	c->provider = xstrdup(p->type && *p->type ? p->type : "openai");
	free(c->url);
	c->url = xstrdup(p->url ? p->url : "");
	free(c->model);
	if (model && *model)
		c->model = xstrdup(model);
	else if (p->nmodels > 0)
		c->model = xstrdup(p->models[0]);
	else
		c->model = xstrdup("");
	free(c->key);
	c->key = xstrdup(p->key ? p->key : "");
	free(c->key_env);
	c->key_env = xstrdup(p->key_env ? p->key_env : "");
	for (i = 0; i < c->nheaders; i++) free(c->headers[i]);
	c->nheaders = 0;
	for (i = 0; i < p->nheaders && i < CFG_MAX_HEADERS; i++)
		c->headers[c->nheaders++] = xstrdup(p->headers[i]);
	free(c->params);
	c->params = xstrdup(p->params ? p->params : "");
	c->stream = p->stream;
	c->timeout = p->timeout > 0 ? p->timeout : 300;
	c->max_tokens = p->max_tokens > 0 ? p->max_tokens : 4096;
	c->cur_pi = idx;
	return 0;
}

static int has_suffix(const char *s, const char *suf)
{
	size_t a = strlen(s), b = strlen(suf);

	return a >= b && !strcmp(s + a - b, suf);
}

/* 去尾斜杠后拼后缀；suf 为 NULL 就不拼 */
static char *url_trim_join(const char *base, const char *suf)
{
	size_t n = strlen(base);
	char *t;

	while (n > 0 && base[n - 1] == '/') n--;
	t = xstrndup(base, n);
	if (suf) {
		char *r = xasprintf("%s%s", t, suf);

		free(t);
		return r;
	}
	return t;
}

char *cfg_models_url(const cfg *c)
{
	const char *type = c->provider ? c->provider : "openai";
	const char *url = c->url && *c->url ? c->url : NULL;
	const char *mu = NULL;

	if (c->cur_pi >= 0 && c->cur_pi < c->nprovs) {
		provider *p = &c->provs[c->cur_pi];

		if (p->models_url && *p->models_url) mu = p->models_url;
	}
	if (mu) return xstrdup(mu);
	if (!strcmp(type, "anthropic")) {
		const char *base = url ? url : "https://api.anthropic.com/v1/messages";

		if (has_suffix(base, "/messages")) {
			char *r = xstrndup(base, strlen(base) - strlen("/messages"));
			char *o = xasprintf("%s/models", r);

			free(r);
			return o;
		}
		return url_trim_join(base, "/models");
	}
	if (!strcmp(type, "gemini")) {
		char *s, *cut;

		if (!url)
			return xstrdup("https://generativelanguage.googleapis.com/v1beta/models?pageSize=1000");
		s = xstrdup(url);
		cut = strstr(s, ":streamGenerateContent");
		if (!cut) cut = strstr(s, ":generateContent");
		if (cut) {
			char *slash, *r;

			*cut = 0;
			slash = strrchr(s, '/');
			if (slash) *slash = 0;
			r = xasprintf("%s?pageSize=1000", s);
			free(s);
			return r;
		}
		{
			char *t = url_trim_join(s, NULL);
			char *r = has_suffix(t, "/models") ? xasprintf("%s?pageSize=1000", t)
							   : xasprintf("%s/models?pageSize=1000", t);

			free(t);
			free(s);
			return r;
		}
	}
	if (!url) return xstrdup("");
	if (has_suffix(url, "/chat/completions")) {
		char *r = xstrndup(url, strlen(url) - strlen("/chat/completions"));
		char *o = xasprintf("%s/models", r);

		free(r);
		return o;
	}
	if (has_suffix(url, "/models")) return url_trim_join(url, NULL);
	return url_trim_join(url, "/models");
}

int cfg_save_models(const cfg *c)
{
	char *path = xasprintf("%s/models.json", c->bindir ? c->bindir : ".");
	char *tmp = xasprintf("%s.tmp", path);
	FILE *f = fopen(tmp, "wb");
	bstr b;
	int i, j, rc = 0;

	if (!f) {
		free(path);
		free(tmp);
		return -1;
	}
	bstr_init(&b);
	bstr_adds(&b, "{\n");
	for (i = 0; i < c->nprovs; i++) {
		const provider *p = &c->provs[i];

		bstr_adds(&b, "  ");
		jw_str(&b, p->name);
		bstr_adds(&b, ": [");
		for (j = 0; j < p->nmodels; j++) {
			if (j) bstr_adds(&b, ", ");
			jw_str(&b, p->models[j]);
		}
		bstr_adds(&b, "],\n");
	}
	bstr_adds(&b, "  \"_comment\": \"由 chtui /pull 自动覆盖；删掉本文件就回配置里的初始清单\"\n}\n");
	if (fwrite(b.s, 1, b.len, f) != b.len) rc = -1;
	if (fclose(f)) rc = -1;
	bstr_free(&b);
	if (!rc && rename(tmp, path)) rc = -1;
#ifdef _WIN32
	if (rc) remove(tmp);
#else
	if (rc) unlink(tmp);
#endif
	free(tmp);
	free(path);
	return rc;
}

char *cfg_bindir(void)
{
	return chtui_bindir();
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

	for (i = 0; i < c->nprovs; i++) provider_free(&c->provs[i]);
	free(c->provs);
	free(c->thinking);
	free(c->provider);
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
	free(c->schema_file);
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
