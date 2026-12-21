#ifndef CFG_H
#define CFG_H

#include <stddef.h>

#define CFG_MAX_HEADERS 16
#define CFG_MAX_TOOLS 16
#define CFG_MAX_ROOTS 16
#define CFG_MAX_DENY 16
#define CFG_MAX_PROVIDERS 16
#define CFG_MAX_MODELS 256

/* 一个供应商：协议类型 + 地址 + 密钥 + 模型清单 */
typedef struct {
	char *name;      /* 显示名，也是 models.json 里的键 */
	char *type;      /* openai | anthropic | gemini */
	char *url;       /* 完整的对话接口地址；空 = 用 type 的默认地址 */
	char *models_url;/* 拉模型列表的地址；空 = 从 url 推 */
	char *key, *key_env;
	char *params;
	int stream, timeout, max_tokens;
	char *headers[CFG_MAX_HEADERS];
	int nheaders;
	char **models;
	int nmodels;
} provider;

typedef struct {
	/* api —— 当前生效的那一家（切换供应商时由 cfg_apply_provider 填） */
	char *provider; /* 协议：openai | anthropic | gemini */
	char *url, *model, *key, *key_env;
	int stream, timeout;
	int max_tokens;
	char *headers[CFG_MAX_HEADERS];
	int nheaders;
	char *params; /* 原样的 {...}，直接摊进请求体 */

	/* 多供应商 / 模型 / 思考强度 */
	provider *provs;
	int nprovs;
	int cur_pi;        /* 当前供应商在 provs 里的下标 */
	char *thinking;    /* auto | off | low | medium | high */

	/* prompt */
	char *system, *system_file;
	char *system_dir;      /* 这个目录下所有 *.md 按文件名顺序拼进来 */
	char *sys_override;    /* 非空就整个盖掉上面的 */
	char *sys_override_file;

	/* shell */
	char *shell_bin, *shell_prefix;
	int shell_timeout;
	size_t shell_max_out;

	/* tools */
	char *tools[CFG_MAX_TOOLS];
	int ntools;
	char *schema_file; /* 覆盖内置工具提示词的 JSON 文件；空 = 用内置 */
	int max_rounds;
	size_t read_slice, read_max;
	size_t read_image_max; /* 图片文件的上限（默认 5MB） */

	/* context */
	double compact_at;
	int keep_recent_tokens;
	int ctx_limit; /* 模型的上下文长度，拿不到就用这个估 */
	char *summary_model;

	/* session */
	char *session_dir;

	/* security */
	char *roots[CFG_MAX_ROOTS];
	int nroots;
	char *outside_policy;
	char *deny[CFG_MAX_DENY];
	int ndeny;
	int audit_inside;
	char *audit;

	/* ui */
	int show_reasoning, throttle_ms;

	/* 运行时 */
	char *bindir;
	char *path; /* config.json 的完整路径 */
} cfg;

/* 解析 <bindir>/config.json；文件不存在就写一份默认模板再解析。
 * 返回 0 成功，-1 失败 */
int cfg_load(cfg *c, const char *bindir);
void cfg_free(cfg *c);

char *cfg_bindir(void); /* 可执行文件所在目录（Windows 下是 D:/x/y 这种正斜杠形式） */
const char *cfg_apikey(const cfg *c);

/* 实际请求地址：优先 api.url，空的话按 provider 拼一个默认的（返回 malloc） */
char *cfg_url(const cfg *c);

/* ---- 多供应商 / 多模型 ---- */

/* 把 provs[idx] 设为当前供应商，并套用它的 url/key/headers/params 等到运行时字段。
 * model 为 NULL 或空串 → 用该供应商模型清单里的第一个（清单为空则空串）。
 * 返回 0 成功，-1 下标越界 */
int cfg_apply_provider(cfg *c, int idx, const char *model);

/* 当前供应商的“拉取模型列表”地址（malloc）。按协议从 url 推，或用 models_url */
char *cfg_models_url(const cfg *c);

/* 把各家的模型清单写到 <bindir>/models.json（覆盖旧的） */
int cfg_save_models(const cfg *c);

/* 思考强度的合法值：auto / off / low / medium / high */
int cfg_thinking_ok(const char *s);

#endif
