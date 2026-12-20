#ifndef JSON_H
#define JSON_H

#include <stddef.h>

#include "util.h"

/* 全局配置必须一致：json.c 里是完整实现，其他 TU 只要声明。
 * json.c 先 include jsmn.h（此时 JSMN_H 已定义），下面这段就只剩宏定义。 */
#define JSMN_STRICT
#define JSMN_PARENT_LINKS
#ifndef JSMN_H
#define JSMN_HEADER
#endif
#include "jsmn.h"

/* 解析结果：自己持有一份原文副本，token 的 start/end 才有意义 */
typedef struct {
	char *js;
	size_t jslen;
	jsmntok_t *t;
	int n;
} jdoc;

int jdoc_parse(jdoc *d, const char *js, size_t len);
void jdoc_free(jdoc *d);

const jsmntok_t *jt_skip(const jsmntok_t *t); /* 跳过整棵子树 */
int jt_is(const jsmntok_t *t, jsmntype_t ty);
int jt_eq(const char *js, const jsmntok_t *t, const char *lit);
char *jt_dup(const char *js, const jsmntok_t *t); /* unescape 后的副本 */
long jt_int(const char *js, const jsmntok_t *t, long def);
double jt_num(const char *js, const jsmntok_t *t, double def);
int jt_bool(const char *js, const jsmntok_t *t, int def);

const jsmntok_t *jo_get(const char *js, const jsmntok_t *obj, const char *key);
const jsmntok_t *ja_get(const jsmntok_t *arr, int i);
int ja_len(const jsmntok_t *arr);

void json_escape(bstr *b, const char *s); /* 不含外层引号 */
void json_unescape(bstr *b, const char *s, size_t n);
void jw_str(bstr *b, const char *s); /* 含外层引号 */
void jw_kv(bstr *b, const char *k, const char *v); /* "k":"v"，自动补逗号 */

#endif