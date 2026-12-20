/* digest.h 自己 typedef uint8_t/uint64_t，先关掉，用 stdint.h 的 */
#define SHA_TYPES_DEFINED

#include <stdint.h>

#define DIGEST_IMPLEMENTATION
#include "../vendor/digest.h"

#include "hash.h"
#include "util.h"

static const uint8_t one_byte = 0;

void hash_tohex(const uint8_t *d, size_t n, char *out)
{
	static const char hx[] = "0123456789abcdef";
	size_t i;

	for (i = 0; i < n; i++) {
		out[i * 2] = hx[d[i] >> 4];
		out[i * 2 + 1] = hx[d[i] & 15];
	}
	out[n * 2] = 0;
}

char *hash_hexdup(const uint8_t *d, size_t n)
{
	char *p = xmalloc(n * 2 + 1);

	hash_tohex(d, n, p);
	return p;
}

int hash_sha256(const void *buf, size_t len, uint8_t out[32])
{
	uint32_t h[8];
	int i;

	if (len > HASH_SHA256_MAX) return -2;
	if (digest_sha256((uint8_t *)(len ? buf : (const void *)&one_byte), (uint32_t)len, h))
		return -1;
	for (i = 0; i < 8; i++) {
		out[i * 4 + 0] = (uint8_t)(h[i] >> 24);
		out[i * 4 + 1] = (uint8_t)(h[i] >> 16);
		out[i * 4 + 2] = (uint8_t)(h[i] >> 8);
		out[i * 4 + 3] = (uint8_t)h[i];
	}
	return 0;
}

int hash_sha384(const void *buf, size_t len, uint8_t out[48])
{
	uint64_t h[6];
	int i, j;

	if (digest_sha384((uint8_t *)(len ? buf : (const void *)&one_byte), (uint64_t)len, h))
		return -1;
	for (i = 0; i < 6; i++)
		for (j = 0; j < 8; j++) out[i * 8 + j] = (uint8_t)(h[i] >> ((7 - j) * 8));
	return 0;
}

int hash_sha512(const void *buf, size_t len, uint8_t out[64])
{
	uint64_t h[8];
	int i, j;

	if (digest_sha512((uint8_t *)(len ? buf : (const void *)&one_byte), (uint64_t)len, h))
		return -1;
	for (i = 0; i < 8; i++)
		for (j = 0; j < 8; j++) out[i * 8 + j] = (uint8_t)(h[i] >> ((7 - j) * 8));
	return 0;
}

int hash_file(const char *path, uint8_t out[32], size_t *len)
{
	FILE *f = fopen(path, "rb");
	bstr b;
	char buf[65536];
	size_t n;

	if (!f) return -1;
	bstr_init(&b);
	while ((n = fread(buf, 1, sizeof buf, f)) > 0) bstr_addn(&b, buf, n);
	if (ferror(f)) {
		fclose(f);
		bstr_free(&b);
		return -1;
	}
	fclose(f);
	if (b.len > HASH_SHA256_MAX) {
		bstr_free(&b);
		return -2;
	}
	n = hash_sha256(b.s, b.len, out) ? (size_t)-1 : b.len;
	bstr_free(&b);
	if (len) *len = n;
	return n == (size_t)-1 ? -1 : 0;
}

/* ---- 自检 ---- */

/* 固定图案：byte i = (i*37+11) & 255，期望值由 coreutils 生成 */
static void selftest_buf(uint8_t *p, size_t n)
{
	size_t i;

	for (i = 0; i < n; i++) p[i] = (uint8_t)((i * 37 + 11) & 255);
}

