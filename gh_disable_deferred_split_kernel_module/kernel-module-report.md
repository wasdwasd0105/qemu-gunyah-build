# Building a Kernel Module for Xiaomi Popsicle (GKI 6.12) Without Panic

## Target Device

- Xiaomi Popsicle 
- Kernel: `6.12.23-android16-5xxx` (GKI)
- Android clang: `r536225` (clang 19.0.1)

## Why Modules Panic: CFI (Control Flow Integrity)

The GKI kernel has **kCFI** enabled with two critical config options:

```
CONFIG_CFI_CLANG=y
CONFIG_CFI_ICALL_NORMALIZE_INTEGERS=y
```

kCFI inserts type hash checks before every indirect function call (BLR on ARM64). If the module is compiled with a different compiler or different CFI settings, the type hashes won't match and the kernel panics with:

```
Kernel panic - not syncing: Oops - CFI: Fatal exception
CFI failure at do_one_initcall (target: init_module+0x0/0xfcc [your_module]; expected type: 0x6fbb3035)
```

**The #1 cause of module panics is CFI type hash mismatch.**

## Required Toolchain: Android Clang r536225

You MUST use the exact Android clang version that built the device kernel. System clang (e.g., Ubuntu clang 18) produces different CFI type hashes even if the LLVM version is close.

### Download Android Clang r536225

```bash
cd ~
wget "https://android.googlesource.com/platform/prebuilts/clang/host/linux-x86/+archive/refs/heads/main/clang-r536225.tar.gz" -O android-clang.tar.gz
mkdir -p android-clang && cd android-clang && tar xzf ../android-clang.tar.gz
```

Verify:
```bash
~/android-clang/bin/clang --version
# Should show: Android (..., based on r536225) clang version 19.0.1
```

## Kernel Source Setup (One-Time)

### 1. Get GKI kernel source

Use AOSP `android-kernel-6.12` matching your device's GKI version.

### 2. Get Module.symvers from GKI CI

Download from the CI build that matches your kernel. The build ID is in the kernel version string (e.g., `abogki463945075`).

```bash
# IMPORTANT: use /raw/ path, not the web UI URL
wget "https://ci.android.com/builds/submitted/12964498/kernel_aarch64/latest/raw/Module.symvers" \
  -O ~/android-kernel-6.12/Module.symvers
```

### 3. Configure with CFI_ICALL_NORMALIZE_INTEGERS

```bash
cd ~/android-kernel-6.12

# Start from gki_defconfig
make ARCH=arm64 LLVM=1 \
  CC=~/android-clang/bin/clang \
  LD=~/android-clang/bin/ld.lld \
  AR=~/android-clang/bin/llvm-ar \
  NM=~/android-clang/bin/llvm-nm \
  OBJCOPY=~/android-clang/bin/llvm-objcopy \
  OBJDUMP=~/android-clang/bin/llvm-objdump \
  STRIP=~/android-clang/bin/llvm-strip \
  gki_defconfig

# Enable CFI_ICALL_NORMALIZE_INTEGERS (CRITICAL — without this, module panics!)
sed -i 's/# CONFIG_CFI_ICALL_NORMALIZE_INTEGERS is not set/CONFIG_CFI_ICALL_NORMALIZE_INTEGERS=y/' .config

# Regenerate config
make ARCH=arm64 LLVM=1 \
  CC=~/android-clang/bin/clang \
  LD=~/android-clang/bin/ld.lld \
  AR=~/android-clang/bin/llvm-ar \
  NM=~/android-clang/bin/llvm-nm \
  OBJCOPY=~/android-clang/bin/llvm-objcopy \
  OBJDUMP=~/android-clang/bin/llvm-objdump \
  STRIP=~/android-clang/bin/llvm-strip \
  olddefconfig
```

### 4. Run modules_prepare with Android Clang

**CRITICAL**: `modules_prepare` MUST use Android clang. This generates internal headers and build infrastructure that affect CFI type hash computation. If you run `modules_prepare` with system clang, your modules will panic even if you compile the `.o` files with Android clang.

