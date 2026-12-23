#!/bin/bash
# Chuẩn bị môi trường QEMU một lần (khoảng 5 GB đĩa): mã nguồn kernel 7.0 và
# busybox arm64 từ kho Ubuntu 26.04, rồi biên dịch hai kernel debug.
#   sudo apt install qemu-system-arm gcc-aarch64-linux-gnu flex bison bc libssl-dev libelf-dev cpio make
#   qemu/setup.sh [thu-muc-lam-viec]       # mặc định ~/sbpipe-vm
set -e
here=$(cd "$(dirname "$0")" && pwd); w=${1:-$HOME/sbpipe-vm}; mkdir -p "$w"; cd "$w"
get() { # url sha256
	f=$(basename "$1"); [ -f "$f" ] || wget -O "$f" "$1"; echo "$2  $f" | sha256sum -c -; }
get http://archive.ubuntu.com/ubuntu/pool/main/l/linux/linux-source-7.0.0_7.0.0-14.14_all.deb \
	efba1cc9d9848a4c0afc4fd0d3b9b9ff47baf748172bc023c71ff4a5fb404aed
get http://ports.ubuntu.com/ubuntu-ports/pool/main/b/busybox/busybox-static_1.37.0-7ubuntu1_arm64.deb \
	fcf50794faf920455895d7ef103d1c54b9ebf7f18d2e52982dbf3903b7769592
[ -f busybox ] || { dpkg -x busybox-static_*.deb bb; cp bb/usr/bin/busybox .; }
[ -f linux-source-7.0.0/Makefile ] || { dpkg -x linux-source-7.0.0_*.deb src
	tar xf "$(find src -name '*.tar.bz2' -type f | head -1)"; }
for k in lockdep kcsan; do
	mkdir -p "$k"; cat "$here"/kernel-{common,$k}.config > "$k.frag"
	mk=(make -s ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-)
	[ -f "$k/.config" ] || "${mk[@]}" -C linux-source-7.0.0 O="$w/$k" KCONFIG_ALLCONFIG="$w/$k.frag" allnoconfig
	"${mk[@]}" -C "$k" -j"$(nproc)" Image modules
done
cat > "$here/env.sh" <<EOF
export SBVM=$w
export BUSYBOX=$w/busybox
export ARCH=arm64
export CROSS_COMPILE=aarch64-linux-gnu-
EOF
echo "Xong. Tiep theo: make -f qemu.mk test"
