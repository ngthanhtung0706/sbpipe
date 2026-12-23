#!/bin/bash
# Thử độ nhạy của bộ test: mỗi patch trong tests/mutants cấy đúng một lỗi vào
# driver. Biên dịch bản lỗi, khởi động một máy ảo mới, chạy cùng run_tests.sh.
# Bộ test "bắt được" lỗi khi mã thoát khác 0. Script trả 0 khi mọi lỗi đều bị bắt.
#   KERNEL=... BUSYBOX=... KDIR=... qemu/mutants.sh [M01 M05 ...]
top=$(cd "$(dirname "$0")/.." && pwd); : "${KDIR:?dat KDIR=cay build kernel}"
export ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-
export STRESS=${STRESS:-5} LIMIT=${LIMIT:-25} CAPS=${CAPS-} VMTIME=${VMTIME:-600}
log=$top/logs/${LOGDIR:-mutants}; mkdir -p "$log"; missed=0
for p in "$top"/tests/mutants/*.patch; do
	id=$(basename "$p" .patch)
	[ $# = 0 ] || [[ " $* " == *" ${id%%-*} "* ]] || continue
	b=$(mktemp -d); cp "$top"/driver/{sbpipe.c,Makefile} "$b"
	patch -s -d "$b" -p1 < "$p" && make -s -C "$b" KDIR="$KDIR" > "$log/$id.build" 2>&1 ||
		{ echo "$id: LOI BIEN DICH"; cat "$log/$id.build"; missed=1; continue; }
	rm "$log/$id.build"
	KO=$b/sbpipe.ko OUT=$log/$id.log "$top/qemu/run.sh" > /dev/null 2>&1; rc=$?
	hit=$(sed -n 's/^not ok [0-9 -]*\([A-Z][0-9]\) .*/\1/p' "$log/$id.log" | sort -u | tr '\n' ' ')
	case $rc in
	0) v="LOT LUOI"; missed=1 ;; 99) v="BAT DUOC (may ao chet/treo)" ;; *) v="BAT DUOC" ;;
	esac
	printf '%-26s %-28s %s\n' "$id" "$v" "$hit"
	rm -rf "$b"
done
exit $missed
