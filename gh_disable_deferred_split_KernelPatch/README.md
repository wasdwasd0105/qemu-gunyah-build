# gh_disable_deferred_split

A [KernelPatch](https://github.com/bmax121/KernelPatch) module (KPM) that disables `deferred_split_scan` to prevent kernel panics caused by kswapd accessing Gunyah LEND'd pages.

## Problem

On Qualcomm devices using the Gunyah hypervisor, certain physical pages are donated (LEND'd) to the hypervisor. When kswapd runs `deferred_split_scan()` → `memchr_inv()` on these pages via the kernel direct map, the CPU triggers a **synchronous external abort** (unrecoverable kernel panic) because the host no longer has access to those pages.

## Solution

This KPM hooks `deferred_split_scan()` at runtime using KernelPatch's inline hook and skips it entirely by returning 0 (no pages freed).

This is safe because `deferred_split` is an optimization (lazy THP splitting) -- skipping it just means THPs won't be split proactively, which has negligible memory impact.

## Compatibility

- **Architecture**: arm64 only
- **Requires**: [KernelPatch](https://github.com/bmax121/KernelPatch) or [APatch](https://github.com/bmax121/APatch)
- **Single binary**: The same `.kpm` works across all kernel versions

## Pre-built

A pre-built KPM binary is available in the [`build/`](build/) directory.

## Building from Source

### Prerequisites

- `aarch64-linux-gnu-gcc` (ARM64 cross-compiler)
- `make`
- `git`

### Steps

1. **Clone this repository**

```bash
git clone https://github.com/user/gh_disable_deferred_split.git
cd gh_disable_deferred_split
```

2. **Clone KernelPatch** (provides the KPM headers)

```bash
git clone https://github.com/bmax121/KernelPatch.git
```

3. **Build**

```bash
make
```

The output file will be `gh_disable_deferred_split.kpm`.

To specify a custom cross-compiler or KernelPatch path:

```bash
make TARGET_COMPILE=aarch64-linux-gnu- KP_DIR=./KernelPatch
```

4. **Clean**

```bash
make clean
```

## Installation

1. Install [APatch](https://github.com/bmax121/APatch) on your device
2. Copy `gh_disable_deferred_split.kpm` to your device
3. Open APatch -> KPM -> Install -> select the `.kpm` file
4. Use **Load** mode (not Embed -- embed runs too early at boot for hooks to work)

## Verification

After loading, check the kernel log:

```bash
adb shell su -c "dmesg | grep gh_disable"
```

You should see:

```
gh_disable_deferred_split: SUCCESS - hooked deferred_split_scan at ffffffXXXXXXXXXX
```

## Build Notes

The KPM uses several compiler flags to work around KernelPatch's relocation constraints:

- **`-mcmodel=large`**: Generates literal pool for data references (ABS64 relocations with no range limit), since the KPM is loaded ~47GB away from KP's `.text` section
- **`-fno-pic -fno-plt`**: Avoids GOT relocations (`R_AARCH64_ADR_GOT_PAGE`) which KP's relo.c doesn't support
- **`-fno-asynchronous-unwind-tables -fno-unwind-tables`**: Avoids `.eh_frame` section with `R_AARCH64_PREL32` relocations that trigger an overflow bug in KP's relo.c (`(1<<32)-1` is undefined behavior for 32-bit int)
- **`HIDE_PTR()` macro**: Prevents GCC from optimizing indirect `BLR` calls back to direct `BL` (CALL26, +/-128MB range), which would overflow given the distance between the KPM and KP's code

## License

GPL-2.0-or-later
