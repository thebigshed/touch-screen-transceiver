# soft_uart kernel module. Buildroot builds it with the image (external/package/soft-uart).
# By hand: make KDIR=<kernel build tree> ARCH=arm64 CROSS_COMPILE=<toolchain prefix>
ifneq ($(KERNELRELEASE),)
obj-m := soft_uart.o
else
KDIR ?= /lib/modules/$(shell uname -r)/build
all:
	$(MAKE) -C $(KDIR) M=$(CURDIR) modules
clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
endif
