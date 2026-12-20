#ifndef TEXT_H
#define TEXT_H

#include <stddef.h>
#include <stdint.h>

#include "util.h"

/* UTF-8：解一个字符，返回吃掉的字节数；坏字节当 U+FFFD 吃 1 字节 */
int u8_decode(const char *s, size_t n, uint32_t *cp);
int u8_width(uint32_t cp); /* 显示列数；控制/不可显示 → 0 */
int u8_len(const char *s); /* 字符数，不是字节数 */
size_t u8_prev(const char *s, size_t i); /* i 前面那个字符的起始字节 */

/* ---- 样式位 ---- */
#define RS_REASON 0x0001 /* 推理段 */
#define RS_TOOL 0x0002
#define RS_NOTICE 0x0004
#define RS_USER 0x0008
#define RS_TEXT 0x0010
#define RS_BOLD 0x0020
#define RS_ITAL 0x0040
#define RS_CODE 0x0080  /* 行内代码 / 代码块 */
#define RS_H1 0x0100
#define RS_H2 0x0200
#define RS_H3 0x0400
#define RS_QUOTE 0x0800
#define RS_STRIKE 0x1000
#define RS_LINK 0x2000
#define RS_MARK 0x4000 /* 表格边框 */
#define RS_DIM 0x8000

/* 一段同样式的字符 */
typedef struct {
	char *s;
	int st;
} run;

/* 一行（折行前是逻辑行，折行后是显示行） */
typedef struct {
	run *r;
	int n, cap;
} mline;

void mline_init(mline *l);
void mline_free(mline *l);
void mline_push(mline *l, const char *s, size_t n, int st);
void mline_addto(mline *dst, const mline *src);
int mline_width(const mline *l);

typedef struct md_state md_state;

/* 整段对话：逻辑行 + 按宽度折好的显示行。宽度变了就 rewrap */
typedef struct {
	mline *log;
	int nlog, caplog;
	mline *disp;
	int ndisp, capdisp;
	int width;
	int dirty;
	md_state *md;   /* 流式 markdown 状态 */
	bstr plain;     /* 非 markdown 通道还没成行的残余 */
	int plain_st;   /* 那段残余属于哪个通道 */
} transcript;

void tr_init(transcript *t, int width);
void tr_free(transcript *t);
void tr_add(transcript *t, const char *s, size_t n, int st);
void tr_rewrap(transcript *t);
void tr_clear(transcript *t);
void tr_flush(transcript *t); /* 收尾：把没换行的残余、没画完的表格吐出来 */

/* 兼容老调用点 */
enum { ST_TEXT = RS_TEXT, ST_REASON = RS_REASON, ST_TOOL = RS_TOOL, ST_NOTICE = RS_NOTICE,
       ST_USER = RS_USER, ST_SYS = RS_TEXT };

#endif