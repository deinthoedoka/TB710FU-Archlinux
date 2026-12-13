KDIR ?= /lib/modules/$(shell uname -r)/build
obj-m += tb_flash_overlay.o

all: dtbo module

dtbo:
	$(KDIR)/scripts/dtc/dtc -@ -I dts -O dtb -o tb-flash.dtbo tb-flash.dtso

module:
	$(MAKE) -C $(KDIR) M=$(CURDIR) ARCH=arm64 CROSS_COMPILE=aarch64-linux-gnu- LLVM=1 modules

clean:
	$(MAKE) -C $(KDIR) M=$(CURDIR) clean
	rm -f tb-flash.dtbo
