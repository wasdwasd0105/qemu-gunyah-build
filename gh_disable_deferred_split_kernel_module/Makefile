obj-m += gh_bulk_share.o
obj-m += gh_disable_deferred_split.o

KERNEL_SRC ?= ../android-kernel-6.12
ARCH ?= arm64
LLVM ?= 1

all:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) ARCH=$(ARCH) LLVM=$(LLVM) modules

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) ARCH=$(ARCH) clean
