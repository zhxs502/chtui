#ifndef SEC_H
#define SEC_H

#include <stddef.h>

#include "cfg.h"

/* 沙箱外操作时用来问用户；返回 1 允许。没装 = 一律拒绝 */
void sec_set_confirm(int (*fn)(const char *msg));
/* 后台对话线程调用：没有人在看这个对话的输出，需要确认的沙箱外操作一律拒绝 */
void sec_thread_quiet(int on);

/* real 是已经 realpath 过的绝对路径。1 = 在沙箱内（或没配沙箱） */
int sec_inside(const cfg *cf, const char *real);

/* 按 outside_policy 决定放不放行。返回 1 允许，0 拒绝并写 why */
int sec_check_path(const cfg *cf, int inside, const char *real, char *why, size_t whyz);

/* shell 命令是不是踩了静态 deny_patterns。放行返回 NULL，否则返回理由（malloc）。
 * 说明：这是限位不是沙箱 —— 前缀/黑名单挡不住 python -c "os.remove(...)"。 */
char *sec_shell_check(const cfg *cf, const char *cmd);

/* 记一行审计。force=1 无条件写；否则只有「沙箱外」或配了 audit_inside_roots 才写 */
void sec_audit(const cfg *cf, const char *name, const char *args, const char *path,
	       int inside, int force, int ok, const char *guard, long ms);

#endif