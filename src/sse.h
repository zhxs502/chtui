#ifndef SSE_H
#define SSE_H

#include <stddef.h>

#include "util.h"

/* 一个 SSE 事件 */
typedef struct {
	const char *event; /* 可能为 NULL */
	const char *data;  /* 多行 data: 已按规范用 \n 拼接 */
	size_t datalen;
} sse_ev;

/* 回调返回 1 表示停止（比如收到 [DONE]），0 继续，-1 表示出错 */
typedef int (*sse_cb)(void *ud, const sse_ev *ev);

typedef struct {
	bstr pending; /* 还没成行的残余 */
	bstr data;
	char *event;
	int has_data;
	int stopped;
} sse_parser;

void sse_parser_init(sse_parser *p);
void sse_parser_free(sse_parser *p);

/* 喂字节，逐事件回调。返回 0 正常，1 回调叫停，-1 出错 */
int sse_parser_feed(sse_parser *p, const char *buf, size_t n, sse_cb cb, void *ud);

/* 流结束时把最后没换行的残余也处理掉 */
int sse_parser_finish(sse_parser *p, sse_cb cb, void *ud);

#endif