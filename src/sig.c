#include "sig.h"

#include <signal.h>
#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include "compat.h"

static volatile int g_int;

/* 每个线程可以绑定到某个对话的取消标志 / 子进程槽；没绑定的（主线程的同步请求）用全局的 */
static _Thread_local volatile int *t_flag;
static _Thread_local volatile uintptr_t *t_child;

#ifdef _WIN32

static volatile LONG_PTR g_child;

static BOOL WINAPI on_ctrl(DWORD type)
{
	if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT) {
		HANDLE h;

		if (g_int) ExitProcess(130); /* 第二下：不收拾了 */
		g_int = 1;
		h = (HANDLE)g_child;
		if (h) TerminateProcess(h, 1);
		return TRUE;
	}
	if (type == CTRL_CLOSE_EVENT) {
		HANDLE h = (HANDLE)g_child;

		if (h) TerminateProcess(h, 1);
		return FALSE;
	}
	return FALSE;
}

void sig_install(void)
{
	SetConsoleCtrlHandler(on_ctrl, TRUE);
}

void sig_child(chtui_child pid)
{
	if (t_child) *t_child = (uintptr_t)pid;
	else g_child = (LONG_PTR)pid;
}

#else

static volatile sig_atomic_t g_pid;

static void on_int(int signo)
{
	(void)signo;
	if (g_int) _exit(130); /* 第二下：不收拾了，直接死 */
	g_int = 1;
	if (g_pid > 0) kill((pid_t)g_pid, SIGTERM);
}

void sig_install(void)
{
	struct sigaction sa;

	sigemptyset(&sa.sa_mask);
	sa.sa_flags = 0; /* 不开 SA_RESTART：要让 read/poll 被打断 */
	sa.sa_handler = on_int;
	sigaction(SIGINT, &sa, NULL);
	/* 往死掉的 curl 里写会收到 SIGPIPE，别让进程没 */
	signal(SIGPIPE, SIG_IGN);
}

void sig_child(chtui_child pid)
{
	if (t_child) *t_child = (uintptr_t)pid;
	else g_pid = pid;
}

#endif

void sig_thread_bind(volatile int *cancel, volatile uintptr_t *child)
{
	t_flag = cancel;
	t_child = child;
}

int sig_hit(void)
{
	if (t_flag) return *t_flag != 0;
	return g_int != 0;
}

void sig_clear(void)
{
	if (t_flag) *t_flag = 0;
	else g_int = 0;
}
