#!/bin/bash
# Dò data race bằng KCSAN. Biên dịch module cho kernel KCSAN, chạy W4 và C3,
# rồi đếm báo cáo có nhắc tới [sbpipe] và đổi địa chỉ trong đó ra số dòng mã.
# Báo cáo chỉ liên quan tới mã lõi của kernel thì không tính.
#   KERNEL=<Image KCSAN> KDIR=<cây KCSAN> BUSYBOX=... qemu/kcsan.sh [M01]
top=$(cd "$(dirname "$0")/.." && pwd); : "${KDIR:?dat KDIR=cay build kernel KCSAN}"
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
id=${1:-dung}; out=$top/logs/kcsan-$id.log
b=$(mktemp -d); trap 'rm -rf "$b"' EXIT
cp "$top"/driver/{sbpipe.c,Makefile} "$b"
[ -z "$1" ] || patch -s -d "$b" -p1 < "$(ls "$top"/tests/mutants/"$1"-*.patch)" || exit 2
make -s -C "$b" KDIR="$KDIR" || exit 2
KO=$b/sbpipe.ko OUT=$out "$top/qemu/run.sh" kcsan > /dev/null
grep -E '^(not )?ok|^#' "$out"
n=$(grep 'BUG: KCSAN' "$out" | grep -c '\[sbpipe\]')
echo "So bao cao KCSAN nhac toi sbpipe: $n"
grep 'BUG: KCSAN' "$out" | grep '\[sbpipe\]' | sed 's/^\[[^]]*\] //' | sort | uniq -c
# Dòng mã: khung [sbpipe] đầu tiên sau mỗi dòng "read/write ... to 0x...".
# Dùng objdump vì addr2line không áp relocation của file .ko nên cho sai dòng.
"${CROSS_COMPILE}objdump" -dl --inlines -j .text "$b/sbpipe.ko" > "$b/dis"
grep -A3 -E '(read|write) .*to 0x' "$out" | grep -oE 'sbpipe_[a-z]+\+0x[0-9a-f]+' | sort | uniq -c | sort -rn | head -12 |
while read -r cnt loc; do
	sym=$((0x$("${CROSS_COMPILE}nm" "$b/sbpipe.ko" | awk -v s="${loc%+*}" '$3==s{print $1}')))
	# trừ 4: địa chỉ trả về đứng ngay sau lệnh gọi __tsan_*
	a=$(printf '%x' $((sym + ${loc#*+} - 4)))
	line=$(awk -v a="$a:" '/^[^ ].*:[0-9]+/ && !/^ *[0-9a-f]+:/ { if (!/inlined by/) l = "";
		if (match($0, /sbpipe\.c:[0-9]+/)) { f = substr($0, RSTART, RLENGTH); if (!index(l " ", " " f " ")) l = l " " f } }
		$1 == a { print l; exit }' "$b/dis")
	printf '%4d lan  %-22s%s\n' "$cnt" "$loc" "$line"
done
[ "$n" = 0 ]
