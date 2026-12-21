#include "api.h"

#include <stdio.h>
#include <string.h>

#include "json.h"
#include "tool.h"

msg msg_make(const char *role, const char *content)
{
	msg m;

	memset(&m, 0, sizeof m);
	m.role = xstrdup(role);
	m.content = content ? xstrdup(content) : NULL;
	return m;
}

void msg_free(msg *m)
{
	free(m->role);
	free(m->content);
	free(m->tool_calls);
	free(m->tool_call_id);
	free(m->name);
	free(m->images);
	memset(m, 0, sizeof *m);
}

int api_provider(const cfg *cf)
{
	if (cf->provider && !strcmp(cf->provider, "anthropic")) return PROV_ANTHROPIC;
	if (cf->provider && !strcmp(cf->provider, "gemini")) return PROV_GEMINI;
	return PROV_OPENAI;
}

/* ---------- 图片小工具 ---------- */

/* 把 data URL 拆成 MIME 和 base64 正文。成功返回 0 */
static int split_data_url(const char *u, char *mime, size_t mimez, const char **b64,
			  size_t *b64len)
{
	const char *semi, *comma;
	size_t ml;

	if (!u || strncmp(u, "data:", 5)) return -1;
	semi = strstr(u + 5, ";base64,");
	if (!semi) return -1;
	ml = (size_t)(semi - (u + 5));
	if (ml + 1 > mimez) return -1;
	memcpy(mime, u + 5, ml);
	mime[ml] = 0;
	comma = semi + 8;
	*b64 = comma;
	*b64len = strlen(comma);
	return 0;
}

/* 依次回调每张图的 data URL。返回张数 */
static int each_image(const char *images, void (*fn)(void *ud, const char *url), void *ud)
{
	jdoc d;
	int i, cnt = 0;

	if (!images || !*images) return 0;
	if (jdoc_parse(&d, images, strlen(images))) return 0;
	if (d.t->type != JSMN_ARRAY) {
		jdoc_free(&d);
		return 0;
	}
	for (i = 0; i < ja_len(d.t); i++) {
		const jsmntok_t *v = ja_get(d.t, i);
		char *u;

		if (!v || v->type != JSMN_STRING) continue;
		u = jt_dup(d.js, v);
		fn(ud, u);
		free(u);
		cnt++;
	}
	jdoc_free(&d);
	return cnt;
}

static void oai_image_block(void *ud, const char *url)
{
	bstr *out = ud;

	bstr_adds(out, ",{\"type\":\"image_url\",\"image_url\":{\"url\":");
	jw_str(out, url);
	bstr_adds(out, "}}");
}

