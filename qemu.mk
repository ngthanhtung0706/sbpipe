# Các lệnh cho nền tảng QEMU ARM64 (chạy qemu/setup.sh trước một lần).
#   make -f qemu.mk test      toàn bộ bộ test trên kernel lockdep + KASAN + kmemleak
#   make -f qemu.mk mutants   chạy bộ test trên 12 bản driver bị cấy lỗi
#   make -f qemu.mk kcsan     dò data race: bản bỏ lock và bản đúng
#   make -f qemu.mk shell     mở shell trong máy ảo
include qemu/env.sh
SHELL := /bin/bash
A := $(SBVM)/lockdep
B := $(SBVM)/kcsan
IMG := arch/arm64/boot/Image

build:
	$(MAKE) -C driver KDIR=$(A)
	$(MAKE) -C tests
test: build
	KERNEL=$(A)/$(IMG) OUT=logs/final.log qemu/run.sh
mutants: build
	set -o pipefail; KERNEL=$(A)/$(IMG) KDIR=$(A) qemu/mutants.sh | tee logs/mutants.txt
kcsan: build
	-REPEAT=20 STRESS=5 KERNEL=$(B)/$(IMG) KDIR=$(B) qemu/kcsan.sh M01 | tee logs/kcsan-M01.txt
	set -o pipefail; STRESS=60 KERNEL=$(B)/$(IMG) KDIR=$(B) qemu/kcsan.sh | tee logs/kcsan-dung.txt
shell: build
	KERNEL=$(A)/$(IMG) qemu/run.sh shell
.PHONY: build test mutants kcsan shell