static const struct {
	size_t len;
	const char *sha256;
} kvec[] = {
	{0, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855"},
	{1, "e7cf46a078fed4fafd0b5e3aff144802b853f8ae459a4f0c14add3314b7cc3a6"},
	{55, "2900465fcb533e05a158fd2b3be0e5e3b03740d83060aa3580e0d98a96bf2384"},
	{56, "31454ff48ef36af2f08fd511bdc37d9d5855ac23e992e5ff5445cb6b7674a674"},
	{63, "5f6401b96532c36de4e65beec0409b69b1d181864c8009b7a04f43e5d56350d1"},
	{64, "94eb5de4943613fd048dc93393ab06877405faa39c11f53e9386083339833e7e"},
	{111, "aeca4f5a02aead30b044df2ce00b97f2f4874c25352eaa1916a1831819dcc3dd"},
	{112, "cec7a189fcea0a38f025f11208b1bd2b12ec291ff00ec5448a325c5c8db0c7ac"},
	{119, "b0dc41b1a384e2f1203f0351b38fbeaafceef577ce1191d5bfc25da39f721eae"},
	{120, "5df24dd802ac26132ce608dcb5f09841eef039ee0f152acf98d26d17fe4e88e6"},
	{127, "0fe729ff19257bd6fec853acc2ea355f6b34b58e6c0f684c3e188fcdfcd9baae"},
	{128, "0aedd4856f8eba0963627336ad5144a9a7dbe12498e6066f0165fc97d8ddee4c"},
	{1000, "57799de80e3dd6e2ac4d40c41a150d1662f7f87d0d994776a2fdc37c39b0ea4e"},
};

int hash_selftest(char *err, size_t errsz)
{
	static uint8_t buf[4096];
	uint8_t h[64];
	char hex[129];
	size_t i;

	/* sha256 / sha512 / sha384 标准向量 "abc" */
	if (hash_sha256("abc", 3, h)) {
		snprintf(err, errsz, "sha256 调用失败");
		return 0;
	}
	hash_tohex(h, 32, hex);
	if (strcmp(hex, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad")) {
		snprintf(err, errsz, "sha256(\"abc\") 不符：%s", hex);
		return 0;
	}
	if (hash_sha512("abc", 3, h)) {
		snprintf(err, errsz, "sha512 调用失败");
		return 0;
	}
	hash_tohex(h, 64, hex);
	if (strcmp(hex, "ddaf35a193617abacc417349ae20413112e6fa4e89a97ea2"
			"0a9eeee64b55d39a2192992a274fc1a836ba3c23a3feebbd"
			"454d4423643ce80e2a9ac94fa54ca49f")) {
		snprintf(err, errsz, "sha512(\"abc\") 不符：%s", hex);
		return 0;
	}
	if (hash_sha384("abc", 3, h)) {
		snprintf(err, errsz, "sha384 调用失败");
		return 0;
	}
	hash_tohex(h, 48, hex);
	if (strcmp(hex, "cb00753f45a35e8bb5a03d699ac65007272c32ab0eded163"
			"1a8b605a43ff5bed8086072ba1e7cc2358baeca134c825a7")) {
		snprintf(err, errsz, "sha384(\"abc\") 不符：%s", hex);
		return 0;
	}

	/* padding 边界：期望值来自 coreutils/Python hashlib */
	for (i = 0; i < sizeof kvec / sizeof kvec[0]; i++) {
		selftest_buf(buf, kvec[i].len);
		if (hash_sha256(buf, kvec[i].len, h)) {
			snprintf(err, errsz, "sha256 长度 %zu 调用失败", kvec[i].len);
			return 0;
		}
		hash_tohex(h, 32, hex);
		if (strcmp(hex, kvec[i].sha256)) {
			snprintf(err, errsz, "sha256 长度 %zu 不符\n  得到 %s\n  应为 %s", kvec[i].len, hex,
				kvec[i].sha256);
			return 0;
		}
	}

	/* 超长拒绝（不能真分配 512MiB，只测边界判断） */
	if (hash_sha256(NULL, HASH_SHA256_MAX + 1, h) != -2) {
		snprintf(err, errsz, "超过 512MiB 的长度没有被拒绝");
		return 0;
	}
	return 1;
}