```bash
# Backup Module.symvers (modules_prepare overwrites it)
cp Module.symvers ~/Module.symvers.bak

make ARCH=arm64 LLVM=1 \
  CC=~/android-clang/bin/clang \
  LD=~/android-clang/bin/ld.lld \
  AR=~/android-clang/bin/llvm-ar \
  NM=~/android-clang/bin/llvm-nm \
  OBJCOPY=~/android-clang/bin/llvm-objcopy \
  OBJDUMP=~/android-clang/bin/llvm-objdump \
  STRIP=~/android-clang/bin/llvm-strip \
  modules_prepare

# Restore Module.symvers
cp ~/Module.symvers.bak Module.symvers
```

### 5. Fix Vermagic

Set vermagic to match vendor modules on the device:

```bash
# Check vendor module vermagic on device:
#   adb shell su -c "modinfo /vendor_dlkm/lib/modules/somemodule.ko" | grep vermagic

echo '6.12.23-android16-5-xxx-mi-4k' > include/config/kernel.release
sed -i 's|#define UTS_RELEASE .*|#define UTS_RELEASE "6.12.23-android16-5-xxx-mi-4k"|' include/generated/utsrelease.h
```

## Building the Module

### Makefile

```makefile
obj-m += gh_bulk_share.o

KERNEL_SRC ?= ../android-kernel-6.12
ARCH ?= arm64
LLVM ?= 1

all:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) ARCH=$(ARCH) LLVM=$(LLVM) modules

clean:
	$(MAKE) -C $(KERNEL_SRC) M=$(PWD) ARCH=$(ARCH) clean
```

### Build Command

```bash
cd ~/kernel_module
make clean
make KERNEL_SRC=~/android-kernel-6.12 \
  CC=~/android-clang/bin/clang \
  LD=~/android-clang/bin/ld.lld \
  AR=~/android-clang/bin/llvm-ar \
  NM=~/android-clang/bin/llvm-nm \
  OBJCOPY=~/android-clang/bin/llvm-objcopy \
  OBJDUMP=~/android-clang/bin/llvm-objdump \
  STRIP=~/android-clang/bin/llvm-strip
```

### Verify Build

```bash
modinfo gh_bulk_share.ko
# vermagic should match vendor modules

# Verify CRCs match vendor modules on device:
# Pull a vendor .ko and compare __versions section CRCs
```

## Loading the Module

```bash
adb push gh_bulk_share.ko /data/local/tmp/
adb shell
su
insmod /data/local/tmp/gh_bulk_share.ko
dmesg | grep bulk_share
```

**Note**: Use an interactive `su` shell (`adb shell` then `su`), not `adb shell su -c "insmod ..."`. The non-interactive form may fail with EPERM due to different SELinux context.

## Writing CFI-Safe Module Code

### Non-Exported Symbol Resolution via Kprobe Trick

GKI trims non-KMI exports. Use temporary kprobe registration to look up symbol addresses at runtime:

```c
static void *resolve_symbol(const char *name)
{
    struct kprobe tmp = { .symbol_name = name };
    void *addr;
    if (register_kprobe(&tmp) < 0)
        return NULL;
    addr = (void *)tmp.addr;
    unregister_kprobe(&tmp);
    return addr;
}
```

### __nocfi for Indirect Calls via Resolved Pointers

Any function that calls a kprobe-resolved function pointer MUST be marked `__nocfi`:

```c
static int __nocfi __init my_init(void)
{
    fn_ptr = (my_fn_t)resolve_symbol("some_kernel_function");
    return fn_ptr(args);  // indirect call — __nocfi prevents CFI check
}
```

### Kprobe Function Interception (ARM64)

To replace a kernel function via kprobe without crashing:

1. **Do NOT call complex/sleeping functions from the kprobe pre_handler** — it runs in BRK exception context with IRQs disabled
2. **Redirect PC to a replacement function** that runs in normal context:

```c
static int __nocfi noinline replacement_function(void *arg)
{
    // This runs in NORMAL process context (after ERET)
    // Safe to sleep, allocate memory, make RM calls, etc.
    return resolved_fn_ptr(arg, ...);
}

static int pre_handler(struct kprobe *p, struct pt_regs *regs)
{
    // Only modify registers — no complex calls here!
    // x0 (first arg) and x30 (return addr) are preserved
    instruction_pointer_set(regs, (unsigned long)replacement_function);
    return 1;  // skip single-stepping, return from BRK exception
}
```

