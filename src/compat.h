#ifndef COMPAT_H
#define COMPAT_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <time.h>

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef _CRT_SECURE_NO_WARNINGS
#define _CRT_SECURE_NO_WARNINGS
#endif
#include <windows.h>
#include <io.h>
#include <direct.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <share.h>
#include <process.h>
#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
typedef HANDLE chtui_child;
#ifndef STDIN_FILENO
#define STDIN_FILENO 0
#define STDOUT_FILENO 1
#define STDERR_FILENO 2
#endif
#ifndef O_BINARY
#define O_BINARY _O_BINARY
#endif
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISDIR
#define S_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#endif
#else
#include <unistd.h>
#include <sys/types.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <pthread.h>
#ifndef O_BINARY
#define O_BINARY 0
#endif
typedef pid_t chtui_child;
#endif

/* 一把全局递归锁：保护对话状态和各个对话的 transcript（允许重入，省得死锁） */
void chtui_lock(void);
void chtui_unlock(void);

long chtui_now_ms(void);
int chtui_path_abs(const char *p);
char *chtui_bindir(void);
char *chtui_realpath(const char *p, char *out);
int chtui_mkstemp(char *tmpl);
int chtui_rename_replace(const char *from, const char *to);
int chtui_fsync(int fd);
struct tm *chtui_localtime_r(const time_t *t, struct tm *out);
long chtui_getline(char **lineptr, size_t *n, FILE *fp);
void chtui_sleep_ms(int ms);

#ifdef _WIN32
#define mkstemp(t) chtui_mkstemp(t)
#define rename(a, b) chtui_rename_replace((a), (b))
#define fsync(fd) chtui_fsync(fd)
#define localtime_r(t, out) chtui_localtime_r((t), (out))
#define getline chtui_getline
#define realpath(p, out) chtui_realpath((p), (out))
#define fchmod(fd, m) (0)
#define mkdir(p, m) _mkdir(p)
#endif

#endif
