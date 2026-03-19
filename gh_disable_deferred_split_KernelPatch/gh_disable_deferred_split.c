/* SPDX-License-Identifier: GPL-2.0-or-later */
/*
 * gh_disable_deferred_split - KernelPatch Module (KPM)
 *
 * Disable deferred_split_scan to prevent kswapd from crashing when
 * inspecting Gunyah LEND'd pages.
 *
 * Problem: After Gunyah LEND, the hypervisor owns the physical pages and
 * the host CPU loses access.  kswapd's deferred_split_scan() calls
 * memchr_inv() on these pages via the kernel direct map, triggering a
 * synchronous external abort (unrecoverable kernel panic).
 *
 * Fix: Use KernelPatch's inline hook to intercept deferred_split_scan()
 * and skip it entirely by returning 0 (no objects freed).
 *
 * This is safe because deferred_split is an optimization (lazy THP
 * splitting) -- skipping it just means THPs won't be split proactively,
 * which has negligible memory impact.
 *
 * Build notes:
 * - mcmodel=large: generates literal pool for data refs (ABS64, no range limit)
 * - HIDE_PTR: prevents GCC from optimizing indirect BLR calls back into
 *   direct BL (CALL26, ±128MB range) — KPM is ~47GB from KP's .text
 * - fno-asynchronous-unwind-tables: avoids .eh_frame PREL32 relocation
 *   overflow (bug in KP relo.c: (1<<32)-1 is UB for 32-bit int)
 */

#include <compiler.h>
#include <kpmodule.h>
#include <hook.h>
#include <kallsyms.h>
#include <linux/printk.h>
#include <log.h>

KPM_NAME("gh-disable-deferred-split");
KPM_VERSION("1.0.1");
KPM_LICENSE("GPL v2");
KPM_AUTHOR("wasdwasd0105");
KPM_DESCRIPTION("Disable deferred_split_scan to prevent kswapd crash on Gunyah LEND'd pages");

/* Prevent GCC from optimizing indirect calls (BLR) back to direct BL */
#define HIDE_PTR(ptr) __asm__("" : "=r"(ptr) : "0"(ptr))

static void *deferred_split_scan_func = 0;

static void before_deferred_split_scan(hook_fargs4_t *args, void *udata)
{
	args->skip_origin = 1;
	args->ret = 0;
}

static long kpm_init(const char *kpm_args, const char *event, void *__user reserved)
{
	logki("gh_disable_deferred_split: init called, event: %s\n", event ? event : "null");

	deferred_split_scan_func = (void *)kallsyms_lookup_name("deferred_split_scan");
	logki("gh_disable_deferred_split: deferred_split_scan=%px\n", deferred_split_scan_func);

	if (!deferred_split_scan_func) {
		logke("gh_disable_deferred_split: deferred_split_scan symbol not found\n");
		return -1;
	}

	/*
	 * hook_wrap is a KP-exported symbol resolved by the module loader.
	 * We must call it indirectly (BLR) because the module is ~47GB from
	 * KP's text, far exceeding BL's ±128MB range.
	 */
	hook_err_t (*wrap_fn)(void *, int32_t, void *, void *, void *) = hook_wrap;
	HIDE_PTR(wrap_fn);

	hook_err_t err = wrap_fn(deferred_split_scan_func, 2,
				 (void *)before_deferred_split_scan, 0, 0);
	logki("gh_disable_deferred_split: hook_wrap returned: %d\n", err);

	if (err != HOOK_NO_ERR) {
		logke("gh_disable_deferred_split: hook_wrap failed: %d\n", err);
		return -1;
	}

	logki("gh_disable_deferred_split: SUCCESS - hooked deferred_split_scan at %px\n",
		deferred_split_scan_func);
	return 0;
}

static long kpm_exit(void *__user reserved)
{
	if (deferred_split_scan_func) {
		void (*unwrap_fn)(void *, void *, void *, int) = hook_unwrap_remove;
		HIDE_PTR(unwrap_fn);
		unwrap_fn(deferred_split_scan_func,
			  (void *)before_deferred_split_scan, 0, 1);
		logki("gh_disable_deferred_split: unhooked, deferred_split_scan re-enabled\n");
	}
	return 0;
}

KPM_INIT(kpm_init);
KPM_EXIT(kpm_exit);
