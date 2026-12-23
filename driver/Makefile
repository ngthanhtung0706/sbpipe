# Dùng: make [KDIR=...] [ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu-]
# Không đặt KDIR thì biên dịch cho kernel đang chạy (máy ảo Ubuntu).
ifneq ($(KERNELRELEASE),)
obj-m := sbpipe.o
ccflags-y := -g -Wall -Wextra -Wno-unused-parameter -Werror
else
KDIR ?= /lib/modules/$(shell uname -r)/build
all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
.PHONY: all clean
endif
