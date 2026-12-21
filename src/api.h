#ifndef API_H
#define API_H

#include <stddef.h>

#include "cfg.h"
#include "util.h"

typedef struct {
	char *role;
	char *content;      /* 带 tool_calls 时可以是 NULL */
	char *tool_calls;   /* 原样 JSON 数组文本，直接摊进请求体 */
	char *tool_call_id; /* role=tool 时指向哪次调用 */
	char *name;         /* role=tool 时的工具名（gemini 要求） */
	char *images;       /* 原样 JSON 数组文本：["data:image/png;base64,..."]，没有就是 NULL */
} msg;

typedef struct {
	char *content;
	char *reasoning;
	char *tool_calls; /* 成品 JSON 数组文本，没有就是 NULL */
	long ptok, ctok, ttok;
	long ms;
	int truncated; /* finish_reason == "length" */
	int prov;
	char *model;
} api_reply;

void msg_free(msg *m);
msg msg_make(const char *role, const char *content);

enum { PROV_OPENAI = 0, PROV_ANTHROPIC = 1, PROV_GEMINI = 2 };
int api_provider(const cfg *cf);

/* 拼请求体。openai 的 params 原样摊在顶层（重复键后者生效） */
void api_build_request(bstr *out, const cfg *cf, const msg *msgs, int n, int stream);

/* 解析非流式响应；成功 0，失败 -1 并写 err */
int api_parse_completion(const char *js, size_t len, api_reply *r, char *err, size_t errsz);

/* 按 §2.4 的三段 fallback 抠错误信息；没有错误返回 NULL */
char *api_extract_error(const char *js, size_t len);

void api_reply_free(api_reply *r);

/* ---------- 流式累积 ---------- */

#define API_MAX_TC 16

typedef struct {
	bstr raw;   /* arguments 的原始转义片段，最后统一 unescape 一次 */
	char *args; /* 收尾后的成品 JSON 字符串 */
	char *id, *name;
} api_tc;

typedef struct {
	bstr content, reasoning;
	int has_content, has_reasoning;
	api_tc tc[API_MAX_TC];
	int ntc;
	int last_idx;
	char finish[32];
	int prov; /* 流格式按这个走 */
	long ptok, ctok, ttok;
	char *model;
	/* 增量回调，可为 NULL */
	void (*on_content)(void *ud, const char *s, size_t n);
	void (*on_reasoning)(void *ud, const char *s, size_t n);
	void (*on_tool)(void *ud, int idx, const char *name);
	void *ud;
} stream_acc;

void sacc_init(stream_acc *a);
void sacc_free(stream_acc *a);

/* 喂一个 data: 载荷（一个完整 JSON chunk）。返回 0 正常，-1 出错 */
int sacc_feed(stream_acc *a, const char *js, size_t len, char *err, size_t errsz);

/* 收尾：把 tool arguments 的转义串 unescape 成成品。返回 tool_calls 个数 */
int sacc_finish(stream_acc *a);

/* 把累积到的工具调用拼成 API 认的 tool_calls 数组文本；没有就返回 NULL */
char *seq_tool_calls(stream_acc *a);

#endif