When pre_handler returns 1 on ARM64:
- `reset_current_kprobe()` clears kprobe state
- BRK exception returns via ERET
- CPU resumes at the new PC (our replacement) in normal context
- x0..x7 (arguments) and x30 (LR) are preserved from the original call

## Common Panic Causes and Fixes

| Symptom | Cause | Fix |
|---------|-------|-----|
| `CFI: Fatal exception` at `do_one_initcall` | CFI type hash mismatch | Use Android clang r536225 + `modules_prepare` with Android clang + enable `CFI_ICALL_NORMALIZE_INTEGERS` |
| `CFI: Fatal exception` at indirect call | Missing `__nocfi` | Add `__nocfi` to functions making indirect calls to resolved pointers |
| `Unknown symbol (err -2)` | CRC mismatch in `__versions` | Use correct Module.symvers from GKI CI |
| `invalid module format` | Vermagic mismatch | Set `kernel.release` and `utsrelease.h` to match vendor modules |
| Crash in kprobe handler | Calling sleeping function from BRK context | Redirect PC to replacement function instead |
| `Operation not permitted` | SELinux or module loading context | Use interactive `su` shell, not `adb shell su -c` |

## Checklist Before Loading

- [ ] Compiled with Android clang r536225 (not system clang)
- [ ] `modules_prepare` was run with Android clang (not system clang)
- [ ] `CONFIG_CFI_ICALL_NORMALIZE_INTEGERS=y` in kernel .config
- [ ] Module.symvers from matching GKI CI build
- [ ] Vermagic matches vendor modules on device
- [ ] All indirect calls to resolved pointers are in `__nocfi` functions
- [ ] Kprobe handlers only modify registers (no sleeping/allocating)

## VM Crash Analysis: Synchronous External Abort

### Symptoms

After running a Gunyah VM for some time, the phone kernel panics and reboots.

### Crash 1: kswapd scanning LEND'd pages (root cause)

```
[ 1132.748729] Internal error: synchronous external abort: 0000000096000010 [#1] PREEMPT SMP
  pc: memchr_inv+0x114/0x270
  lr: deferred_split_scan+0x358/0x628
  PID: 94 (kswapd0)
```

**Cause**: After VM start with `protected_vm=true`, the main memory region is LEND'd
to the guest — the host CPU loses access to those physical pages. However, the host
kernel's memory reclaimer (`kswapd0`) still has references to these pages in its
`deferred_split` list. When `kswapd` runs `deferred_split_scan` and calls `memchr_inv`
to inspect page contents, it triggers a synchronous external abort because the host
no longer has permission to read that memory.

### Crash 2: Demand page handler (secondary)

```
[ 1344.638150] qcom_scm_gunyah_rm_pre_demand_page+0x9c/0xc8 [gunyah_qcom]
[ 1344.638154] gunyah_rm_platform_pre_demand_page+0x70/0xa4
[ 1344.638156] gunyah_vm_provide_folio+0x184/0x348
[ 1344.638158] gunyah_demand_page+0x160/0x22c
[ 1344.638159] gunyah_handle_page_fault+0x2c/0x80
[ 1344.638161] gunyah_vcpu_ioctl+0x2bc/0x550
```

This is the demand paging path hitting issues after the system was already
destabilized by the first crash.

### Prevention (debug only)

```bash
# Prevent auto-reboot on panic (set after every boot)
sysctl -w kernel.panic=0 kernel.panic_on_oops=0
```

### Potential Fixes

The LEND'd pages need to be removed from host kernel page tracking structures
(LRU lists, deferred_split lists) before VM start. Approaches:

1. **QEMU side**: Call `madvise(MADV_REMOVE)` or `mmap(MAP_FIXED, PROT_NONE)` on the
   LEND'd region after VM start to remove host page table entries
2. **Kernel driver side**: Isolate/migrate pages before lending to remove them from
   kswapd's scan lists
3. **Use SHARE instead of LEND**: SHARE preserves host access but requires TZ
   permission transfers — avoids the external abort but has different security properties
