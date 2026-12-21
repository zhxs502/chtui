#ifndef SIG_H
#define SIG_H

#include "compat.h"

/* ^C 不直接杀进程：只置位 + 杀掉当前子进程（curl / shell），
 * 让主流程正常收尾（删临时文件、回滚没落盘的消息）。
 * 第二下 ^C 才真死。 */
void sig_install(void);
void sig_child(chtui_child pid); /* 记录当前要杀的子进程；0/NULL = 没有 */
int sig_hit(void);               /* 这一轮被打断了吗 */
void sig_clear(void);

/* 后台对话线程：把中断标记和“当前子进程”绑到这个对话自己的字段上，
 * 这样 /cancel 能在主线程里取消某一个对话而不影响别的线程。传 NULL 解绑。 */
void sig_thread_bind(volatile int *cancel, volatile uintptr_t *child);

#endif
