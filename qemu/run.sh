#!/bin/bash
# Đóng gói initramfs rồi chạy trong QEMU ARM64 virt, 4 CPU.
#   KERNEL=.../Image BUSYBOX=.../busybox qemu/run.sh [shell]
#   Biến truyền vào run_tests.sh: STRESS CAPS TIDS SEED;  KO = module cần thử.
# Trả về đúng mã thoát của run_tests.sh trong máy ảo.
set -e
top=$(cd "$(dirname "$0")/.." && pwd)
: "${KERNEL:?dat KERNEL=duong dan toi Image}" "${BUSYBOX:?dat BUSYBOX=busybox arm64 static}"
KO=${KO:-$top/driver/sbpipe.ko}; OUT=${OUT:-$top/logs/run.log}
r=$(mktemp -d); trap 'rm -rf "$r"' EXIT
mkdir -p "$r"/{bin,dev,proc,sys,tmp,sbpipe/driver,sbpipe/tests}
install -m755 "$BUSYBOX" "$r/bin/busybox"; ln -s busybox "$r/bin/sh"
install -m755 "$top/qemu/init" "$r/init"
install -m755 "$top/run_tests.sh" "$r/sbpipe/"
install -m755 "$top/tests/sbtest" "$r/sbpipe/tests/"
cp "$KO" "$r/sbpipe/driver/sbpipe.ko"
mknod "$r/dev/console" c 5 1 2>/dev/null || true
{ for v in STRESS CAPS TIDS SEED REPEAT LIMIT; do [ -z "${!v+x}" ] || echo "export $v='${!v}'"; done; } > "$r/sbpipe/job.env"
(cd "$r" && find . | cpio -o -H newc --quiet | gzip -1) > "$r.gz"
trap 'rm -rf "$r" "$r.gz"' EXIT
qemu=(qemu-system-aarch64 -M virt -accel tcg,thread=multi -cpu cortex-a57 -smp 4 -m 1536 -nographic -no-reboot -nic none
	-kernel "$KERNEL" -initrd "$r.gz"
	-append "console=ttyAMA0 loglevel=4 rdinit=/init sbjob=${1:-test} kasan_multi_shot kmemleak=on")
if [ "$1" = shell ]; then "${qemu[@]}"; exit; fi
timeout "${VMTIME:-1800}" "${qemu[@]}" < /dev/null | stdbuf -o0 tr -d '\r' | tee "$OUT"
rc=$(sed -n 's/^=== MA THOAT \([0-9]*\) ===$/\1/p' "$OUT")
exit "${rc:-99}"
