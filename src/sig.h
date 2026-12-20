#ifndef SIG_H
#define SIG_H

#include <sys/types.h>

/* ^C 不直接杀进程：只置位 + 杀掉当前子进程（curl / shell），
 * 让主流程正常收尾（删临时文件、回滚没落盘的消息）。
 * 第二下 ^C 才真死。 */
void sig_install(void);
void sig_child(pid_t pid); /* 记录当前要杀的子进程，0 = 没有 */
int sig_hit(void);         /* 这一轮被打断了吗 */
void sig_clear(void);

#endif