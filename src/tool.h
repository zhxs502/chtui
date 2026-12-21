#ifndef TOOL_H
#define TOOL_H

#include <stddef.h>
#include <stdint.h>

#include "cfg.h"
#include "util.h"

typedef struct {
	int ok;
	char *out;   /* 给模型看的文本 */
	char *note;  /* 给界面/审计看的一行摘要 */
	char *guard; /* 守卫结果：hash_ok / new / no_guard / mismatch / - */
	char *path;  /* 涉及的文件（shell 没有） */
	int inside;  /* 在沙箱内吗；1 = 是 */
	int audit;   /* 这次要不要强制记审计（拒绝/沙箱外） */
	char *images; /* 图片：原样 JSON 数组文本（data URL），没有就是 NULL */
} tool_res;

/* 把启用工具的描述拼成请求体里的 "tools":[...]（不含外层 tools 键） */
void tool_schema(bstr *b, const cfg *cf, int prov); /* prov: 0 openai 1 anthropic 2 gemini */

/* 内置（或被 schema_file 覆盖后）的工具提示词，带缩进的 JSON，可直接存成 schema_file */
char *tool_schema_pretty(const cfg *cf);

void tool_init(void); /* 清空守卫表 */
int tool_run(const cfg *cf, const char *name, const char *args, tool_res *r);
void tool_res_free(tool_res *r);

/* 守卫表（自检要摸） */
int guard_count(void);
int guard_lookup(const char *path, uint8_t sha[32]);
void guard_put(const char *path, const uint8_t sha[32], size_t size, long mtime_ns);

#endif