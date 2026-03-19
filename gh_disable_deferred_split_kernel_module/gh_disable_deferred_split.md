# gh_disable_deferred_split.ko

A kernel module that prevents the host kernel from crashing when running a Gunyah hypervisor VM with LEND'd memory.

## The Problem

When a Gunyah VM is started with **LEND** memory (as opposed to SHARE), the hypervisor takes full ownership of the physical pages. The host CPU **loses access** to those pages — any read or write via the host triggers a **synchronous external abort**, which is an unrecoverable kernel panic.

The crash path:

1. Linux uses **Transparent Huge Pages (THPs)** to back the VM's guest RAM (2MB compound pages).
2. During the LEND ioctl, `pin_user_pages_fast()` may split some THPs into 4KB base pages. Splitting adds them to the kernel's **`deferred_split` queue** for lazy cleanup.
3. When the system is under memory pressure, **kswapd** runs the `deferred_split_scan()` shrinker.
4. `deferred_split_scan()` calls `memchr_inv()` to inspect page contents via the **kernel direct map** (a 1:1 virtual-to-physical mapping that covers all RAM).
5. Since the hypervisor now owns those physical pages, the host CPU faults → **synchronous external abort** → kernel panic → device reboots.

Key insight: `madvise()` and `mprotect()` only affect **userspace VMAs** — they cannot prevent access through the kernel direct map. This is why all QEMU-side userspace fixes (MADV_DONTNEED, MADV_NOHUGEPAGE, PROT_NONE) failed to prevent the crash.

## The Solution

Intercept `deferred_split_scan()` using a **kprobe** and skip it entirely by returning 0 (no pages freed).

### How It Works

```
deferred_split_scan() called by kswapd
        │
        ▼
  ┌─────────────┐
  │  BRK (kprobe)│  ← CPU hits breakpoint at function entry
  └──────┬──────┘
         │
         ▼
  ┌──────────────────────┐
  │  pre_handler fires:  │
  │  regs->x0 = 0        │  ← set return value to 0
  │  PC = LR (x30)       │  ← redirect to return address
  │  return 1             │  ← tell kprobe: skip original
  └──────────────────────┘
         │
         ▼
  Function returns 0 immediately
  (body never executes, no pages touched)
```

The kprobe pre-handler:
1. Sets **x0 = 0** (ARM64 return value register) — "zero pages freed"
2. Sets **PC = LR** (x30) — redirects execution to the function's return address
3. Returns **1** — tells the kprobe framework to skip the original instruction

This effectively makes every call to `deferred_split_scan()` a no-op.

## Why This Is Safe

`deferred_split_scan()` is a **memory optimization**, not a correctness requirement. It proactively splits THPs that have partially freed sub-pages, reclaiming unused memory. Disabling it means:

- THPs won't be split proactively → slightly higher memory usage (negligible on a phone with 12-16GB RAM)
- The kernel can still split THPs through other paths when actually needed (e.g., direct reclaim, migration)
- All other memory management (page cache, slab, swap) continues working normally

## Build & Usage

### Prerequisites

- Android kernel source tree with `modules_prepare` done using **Android clang r536225**
- Must match the device kernel's CFI settings (`CONFIG_CFI_CLANG=y`, `CONFIG_CFI_ICALL_NORMALIZE_INTEGERS=y`)
- See `kernel-module-report.md` for detailed build instructions

### Build

```bash
cd ~/kernel_module
make clean && make KERNEL_SRC=~/android-kernel-6.12 \
  CC=~/android-clang/bin/clang LD=~/android-clang/bin/ld.lld \
  AR=~/android-clang/bin/llvm-ar NM=~/android-clang/bin/llvm-nm \
  OBJCOPY=~/android-clang/bin/llvm-objcopy OBJDUMP=~/android-clang/bin/llvm-objdump \
  STRIP=~/android-clang/bin/llvm-strip
```

### Load (before starting QEMU VM)

```bash
insmod /data/local/tmp/gh_disable_deferred_split.ko
```

### Verify

```bash
dmesg | grep deferred_split
# Expected: gh_disable_deferred_split: kprobe on deferred_split_scan @ ... — deferred_split_scan disabled
```

### Unload (after VM is stopped)

```bash
rmmod gh_disable_deferred_split
```

## Relationship with QEMU

This module works together with the QEMU Gunyah accelerator:

- **QEMU** uses `MADV_POPULATE_WRITE` + `mlock` to pre-populate guest RAM pages before LEND, allowing the hypervisor to create efficient 2MB/1GB stage-2 block mappings
- **This module** prevents kswapd from crashing when it encounters those LEND'd pages on the deferred_split queue
- Both are required for stable VM operation with LEND memory
