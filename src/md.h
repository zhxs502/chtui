#ifndef MD_H
#define MD_H

#include <stddef.h>

#include "text.h"

/* 把流式 markdown 拆成带样式的逻辑行。
 * 只在遇到换行时才解析一行（跟模型吐字的节奏一致），最后再 flush。 */

typedef void (*md_emit_fn)(void *ud, const mline *ln);

md_state *md_new(int width);
void md_free(md_state *m);
void md_set_width(md_state *m, int width);
void md_reset(md_state *m);
void md_feed(md_state *m, const char *s, size_t n, md_emit_fn emit, void *ud);
void md_flush(md_state *m, md_emit_fn emit, void *ud);

/* 单独解析一整行（自检用） */
void md_parse_line(md_state *m, const char *line, size_t n, md_emit_fn emit, void *ud);

#endif