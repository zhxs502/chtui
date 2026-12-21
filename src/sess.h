#ifndef SESS_H
#define SESS_H

#include <stddef.h>
#include <time.h>

#include "api.h"
#include "cfg.h"

/* 会话里的一条消息：比 api 的 msg 多两样「只用来显示/回溯」的东西。
 * reasoning 永远不写进请求体（喂回去只会让模型自说自话）。 */
typedef struct {
	char *role, *content, *reasoning;
	char *tool_calls; /* 原样 JSON 数组文本 */
	char *tool_call_id, *name;
	char *images; /* 原样 JSON 数组文本：["data:image/png;base64,..."] */
	long line; /* 在原文件里的行号，从 1 起；regen 用 */
} smsg;

/* 一条 compact 事件：把原消息数组的 [from, to) 换成 summary */
typedef struct {
	int from, to;
	char *summary;
} compact_ev;

/* 会话清单里的一项（/resume 的选择列表用） */
typedef struct {
	char *id, *path, *title, *model, *parent;
	time_t mtime;
} sess_info;

typedef struct {
	char *dir, *path, *id, *parent;
	char *title; /* 第一句用户输入，当显示名用 */
	bstr head;   /* head 行先攒着，真有消息了才落盘 */
	int fd; /* -1 = 只在内存里，不落盘（--ask 用） */
	smsg *m;
	int n, cap;
	long ptok, ctok, ttok, ms_total;
	long last_prompt; /* 上一轮实测的输入 token，auto-compact 用它 */
	long nlines;
	compact_ev cm; /* 只有最后一次生效；from/to 永远是原始下标 */
	int has_cm; /* 文件里已写了多少行（head 算 1） */
} sess;

/* dir 为 NULL → 纯内存会话。sys 只用来算 head 里的 sys_sha */
sess *sess_create(const char *dir, const char *parent, const cfg *cf, const char *sys);

/* 读一个 .jsonl。坏行报行号返回 NULL；夹在里面的残尾行只警告 */
sess *sess_load(const char *path, char *err, size_t errsz);
void sess_free(sess *s);

/* dir 下按 id / id 前缀 / "last" 找文件；返回 malloc 的路径，找不到 NULL */
char *sess_find(const char *dir, const char *key);
/* 最近改过的、但不是 skip 那个（给 /resume 不带参数用） */
char *sess_find_other(const char *dir, const char *skip);

/* 扫一遍会话目录，按修改时间倒序。调用方用 sess_scan_free 释放 */
sess_info *sess_scan(const char *dir, int *n);
void sess_scan_free(sess_info *v, int n);
void sess_list(const char *dir);
char *sess_list_text(const char *dir); /* 同上，返回 malloc 的文本 */

int sess_add(sess *s, const smsg *m);      /* 追加一条消息：入内存 + 立刻落盘 */
int sess_add_soft(sess *s, const smsg *m); /* 只入内存（line=0），等 commit */
int sess_commit(sess *s);                  /* 把 line=0 的按顺序落盘 */
void sess_drop_pending(sess *s);           /* 丢掉还没落盘的尾部消息（^C 回滚） */
int sess_meta(sess *s, long ptok, long ctok, long ttok, long ms);

/* 追加一条 compact 事件并让它生效 */
int sess_compact_add(sess *s, int from, int to, const char *summary, long tokens_before);

/* fork：把前 upto 条消息（upto<0 = 全部）连同之前的 compact 事件拷进新会话 */
sess *sess_fork(const sess *src, int upto, const cfg *cf, char *err, size_t errsz);

/* regen：把文件截断到第 nth 个 user 消息之前（nth 从 0 起）。
 * 会先备份成 <path>.bak-<ts>。成功返回那句原文（malloc），失败 NULL */
char *sess_regen(sess *s, int nth, char *err, size_t errsz);

/* 估算一组消息的 token（没有分词器，按字节粗估） */
long sess_est_tokens(const sess *s, int from, int to);

/* 转成 api 要的数组（不含 system）。调用方负责 msg_free 每一条 */
msg *sess_to_msgs(const sess *s, int *n);

/* 最后一条消息是不是 assistant（用来判断该不该继续等工具结果） */
const smsg *sess_last(const sess *s);

#endif
