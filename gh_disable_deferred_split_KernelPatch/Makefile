ifndef TARGET_COMPILE
    TARGET_COMPILE = aarch64-linux-gnu-
endif

ifndef KP_DIR
    KP_DIR = KernelPatch
endif

CC = $(TARGET_COMPILE)gcc
LD = $(TARGET_COMPILE)ld

BUILD_DIR := build

INCLUDE_DIRS := . include patch/include linux/include linux/arch/arm64/include linux/tools/arch/arm64/include

INCLUDE_FLAGS := $(foreach dir,$(INCLUDE_DIRS),-I$(KP_DIR)/kernel/$(dir))

objs := $(BUILD_DIR)/gh_disable_deferred_split.o

all: $(BUILD_DIR)/gh_disable_deferred_split.kpm

$(BUILD_DIR):
	mkdir -p $(BUILD_DIR)

$(BUILD_DIR)/gh_disable_deferred_split.kpm: $(objs)
	${CC} -r -o $@ $^

$(BUILD_DIR)/%.o: %.c | $(BUILD_DIR)
	${CC} $(CFLAGS) $(INCLUDE_FLAGS) -c -O2 -mcmodel=large -fno-pic -fno-plt -fno-asynchronous-unwind-tables -fno-unwind-tables -o $@ $<

.PHONY: clean
clean:
	rm -rf $(BUILD_DIR)
