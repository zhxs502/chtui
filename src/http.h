#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>
#include <stdio.h>

#include "cfg.h"
#include "compat.h"
#include "util.h"

typedef struct {
	chtui_child pid; /* POSIX: pid；Windows: 进程 HANDLE */
	FILE *out;       /* curl 的 stdout */
	int body_fd, err_fd;
	char bodypath[512];
	char errpath[512];
	int live;
} http_conn;

/* 起一个 curl POST。成功返回 0；失败写 err 并返回 -1 */
int http_open(http_conn *c, const cfg *cf, const char *body, size_t blen, char *err,
	      size_t errsz);

/* 读一块；0 表示 EOF，-1 出错 */
long http_read(http_conn *c, void *buf, size_t n);

/* 收尾：等子进程退出，返回 curl 退出码（-1 表示异常）。
 * 有 stderr 输出时写进 err */
int http_close(http_conn *c, char *err, size_t errsz);

void http_abort(http_conn *c); /* 中断（杀子进程） */

/* 同步 GET，把响应体读进 malloc 出来的 *out。成功返回 0；任何失败（非 2xx、超时、网络）
 * 返回 -1 并把原因写进 err。cf 用当前生效那家的鉴权头和自定义 headers。 */
int http_get_text(const cfg *cf, const char *url, bstr *out, char *err, size_t errsz);

#endif
