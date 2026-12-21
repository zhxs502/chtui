#include "sec.h"

#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include "compat.h"
#include "json.h"
#include "util.h"

static int (*g_confirm)(const char *msg);
static _Thread_local int t_quiet;

void sec_set_confirm(int (*fn)(const char *msg))
{
	g_confirm = fn;
}

void sec_thread_quiet(int on)
{
	t_quiet = on;
}

/* 目录边界匹配：/a/b 包含 /a/b 和 /a/b/c，但不包含 /a/bc */
static int under(const char *real, const char *root)
{
	size_t n = strlen(root);

	if (!n) return 0;
	if (strncmp(real, root, n)) return 0;
	if (root[n - 1] == '/') return 1;
	return real[n] == '/' || real[n] == 0;
}

int sec_inside(const cfg *cf, const char *real)
{
	int i;

	if (!cf->nroots) return 1; /* 没配沙箱就不管 */
	for (i = 0; i < cf->nroots; i++) {
		char root[4096];

		if (!cf->roots[i] || !*cf->roots[i]) continue;
		if (!realpath(cf->roots[i], root)) continue; /* 根不存在就跳过 */
		if (under(real, root)) return 1;
	}
	return 0;
}

int sec_check_path(const cfg *cf, int inside, const char *real, char *why, size_t whyz)
{
	const char *pol = cf->outside_policy ? cf->outside_policy : "ask";

	if (inside) return 1;
	if (!strcmp(pol, "allow")) return 1;
	if (!strcmp(pol, "ask") && g_confirm && !t_quiet) {
		char *m = xasprintf("要在沙箱外操作：%s\n允许这一次吗？", real);
		int yes = g_confirm(m);

		free(m);
		if (yes) return 1;
		snprintf(why, whyz, "沙箱外操作被拒绝：%s", real);
		return 0;
	}
	snprintf(why, whyz, "在沙箱外（策略 %s），拒绝：%s", pol, real);
	return 0;
}

char *sec_shell_check(const cfg *cf, const char *cmd)
{
	int i;

	for (i = 0; i < cf->ndeny; i++) {
		if (cf->deny[i] && *cf->deny[i] && strstr(cmd, cf->deny[i]))
			return xasprintf("命令里出现了黑名单片段「%s」，拒绝执行", cf->deny[i]);
	}
	return NULL;
}

void sec_audit(const cfg *cf, const char *name, const char *args, const char *path,
	       int inside, int force, int ok, const char *guard, long ms)
{
	char full[4096];
	FILE *f;
	bstr b;

	if (!cf->audit || !*cf->audit) return;
	if (!force && inside && !cf->audit_inside) return;

	if (chtui_path_abs(cf->audit))
		snprintf(full, sizeof full, "%s", cf->audit);
	else
		snprintf(full, sizeof full, "%s/%s", cf->bindir ? cf->bindir : ".", cf->audit);

	f = fopen(full, "ab");
	if (!f) return;

	bstr_init(&b);
	bstr_addf(&b, "{\"t\":\"tool\",\"ts\":%ld,\"name\":", (long)time(NULL));
	jw_str(&b, name ? name : "");
	bstr_adds(&b, ",\"path\":");
	if (path)
		jw_str(&b, path);
	else
		bstr_adds(&b, "null");
	bstr_addf(&b, ",\"inside\":%s,\"ok\":%s,\"guard\":", inside ? "true" : "false",
		  ok ? "true" : "false");
	jw_str(&b, guard ? guard : "-");
	bstr_addf(&b, ",\"ms\":%ld,\"args\":", ms);
	{
		size_t n = args ? strlen(args) : 0;
		char *t;

		if (n > 400) n = 400; /* 别把整个文件内容写进审计 */
		t = xstrndup(args ? args : "", n);
		bstr_addc(&b, '"');
		json_escape(&b, t);
		bstr_addc(&b, '"');
		free(t);
	}
	bstr_adds(&b, "}\n");
	fwrite(b.s, 1, b.len, f);
	fclose(f);
	bstr_free(&b);
}