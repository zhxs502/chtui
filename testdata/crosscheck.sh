#!/bin/sh
# 拿 coreutils 的 sha256sum 对拍 chtui --hash，200 组随机长度。
# 用法：sh testdata/crosscheck.sh [组数]
set -e
cd "$(dirname "$0")/.."
BIN=./chtui
N=${1:-200}
T=${TMPDIR:-/tmp}
f="$T/crosscheck.$$"
trap 'rm -f "$f"' EXIT

[ -x "$BIN" ] || { echo "先 make"; exit 1; }

i=0
fail=0
while [ "$i" -lt "$N" ]; do
	# 长度 0..70000 随机；含边界附近的值
	case "$i" in
	0) len=0 ;; 1) len=1 ;; 2) len=55 ;; 3) len=56 ;; 4) len=63 ;;
	5) len=64 ;; 6) len=119 ;; 7) len=120 ;; 8) len=127 ;; 9) len=128 ;;
	*) len=$(( (i * 3571 + 12345) % 70000 )) ;;
	esac
	head -c "$len" /dev/urandom > "$f"
	got=$("$BIN" --hash "$f" | cut -d' ' -f1)
	want=$(sha256sum "$f" | cut -c1-64)
	if [ "$got" != "$want" ]; then
		echo "不一致 len=$len"
		echo "  chtui : $got"
		echo "  sha256sum: $want"
		fail=$((fail + 1))
	fi
	i=$((i + 1))
done

# 大文件再验一次（8MB，验证 malloc 整块路径）
head -c 8000000 /dev/urandom > "$f"
got=$("$BIN" --hash "$f" | cut -d' ' -f1)
want=$(sha256sum "$f" | cut -c1-64)
[ "$got" = "$want" ] || { echo "8MB 不一致"; fail=$((fail + 1)); }

if [ "$fail" -eq 0 ]; then
	echo "对拍通过：$N 组随机长度 + 8MB，全部与 sha256sum 一致"
else
	echo "对拍失败：$fail 组不一致"
	exit 1
fi