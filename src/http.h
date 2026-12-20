#ifndef HTTP_H
#define HTTP_H

#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

#include "cfg.h"

typedef struct {
	pid_t pid;
	FILE *out; /* curl 的 stdout */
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

void http_abort(http_conn *c); /* 中断（kill 子进程） */

#endif