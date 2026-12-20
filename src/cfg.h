#ifndef CFG_H
#define CFG_H

#include <stddef.h>

#define CFG_MAX_HEADERS 16
#define CFG_MAX_TOOLS 16
#define CFG_MAX_ROOTS 16
#define CFG_MAX_DENY 16

typedef struct {
	/* api */
	char *provider; /* openai | anthropic | gemini */
	char *url, *model, *key, *key_env;
	int stream, timeout;
	int max_tokens;
	char *headers[CFG_MAX_HEADERS];
	int nheaders;
	char *params; /* 原样的 {...}，直接摊进请求体 */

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
 * 返回 0 成功，-1 失败（cfg->err 有话说） */
int cfg_load(cfg *c, const char *bindir);
void cfg_free(cfg *c);

char *cfg_bindir(void); /* 由 /proc/self/exe 推出，失败退 argv0 的目录 */
const char *cfg_apikey(const cfg *c);

/* 实际请求地址：优先 api.url，空的话按 provider 拼一个默认的（返回 malloc） */
char *cfg_url(const cfg *c);

#endif