static void ant_image_block(void *ud, const char *url)
{
	bstr *out = ud;
	char mime[64];
	const char *b64;
	size_t bl;

	if (split_data_url(url, mime, sizeof mime, &b64, &bl)) return;
	bstr_adds(out, ",{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":");
	jw_str(out, mime);
	bstr_adds(out, ",\"data\":\"");
	bstr_addn(out, b64, bl);
	bstr_adds(out, "\"}}");
}

static void gem_image_block(void *ud, const char *url)
{
	bstr *out = ud;
	char mime[64];
	const char *b64;
	size_t bl;

	if (split_data_url(url, mime, sizeof mime, &b64, &bl)) return;
	bstr_adds(out, ",{\"inlineData\":{\"mimeType\":");
	jw_str(out, mime);
	bstr_adds(out, ",\"data\":\"");
	bstr_addn(out, b64, bl);
	bstr_adds(out, "\"}}");
}

/* ---------- OpenAI ---------- */

static void build_openai(bstr *out, const cfg *cf, const msg *msgs, int n, int stream)
{
	int i;

	bstr_adds(out, "{");
	bstr_adds(out, "\"model\":");
	jw_str(out, cf->model);
	bstr_adds(out, ",\"messages\":[");
	for (i = 0; i < n; i++) {
		if (i) bstr_addc(out, ',');
		bstr_adds(out, "{\"role\":");
		jw_str(out, msgs[i].role);
		if (msgs[i].content) {
			bstr_adds(out, ",\"content\":");
			jw_str(out, msgs[i].content);
		} else {
			bstr_adds(out, ",\"content\":null");
		}
		if (msgs[i].tool_calls) {
			bstr_adds(out, ",\"tool_calls\":");
			bstr_adds(out, msgs[i].tool_calls);
		}
		if (msgs[i].tool_call_id) {
			bstr_adds(out, ",\"tool_call_id\":");
			jw_str(out, msgs[i].tool_call_id);
		}
		bstr_addc(out, '}');
		/* tool 消息不能带图：图片作为紧跟着的一条 user 消息发 */
		if (msgs[i].images && *msgs[i].images) {
			bstr_adds(out,
				  ",{\"role\":\"user\",\"content\":[{\"type\":\"text\",\"text\":\"read 工具返回的图片：\"}");
			each_image(msgs[i].images, oai_image_block, out);
			bstr_adds(out, "]}");
		}
	}
	bstr_addc(out, ']');
	bstr_addf(out, ",\"stream\":%s", stream ? "true" : "false");
	if (cf->ntools > 0) {
		bstr_adds(out, ",\"tools\":");
		tool_schema(out, cf, 0);
		bstr_adds(out, ",\"tool_choice\":\"auto\"");
	}
	if (cf->params && *cf->params) {
		bstr_addc(out, ',');
		bstr_adds(out, cf->params);
	}
	if (cf->thinking && *cf->thinking && strcmp(cf->thinking, "auto")) {
		const char *eff = !strcmp(cf->thinking, "off") ? "none" : cf->thinking;

		bstr_adds(out, ",\"reasoning_effort\":");
		jw_str(out, eff);
	}
	bstr_addc(out, '}');
}

/* ---------- Anthropic ---------- */

/* tool_calls 里的 arguments 是「一串 JSON 文本」，Anthropic 要的是对象 */
static void splice_input(bstr *out, const char *args)
{
	jdoc d;

	if (args && *args && !jdoc_parse(&d, args, strlen(args))) {
		if (d.t->type == JSMN_OBJECT) {
			bstr_addn(out, d.js + d.t->start, (size_t)(d.t->end - d.t->start));
			jdoc_free(&d);
			return;
		}
		jdoc_free(&d);
	}
	bstr_adds(out, "{}");
}

typedef struct {
	char *role;
	bstr body;
} ablock;

static void ablock_free(ablock *a, int n)
{
	int i;

	for (i = 0; i < n; i++) {
		free(a[i].role);
		bstr_free(&a[i].body);
	}
}

static void build_anthropic(bstr *out, const cfg *cf, const msg *msgs, int n, int stream)
{
	ablock m[64];
	int nm = 0, i;
	bstr sys;

	bstr_init(&sys);
	memset(m, 0, sizeof m);
	for (i = 0; i < n && nm < 64; i++) {
		const msg *x = &msgs[i];
		char *role;
		bstr blocks;

		if (!strcmp(x->role, "system")) {
			if (sys.len) bstr_adds(&sys, "\n\n");
			bstr_adds(&sys, x->content ? x->content : "");
			continue;
		}
		bstr_init(&blocks);
		if (!strcmp(x->role, "tool")) {
			role = "user"; /* Anthropic 把工具结果放进 user 消息 */
			bstr_adds(&blocks, "{\"type\":\"tool_result\",\"tool_use_id\":");
			jw_str(&blocks, x->tool_call_id ? x->tool_call_id : "");
			if (x->images && *x->images) {
				bstr_adds(&blocks, ",\"content\":[{\"type\":\"text\",\"text\":");
				jw_str(&blocks, x->content ? x->content : "");
				each_image(x->images, ant_image_block, &blocks);
				bstr_addc(&blocks, ']');
			} else {
				bstr_adds(&blocks, ",\"content\":");
				jw_str(&blocks, x->content ? x->content : "");
			}
			bstr_addc(&blocks, '}');
		} else {
			role = (char *)x->role;
			if (x->content && *x->content) {
				bstr_adds(&blocks, "{\"type\":\"text\",\"text\":");
				jw_str(&blocks, x->content);
				bstr_addc(&blocks, '}');
			}
			if (x->images && *x->images) each_image(x->images, ant_image_block, &blocks);
			if (x->tool_calls) {
				jdoc d;

				if (!jdoc_parse(&d, x->tool_calls, strlen(x->tool_calls))) {
					int k;

					for (k = 0; k < ja_len(d.t); k++) {
						const jsmntok_t *c = ja_get(d.t, k);
						const jsmntok_t *fn = jo_get(d.js, c, "function");
						char *id = jt_dup(d.js, jo_get(d.js, c, "id"));
						char *name = fn ? jt_dup(d.js, jo_get(d.js, fn, "name")) : NULL;
						char *args = fn ? jt_dup(d.js, jo_get(d.js, fn, "arguments")) : NULL;

						if (blocks.len) bstr_addc(&blocks, ',');
						bstr_adds(&blocks, "{\"type\":\"tool_use\",\"id\":");
						jw_str(&blocks, id ? id : "");
						bstr_adds(&blocks, ",\"name\":");
						jw_str(&blocks, name ? name : "");
						bstr_adds(&blocks, ",\"input\":");
						splice_input(&blocks, args);
						bstr_addc(&blocks, '}');
						free(id);
						free(name);
						free(args);
					}
					jdoc_free(&d);
				}
			}
		}
		/* 相邻同角色要合并：Anthropic 只接受 user/assistant 交替 */
		if (nm > 0 && !strcmp(m[nm - 1].role, role)) {
			if (blocks.len) {
				if (m[nm - 1].body.len) bstr_addc(&m[nm - 1].body, ',');
				bstr_addn(&m[nm - 1].body, blocks.s, blocks.len);
			}
			bstr_free(&blocks);
		} else {
			m[nm].role = xstrdup(role);
			m[nm].body = blocks;
			nm++;
		}
	}

	bstr_adds(out, "{\"model\":");
	jw_str(out, cf->model);
	{
		int mt = cf->max_tokens > 0 ? cf->max_tokens : 4096;
		int budget = 0;
		const char *tk = cf->thinking ? cf->thinking : "auto";

		if (!strcmp(tk, "low")) budget = 1024;
		else if (!strcmp(tk, "medium")) budget = 4096;
		else if (!strcmp(tk, "high")) budget = 16384;
		if (budget && mt <= budget) mt = budget + 4096; /* Anthropic 要求 max_tokens > budget */
		bstr_addf(out, ",\"max_tokens\":%d", mt);
		if (budget)
			bstr_addf(out, ",\"thinking\":{\"type\":\"enabled\",\"budget_tokens\":%d}",
				  budget);
	}
	if (sys.len) {
		bstr_adds(out, ",\"system\":");
		jw_str(out, sys.s);
	}
	bstr_adds(out, ",\"messages\":[");
	for (i = 0; i < nm; i++) {
		if (i) bstr_addc(out, ',');
		bstr_adds(out, "{\"role\":");
		jw_str(out, m[i].role);
		bstr_adds(out, ",\"content\":[");
		if (m[i].body.len) bstr_addn(out, m[i].body.s, m[i].body.len);
		bstr_adds(out, "]}");
	}
	bstr_addc(out, ']');
	bstr_addf(out, ",\"stream\":%s", stream ? "true" : "false");
	if (cf->ntools > 0) {
		bstr_adds(out, ",\"tools\":");
		tool_schema(out, cf, 1);
	}
	bstr_addc(out, '}');
	bstr_free(&sys);
	ablock_free(m, nm);
}

/* 从 token 拷出字符串，遇到对象/数组就原样切 */
static char *tok_text(const char *js, const jsmntok_t *t)
{
	return xstrndup(js + t->start, (size_t)(t->end - t->start));
}

char *api_extract_error(const char *js, size_t len)
{
	jdoc d;
	const jsmntok_t *e = NULL, *v;
	char *out = NULL;

	if (!jdoc_parse(&d, js, len)) {
		v = jo_get(d.js, d.t, "error");
		if (v && v->type == JSMN_OBJECT)
			e = jo_get(d.js, v, "message");
		else if (v && v->type == JSMN_STRING)
			e = v;
		if (!e) {
			v = jo_get(d.js, d.t, "detail");
			if (v && v->type == JSMN_OBJECT) {
				const jsmntok_t *inner = jo_get(d.js, v, "error");

				if (inner && inner->type == JSMN_OBJECT)
					e = jo_get(d.js, inner, "message");
				else if (inner && inner->type == JSMN_STRING)
					e = inner;
			} else if (v && v->type == JSMN_STRING) {
				e = v;
			}
		}
		if (e && e->type == JSMN_STRING) out = tok_text(d.js, e);
		jdoc_free(&d);
	}
	if (!out) {
		bstr b;
		size_t n = len > 200 ? 200 : len;

		bstr_init(&b);
		for (size_t i = 0; i < n; i++) {
			unsigned char c = (unsigned char)js[i];

			bstr_addc(&b, c == '\n' || c == '\r' || c == '\t' ? ' ' : (char)c);
		}
		out = bstr_steal(&b);
	}
	return out;
}

static int parse_openai(const char *js, size_t len, api_reply *r, char *err, size_t errsz)
{
	jdoc d;
	const jsmntok_t *ch, *m, *v, *u;
	char *e;
	int prov = r->prov;

	memset(r, 0, sizeof *r);
	r->prov = prov; /* 调用方设的，别清掉 */
	if (jdoc_parse(&d, js, len)) {
		snprintf(err, errsz, "响应不是合法 JSON：%s", js);
		return -1;
	}
	e = api_extract_error(d.js, len);
	{
		/* 只有真出错时才当错误：有的正常响应也带 detail 字段 */
		const jsmntok_t *has = jo_get(d.js, d.t, "choices");

		if (!has && e) {
			snprintf(err, errsz, "%s", e);
			free(e);
			jdoc_free(&d);
			return -1;
		}
	}
	free(e);

	ch = jo_get(d.js, d.t, "choices");
	if (!ch || ja_len(ch) == 0) {
		snprintf(err, errsz, "响应里没有 choices");
		jdoc_free(&d);
		return -1;
	}
	ch = ja_get(ch, 0);
	m = jo_get(d.js, ch, "message");
	if (!m) {
		snprintf(err, errsz, "响应里没有 message");
		jdoc_free(&d);
		return -1;
	}
	v = jo_get(d.js, d.t, "model");
	r->model = v ? jt_dup(d.js, v) : NULL;
	v = jo_get(d.js, m, "content");
	if (v && v->type == JSMN_STRING) r->content = jt_dup(d.js, v);
	v = jo_get(d.js, m, "reasoning_content");
	if (v && v->type == JSMN_STRING) r->reasoning = jt_dup(d.js, v);
	if (!r->reasoning) {
		v = jo_get(d.js, m, "reasoning");
		if (v && v->type == JSMN_STRING) r->reasoning = jt_dup(d.js, v);
	}

	v = jo_get(d.js, m, "tool_calls");
	if (v && v->type == JSMN_ARRAY && ja_len(v) > 0)
		r->tool_calls = xstrndup(d.js + v->start, (size_t)(v->end - v->start));

	v = jo_get(d.js, ch, "finish_reason");
	if (v && v->type == JSMN_STRING) r->truncated = jt_eq(d.js, v, "length");

	u = jo_get(d.js, d.t, "usage");
	if (u) {
		r->ptok = jt_int(d.js, jo_get(d.js, u, "prompt_tokens"), 0);
		r->ctok = jt_int(d.js, jo_get(d.js, u, "completion_tokens"), 0);
		r->ttok = jt_int(d.js, jo_get(d.js, u, "total_tokens"), 0);
	}
	jdoc_free(&d);
	if ((!r->content || !*r->content) && !r->reasoning && !r->tool_calls) {
		snprintf(err, errsz, "回复为空（finish_reason=%s）", r->truncated ? "length" : "?");
		return -1;
	}
	return 0;
}

char *seq_tool_calls(stream_acc *a)
{
	bstr b;
	int i;

	if (!a->ntc) return NULL;
	bstr_init(&b);
	bstr_addc(&b, '[');
	for (i = 0; i < a->ntc; i++) {
		if (i) bstr_addc(&b, ',');
		bstr_adds(&b, "{\"id\":");
		jw_str(&b, a->tc[i].id ? a->tc[i].id : "");
		bstr_adds(&b, ",\"type\":\"function\",\"function\":{\"name\":");
		jw_str(&b, a->tc[i].name ? a->tc[i].name : "");
		bstr_adds(&b, ",\"arguments\":");
		jw_str(&b, a->tc[i].args ? a->tc[i].args : "{}");
		bstr_adds(&b, "}}");
	}
	bstr_addc(&b, ']');
	return bstr_steal(&b);
}

/* ---------- 非流式：Anthropic / Gemini ---------- */

static void tc_push(bstr *b, int *n, const char *id, const char *name, const char *args)
{
	if ((*n)++) bstr_addc(b, ',');
	bstr_adds(b, "{\"id\":");
	jw_str(b, id ? id : "");
	bstr_adds(b, ",\"type\":\"function\",\"function\":{\"name\":");
	jw_str(b, name ? name : "");
	bstr_adds(b, ",\"arguments\":");
	jw_str(b, args ? args : "{}");
	bstr_adds(b, "}}");
}

static int parse_anthropic(const char *js, size_t len, api_reply *r, char *err, size_t errsz)
{
	jdoc d;
	const jsmntok_t *arr, *v;
	int i, ntc = 0;
	bstr tcs;

	if (jdoc_parse(&d, js, len)) {
		snprintf(err, errsz, "响应不是合法 JSON");
		return -1;
	}
	v = jo_get(d.js, d.t, "error");
	if (v) {
		char *m = jt_dup(d.js, jo_get(d.js, v, "message"));

		snprintf(err, errsz, "%s", m ? m : "未知错误");
		free(m);
		jdoc_free(&d);
		return -1;
	}
	v = jo_get(d.js, d.t, "model");
	if (v && v->type == JSMN_STRING) r->model = jt_dup(d.js, v);
	v = jo_get(d.js, d.t, "stop_reason");
	if (v && v->type == JSMN_STRING) r->truncated = jt_eq(d.js, v, "max_tokens");
	v = jo_get(d.js, d.t, "usage");
	if (v) {
		r->ptok = jt_int(d.js, jo_get(d.js, v, "input_tokens"), 0);
		r->ctok = jt_int(d.js, jo_get(d.js, v, "output_tokens"), 0);
		r->ttok = r->ptok + r->ctok;
	}

	bstr_init(&tcs);
	arr = jo_get(d.js, d.t, "content");
	for (i = 0; i < ja_len(arr); i++) {
		const jsmntok_t *blk = ja_get(arr, i);
		const jsmntok_t *ty = jo_get(d.js, blk, "type");

		if (ty && jt_eq(d.js, ty, "text")) {
			const jsmntok_t *t2 = jo_get(d.js, blk, "text");
			char *s2 = t2 ? jt_dup(d.js, t2) : xstrdup("");

			if (r->content) {
				char *o = xasprintf("%s%s", r->content, s2);

				free(r->content);
				r->content = o;
				free(s2);
			} else {
				r->content = s2; /* 所有权转过去，不能再 free */
			}
		} else if (ty && jt_eq(d.js, ty, "thinking")) {
			const jsmntok_t *t2 = jo_get(d.js, blk, "thinking");
			char *s2 = t2 ? jt_dup(d.js, t2) : xstrdup("");

			if (r->reasoning) {
				char *o = xasprintf("%s%s", r->reasoning, s2);

				free(r->reasoning);
				r->reasoning = o;
				free(s2);
			} else {
				r->reasoning = s2; /* 同上 */
			}
		} else if (ty && jt_eq(d.js, ty, "tool_use")) {
			char *id = jt_dup(d.js, jo_get(d.js, blk, "id"));
			char *nm = jt_dup(d.js, jo_get(d.js, blk, "name"));
			const jsmntok_t *in = jo_get(d.js, blk, "input");
			char *args = in ? xstrndup(d.js + in->start, (size_t)(in->end - in->start))
					: xstrdup("{}");

			tc_push(&tcs, &ntc, id, nm, args);
			free(id);
			free(nm);
			free(args);
		}
	}
	if (ntc) r->tool_calls = bstr_steal(&tcs);
	else bstr_free(&tcs);
	jdoc_free(&d);
	if (!r->content && !r->tool_calls) {
		snprintf(err, errsz, "回复为空");
		return -1;
	}
	return 0;
}

static int parse_gemini(const char *js, size_t len, api_reply *r, char *err, size_t errsz)
{
	jdoc d;
	const jsmntok_t *cand, *parts, *v;
	int i, ntc = 0;
	bstr tcs;

	if (jdoc_parse(&d, js, len)) {
		snprintf(err, errsz, "响应不是合法 JSON");
		return -1;
	}
	v = jo_get(d.js, d.t, "error");
	if (v) {
		char *m = jt_dup(d.js, jo_get(d.js, v, "message"));

		snprintf(err, errsz, "%s", m ? m : "未知错误");
		free(m);
		jdoc_free(&d);
		return -1;
	}
	v = jo_get(d.js, d.t, "usageMetadata");
	if (v) {
		r->ptok = jt_int(d.js, jo_get(d.js, v, "promptTokenCount"), 0);
		r->ctok = jt_int(d.js, jo_get(d.js, v, "candidatesTokenCount"), 0);
		r->ttok = jt_int(d.js, jo_get(d.js, v, "totalTokenCount"), r->ptok + r->ctok);
	}
	bstr_init(&tcs);
	cand = jo_get(d.js, d.t, "candidates");
	if (ja_len(cand) > 0) {
		const jsmntok_t *c0 = ja_get(cand, 0);

		v = jo_get(d.js, c0, "finishReason");
		if (v && v->type == JSMN_STRING) r->truncated = jt_eq(d.js, v, "MAX_TOKENS");
		parts = jo_get(d.js, jo_get(d.js, c0, "content"), "parts");
		for (i = 0; i < ja_len(parts); i++) {
			const jsmntok_t *p = ja_get(parts, i);
			const jsmntok_t *fc = jo_get(d.js, p, "functionCall");

			if (fc) {
				char *nm = jt_dup(d.js, jo_get(d.js, fc, "name"));
				const jsmntok_t *args = jo_get(d.js, fc, "args");
				char *a2 = args ? xstrndup(d.js + args->start, (size_t)(args->end - args->start))
						: xstrdup("{}");
				char *id = xasprintf("call_%d", ntc);

				tc_push(&tcs, &ntc, id, nm, a2);
				free(id);
				free(nm);
				free(a2);
				continue;
			}
			v = jo_get(d.js, p, "text");
			if (v && v->type == JSMN_STRING) {
				const jsmntok_t *th = jo_get(d.js, p, "thought");
				char *s2 = jt_dup(d.js, v);

				if (th && jt_bool(d.js, th, 0)) {
					char *o = r->reasoning ? xasprintf("%s%s", r->reasoning, s2) : xstrdup(s2);

					free(r->reasoning);
					r->reasoning = o;
				} else {
					char *o = r->content ? xasprintf("%s%s", r->content, s2) : xstrdup(s2);

					free(r->content);
					r->content = o;
				}
				free(s2);
			}
		}
	}
	if (ntc) r->tool_calls = bstr_steal(&tcs);
	else bstr_free(&tcs);
	jdoc_free(&d);
	if (!r->content && !r->tool_calls) {
		snprintf(err, errsz, "回复为空");
		return -1;
	}
	return 0;
}

int api_parse_completion(const char *js, size_t len, api_reply *r, char *err, size_t errsz)
{
	if (r->prov == PROV_ANTHROPIC) return parse_anthropic(js, len, r, err, errsz);
	if (r->prov == PROV_GEMINI) return parse_gemini(js, len, r, err, errsz);
	return parse_openai(js, len, r, err, errsz);
}

void api_reply_free(api_reply *r)
{
	free(r->content);
	free(r->reasoning);
	free(r->tool_calls);
	free(r->model);
	memset(r, 0, sizeof *r);
}
/* ---------- Gemini ---------- */

static void gemini_parts(bstr *out, const msg *x)
{
	int first = 1;

	if (x->content && *x->content) {
		bstr_adds(out, "{\"text\":");
		jw_str(out, x->content);
		bstr_addc(out, '}');
		first = 0;
	}
	if (x->tool_calls) {
		jdoc d;

		if (!jdoc_parse(&d, x->tool_calls, strlen(x->tool_calls))) {
			int k;

			for (k = 0; k < ja_len(d.t); k++) {
				const jsmntok_t *c = ja_get(d.t, k);
				const jsmntok_t *fn = jo_get(d.js, c, "function");
				char *name = fn ? jt_dup(d.js, jo_get(d.js, fn, "name")) : NULL;
				char *args = fn ? jt_dup(d.js, jo_get(d.js, fn, "arguments")) : NULL;

				if (!first) bstr_addc(out, ',');
				first = 0;
				bstr_adds(out, "{\"functionCall\":{\"name\":");
				jw_str(out, name ? name : "");
				bstr_adds(out, ",\"args\":");
				splice_input(out, args);
				bstr_adds(out, "}}");
				free(name);
				free(args);
			}
			jdoc_free(&d);
		}
	}
}

static void build_gemini(bstr *out, const cfg *cf, const msg *msgs, int n, int stream)
{
	bstr sys;
	int i, nm = 0;
	/* 相邻同角色也要合并，gemini 同样要求交替 */
	struct {
		const char *role;
		bstr parts;
	} m[64];

	(void)stream;
	bstr_init(&sys);
	memset(m, 0, sizeof m);
	for (i = 0; i < n && nm < 64; i++) {
		const msg *x = &msgs[i];
		const char *role;
		bstr parts;
		int start = 0;

		if (!strcmp(x->role, "system")) {
			if (sys.len) bstr_adds(&sys, "\n\n");
			bstr_adds(&sys, x->content ? x->content : "");
			continue;
		}
		bstr_init(&parts);
		if (!strcmp(x->role, "tool")) {
			role = "user";
			bstr_adds(&parts, "{\"functionResponse\":{\"name\":");
			jw_str(&parts, x->name ? x->name : "");
			bstr_adds(&parts, ",\"response\":{\"result\":");
			jw_str(&parts, x->content ? x->content : "");
			bstr_adds(&parts, "}}}");
		} else {
			role = !strcmp(x->role, "assistant") ? "model" : "user";
			gemini_parts(&parts, x);
		}
		if (x->images && *x->images) each_image(x->images, gem_image_block, &parts);
		(void)start;
		if (nm > 0 && !strcmp(m[nm - 1].role, role)) {
			if (parts.len) {
				if (m[nm - 1].parts.len) bstr_addc(&m[nm - 1].parts, ',');
				bstr_addn(&m[nm - 1].parts, parts.s, parts.len);
			}
			bstr_free(&parts);
		} else {
			m[nm].role = role;
			m[nm].parts = parts;
			nm++;
		}
	}

	bstr_adds(out, "{\"contents\":[");
	for (i = 0; i < nm; i++) {
		if (i) bstr_addc(out, ',');
		bstr_adds(out, "{\"role\":");
		jw_str(out, m[i].role);
		bstr_adds(out, ",\"parts\":[");
		if (m[i].parts.len) bstr_addn(out, m[i].parts.s, m[i].parts.len);
		bstr_adds(out, "]}");
	}
	bstr_addc(out, ']');
	if (sys.len) {
		bstr_adds(out, ",\"systemInstruction\":{\"parts\":[{\"text\":");
		jw_str(out, sys.s);
		bstr_adds(out, "}]}");
	}
	if (cf->ntools > 0) {
		bstr_adds(out, ",\"tools\":");
		tool_schema(out, cf, 2);
	}
	bstr_addf(out, ",\"generationConfig\":{\"maxOutputTokens\":%d",
		  cf->max_tokens > 0 ? cf->max_tokens : 4096);
	{
		const char *tk = cf->thinking ? cf->thinking : "auto";
		int budget = -1;

		if (!strcmp(tk, "off")) budget = 0;
		else if (!strcmp(tk, "low")) budget = 1024;
		else if (!strcmp(tk, "medium")) budget = 8192;
		else if (!strcmp(tk, "high")) budget = 24576;
		if (budget >= 0)
			bstr_addf(out, ",\"thinkingConfig\":{\"thinkingBudget\":%d}", budget);
	}
	bstr_addc(out, '}');
	bstr_addc(out, '}');
	bstr_free(&sys);
	for (i = 0; i < nm; i++) bstr_free(&m[i].parts);
}

void api_build_request(bstr *out, const cfg *cf, const msg *msgs, int n, int stream)
{
	switch (api_provider(cf)) {
	case PROV_ANTHROPIC:
		build_anthropic(out, cf, msgs, n, stream);
		break;
	case PROV_GEMINI:
		build_gemini(out, cf, msgs, n, stream);
		break;
	default:
		build_openai(out, cf, msgs, n, stream);
	}
}

/* ---------- 流式累积 ---------- */

void sacc_init(stream_acc *a)
{
	memset(a, 0, sizeof *a);
	bstr_init(&a->content);
	bstr_init(&a->reasoning);
}

void sacc_free(stream_acc *a)
{
	int i;

	bstr_free(&a->content);
	bstr_free(&a->reasoning);
	for (i = 0; i < a->ntc; i++) {
		bstr_free(&a->tc[i].raw);
		free(a->tc[i].args);
		free(a->tc[i].id);
		free(a->tc[i].name);
	}
	free(a->model);
	memset(a, 0, sizeof *a);
}

/* 把 JSON 字符串 token 解转义后拼进 dst，顺便回调增量 */
static void push_str(bstr *dst, const char *js, const jsmntok_t *v,
		     void (*cb)(void *, const char *, size_t), void *ud)
{
	bstr t;

	if (!v || v->type != JSMN_STRING) return;
	bstr_init(&t);
	json_unescape(&t, js + v->start, (size_t)(v->end - v->start));
	if (t.len) {
		bstr_addn(dst, t.s, t.len);
		if (cb) cb(ud, t.s, t.len);
	}
	bstr_free(&t);
}

static api_tc *tc_at(stream_acc *a, int idx)
{
	if (idx < 0) idx = 0;
	if (idx >= API_MAX_TC) idx = API_MAX_TC - 1;
	if (idx >= a->ntc) {
		int i;

		for (i = a->ntc; i <= idx; i++) {
			bstr_init(&a->tc[i].raw);
			a->tc[i].args = a->tc[i].id = a->tc[i].name = NULL;
		}
		a->ntc = idx + 1;
	}
	a->last_idx = idx;
	return &a->tc[idx];
}

static int oai_feed(stream_acc *a, const char *js, size_t len, char *err, size_t errsz)
{
	jdoc d;
	const jsmntok_t *ch, *delta, *v, *u;
	int i, n;

	if (jdoc_parse(&d, js, len)) {
		snprintf(err, errsz, "SSE 里的 JSON 解析失败: %s", js);
		return -1;
	}
	v = jo_get(d.js, d.t, "model");
	if (v && v->type == JSMN_STRING && !a->model) a->model = jt_dup(d.js, v);

	/* usage 块（choices 可能为空） */
	u = jo_get(d.js, d.t, "usage");
	if (u && u->type == JSMN_OBJECT) {
		a->ptok = jt_int(d.js, jo_get(d.js, u, "prompt_tokens"), a->ptok);
		a->ctok = jt_int(d.js, jo_get(d.js, u, "completion_tokens"), a->ctok);
		a->ttok = jt_int(d.js, jo_get(d.js, u, "total_tokens"), a->ttok);
	}

	ch = jo_get(d.js, d.t, "choices");
	n = ja_len(ch);
	if (n <= 0) {
		jdoc_free(&d);
		return 0;
	}
	ch = ja_get(ch, 0);
	v = jo_get(d.js, ch, "finish_reason");
	if (v && v->type == JSMN_STRING) {
		char *s = jt_dup(d.js, v);

		snprintf(a->finish, sizeof a->finish, "%s", s);
		free(s);
	}
	delta = jo_get(d.js, ch, "delta");
	if (!delta || delta->type != JSMN_OBJECT) {
		jdoc_free(&d);
		return 0;
	}

	/* 正文；推理字段两个名字都试 */
	v = jo_get(d.js, delta, "content");
	if (v && v->type == JSMN_STRING) {
		a->has_content = 1;
		push_str(&a->content, d.js, v, a->on_content, a->ud);
	}
	v = jo_get(d.js, delta, "reasoning_content");
	if (!v || v->type != JSMN_STRING) v = jo_get(d.js, delta, "reasoning");
	if (v && v->type == JSMN_STRING) {
		a->has_reasoning = 1;
		push_str(&a->reasoning, d.js, v, a->on_reasoning, a->ud);
	}

	/* tool_calls：id/name 只在第一片，arguments 累积原始切片 */
	v = jo_get(d.js, delta, "tool_calls");
	for (i = 0; i < ja_len(v); i++) {
		const jsmntok_t *call = ja_get(v, i), *fn, *t;
		int idx = (int)jt_int(d.js, jo_get(d.js, call, "index"), a->last_idx);
		api_tc *c = tc_at(a, idx);

		t = jo_get(d.js, call, "id");
		if (t && t->type == JSMN_STRING && !c->id) c->id = jt_dup(d.js, t);
		fn = jo_get(d.js, call, "function");
		if (!fn) continue;
		t = jo_get(d.js, fn, "name");
		if (t && t->type == JSMN_STRING && !c->name) {
			c->name = jt_dup(d.js, t);
			if (a->on_tool) a->on_tool(a->ud, idx, c->name);
		}
		t = jo_get(d.js, fn, "arguments");
		if (t && t->type == JSMN_STRING)
			bstr_addn(&c->raw, d.js + t->start, (size_t)(t->end - t->start));
	}
	jdoc_free(&d);
	return 0;
}

/* ---------- Anthropic 流 ---------- */

static int ant_feed(stream_acc *a, const char *js, size_t len, char *err, size_t errsz)
{
	jdoc d;
	const jsmntok_t *ty, *v;
	char *type;

	if (jdoc_parse(&d, js, len)) {
		snprintf(err, errsz, "SSE 里的 JSON 解析失败: %s", js);
		return -1;
	}
	ty = jo_get(d.js, d.t, "type");
	type = ty ? jt_dup(d.js, ty) : NULL;

	if (type && !strcmp(type, "message_start")) {
		const jsmntok_t *msg = jo_get(d.js, d.t, "message");
		const jsmntok_t *u = jo_get(d.js, msg, "usage");

		a->ptok = jt_int(d.js, jo_get(d.js, u, "input_tokens"), a->ptok);
		v = jo_get(d.js, msg, "model");
		if (v && v->type == JSMN_STRING && !a->model) a->model = jt_dup(d.js, v);
	} else if (type && !strcmp(type, "content_block_start")) {
		const jsmntok_t *cb = jo_get(d.js, d.t, "content_block");
		const jsmntok_t *t2 = jo_get(d.js, cb, "type");

		if (t2 && jt_eq(d.js, t2, "tool_use")) {
			int idx = (int)jt_int(d.js, jo_get(d.js, d.t, "index"), 0);
			api_tc *c = tc_at(a, idx);
			const jsmntok_t *id = jo_get(d.js, cb, "id");
			const jsmntok_t *nm = jo_get(d.js, cb, "name");

			if (id && id->type == JSMN_STRING) c->id = jt_dup(d.js, id);
			if (nm && nm->type == JSMN_STRING) {
				c->name = jt_dup(d.js, nm);
				if (a->on_tool) a->on_tool(a->ud, idx, c->name);
			}
		}
	} else if (type && !strcmp(type, "content_block_delta")) {
		const jsmntok_t *dl = jo_get(d.js, d.t, "delta");
		const jsmntok_t *dt = jo_get(d.js, dl, "type");

		if (dt && jt_eq(d.js, dt, "text_delta")) {
			v = jo_get(d.js, dl, "text");
			if (v && v->type == JSMN_STRING) {
				a->has_content = 1;
				push_str(&a->content, d.js, v, a->on_content, a->ud);
			}
		} else if (dt && jt_eq(d.js, dt, "thinking_delta")) {
			v = jo_get(d.js, dl, "thinking");
			if (v && v->type == JSMN_STRING) {
				a->has_reasoning = 1;
				push_str(&a->reasoning, d.js, v, a->on_reasoning, a->ud);
			}
		} else if (dt && jt_eq(d.js, dt, "input_json_delta")) {
			int idx = (int)jt_int(d.js, jo_get(d.js, d.t, "index"), 0);
			api_tc *c = tc_at(a, idx);

			v = jo_get(d.js, dl, "partial_json");
			if (v && v->type == JSMN_STRING) {
				bstr t;

				bstr_init(&t);
				json_unescape(&t, d.js + v->start, (size_t)(v->end - v->start));
				bstr_addn(&c->raw, t.s ? t.s : "", t.len);
				bstr_free(&t);
			}
		}
	} else if (type && !strcmp(type, "message_delta")) {
		const jsmntok_t *dl = jo_get(d.js, d.t, "delta");
		const jsmntok_t *sr = jo_get(d.js, dl, "stop_reason");
		const jsmntok_t *u = jo_get(d.js, d.t, "usage");

		if (sr && sr->type == JSMN_STRING) {
			char *s2 = jt_dup(d.js, sr);

			snprintf(a->finish, sizeof a->finish, "%s", s2);
			free(s2);
		}
		a->ctok = jt_int(d.js, jo_get(d.js, u, "output_tokens"), a->ctok);
	} else if (type && !strcmp(type, "error")) {
		const jsmntok_t *e = jo_get(d.js, d.t, "error");
		const jsmntok_t *m = jo_get(d.js, e, "message");
		char *s2 = m ? jt_dup(d.js, m) : xstrdup("未知错误");

		snprintf(err, errsz, "%s", s2);
		free(s2);
		free(type);
		jdoc_free(&d);
		return -1;
	}
	free(type);
	a->ttok = a->ptok + a->ctok;
	jdoc_free(&d);
	return 0;
}

/* ---------- Gemini 流 ---------- */

static int gem_feed(stream_acc *a, const char *js, size_t len, char *err, size_t errsz)
{
	jdoc d;
	const jsmntok_t *cand, *parts, *v;
	int i;

	if (jdoc_parse(&d, js, len)) {
		snprintf(err, errsz, "SSE 里的 JSON 解析失败: %s", js);
		return -1;
	}
	v = jo_get(d.js, d.t, "usageMetadata");
	if (v) {
		a->ptok = jt_int(d.js, jo_get(d.js, v, "promptTokenCount"), a->ptok);
		a->ctok = jt_int(d.js, jo_get(d.js, v, "candidatesTokenCount"), a->ctok);
		a->ttok = jt_int(d.js, jo_get(d.js, v, "totalTokenCount"), a->ptok + a->ctok);
	}
	cand = jo_get(d.js, d.t, "candidates");
	if (ja_len(cand) > 0) {
		const jsmntok_t *c0 = ja_get(cand, 0);
		const jsmntok_t *fr = jo_get(d.js, c0, "finishReason");

		if (fr && fr->type == JSMN_STRING) {
			char *s2 = jt_dup(d.js, fr);

			snprintf(a->finish, sizeof a->finish, "%s", s2);
			free(s2);
		}
		parts = jo_get(d.js, jo_get(d.js, c0, "content"), "parts");
		for (i = 0; i < ja_len(parts); i++) {
			const jsmntok_t *p = ja_get(parts, i);
			const jsmntok_t *fc = jo_get(d.js, p, "functionCall");

			if (fc) {
				const jsmntok_t *nm = jo_get(d.js, fc, "name");
				const jsmntok_t *args = jo_get(d.js, fc, "args");
				int idx = a->ntc;
				api_tc *c = tc_at(a, idx);

				if (nm && nm->type == JSMN_STRING) {
					c->name = jt_dup(d.js, nm);
					if (a->on_tool) a->on_tool(a->ud, idx, c->name);
				}
				if (args) bstr_addn(&c->raw, d.js + args->start,
						    (size_t)(args->end - args->start));
				if (!c->id) c->id = xasprintf("call_%d", idx);
				continue;
			}
			v = jo_get(d.js, p, "text");
			if (v && v->type == JSMN_STRING) {
				const jsmntok_t *th = jo_get(d.js, p, "thought");

				if (th && jt_bool(d.js, th, 0)) {
					a->has_reasoning = 1;
					push_str(&a->reasoning, d.js, v, a->on_reasoning, a->ud);
				} else {
					a->has_content = 1;
					push_str(&a->content, d.js, v, a->on_content, a->ud);
				}
			}
		}
	}
	jdoc_free(&d);
	return 0;
}

int sacc_feed(stream_acc *a, const char *js, size_t len, char *err, size_t errsz)
{
	if (a->prov == PROV_ANTHROPIC) return ant_feed(a, js, len, err, errsz);
	if (a->prov == PROV_GEMINI) return gem_feed(a, js, len, err, errsz);
	return oai_feed(a, js, len, err, errsz);
}

int sacc_finish(stream_acc *a)
{
	int i;

	for (i = 0; i < a->ntc; i++) {
		bstr out;

		if (!a->tc[i].id) a->tc[i].id = xasprintf("call_%d", i);
		bstr_init(&out);
		if (a->prov == PROV_OPENAI) /* openai 的 arguments 是转义过的字符串 */
			json_unescape(&out, a->tc[i].raw.s ? a->tc[i].raw.s : "",
				      a->tc[i].raw.len);
		else /* anthropic / gemini 给的本来就是 JSON 文本 */
			bstr_addn(&out, a->tc[i].raw.s ? a->tc[i].raw.s : "", a->tc[i].raw.len);
		a->tc[i].args = out.s ? bstr_steal(&out) : xstrdup("");
	}
	return a->ntc;
}
