#include "sig.h"

#include <signal.h>
#include <unistd.h>

static volatile sig_atomic_t g_int;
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

void sig_child(pid_t pid)
{
	g_pid = pid;
}

int sig_hit(void)
{
	return g_int != 0;
}

void sig_clear(void)
{
	g_int = 0;
}