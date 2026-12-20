#ifndef HASH_H
#define HASH_H

#include <stddef.h>
#include <stdint.h>

/* 超过这个长度 digest.h 的 sha256 长度位会出错（2^29 = 512MiB） */
#define HASH_SHA256_MAX ((size_t)0x1FFFFFFF)

void hash_tohex(const uint8_t *d, size_t n, char *out);  /* out 至少 2n+1 */
char *hash_hexdup(const uint8_t *d, size_t n);

int hash_sha256(const void *buf, size_t len, uint8_t out[32]);
int hash_sha384(const void *buf, size_t len, uint8_t out[48]);
int hash_sha512(const void *buf, size_t len, uint8_t out[64]);

/* 读文件求 sha256；*len 回填文件大小。返回 0 成功，-1 读失败，-2 太大 */
int hash_file(const char *path, uint8_t out[32], size_t *len);

/* 跑一遍内嵌向量；失败返回 0 并写 err。成功返回 1 */
int hash_selftest(char *err, size_t errsz);

#endif