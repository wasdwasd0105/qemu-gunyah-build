// SPDX-License-Identifier: GPL-2.0-only
/*
 * gh_disable_deferred_split.ko - Disable deferred_split_scan to prevent
 * kswapd from crashing when inspecting LEND'd pages.
 *
 * Problem: After Gunyah LEND, the hypervisor owns the physical pages and
 * the host CPU loses access.  kswapd's deferred_split_scan() calls
 * memchr_inv() on these pages via the kernel direct map, triggering a
 * synchronous external abort (unrecoverable kernel panic).
 *
 * Fix: Intercept deferred_split_scan() via kprobe and skip it entirely
 * by returning 0 (no pages freed).  This is safe because deferred_split
 * is an optimization (lazy THP splitting) — skipping it just means THPs
 * won't be split proactively, which has negligible memory impact.
 */

#include <linux/module.h>
#include <linux/kprobes.h>

/*
 * Kprobe pre-handler: skip deferred_split_scan entirely.
 *
 * deferred_split_scan prototype:
 *   unsigned long deferred_split_scan(struct shrinker *, struct shrink_control *)
 *
 * We set the return value (x0) to 0 and redirect PC to the return address
 * (x30/LR), effectively making the function return 0 immediately.
 */
static int scan_pre_handler(struct kprobe *p, struct pt_regs *regs)
{
	/* Set return value to 0 */
	regs->regs[0] = 0;
	/* Jump to return address (skip the function body) */
	instruction_pointer_set(regs, regs->regs[30]);
	return 1;
}

static struct kprobe kp = {
	.symbol_name = "deferred_split_scan",
	.pre_handler = scan_pre_handler,
};

static int __init gh_disable_deferred_split_init(void)
{
	int ret;

	ret = register_kprobe(&kp);
	if (ret < 0) {
		pr_err("gh_disable_deferred_split: register_kprobe failed: %d\n", ret);
		return ret;
	}

	pr_info("gh_disable_deferred_split: kprobe on %s @ %pS — "
		"deferred_split_scan disabled\n", kp.symbol_name, kp.addr);
	return 0;
}

static void __exit gh_disable_deferred_split_exit(void)
{
	unregister_kprobe(&kp);
	pr_info("gh_disable_deferred_split: unloaded, deferred_split_scan re-enabled\n");
}

module_init(gh_disable_deferred_split_init);
module_exit(gh_disable_deferred_split_exit);

MODULE_LICENSE("GPL");
MODULE_AUTHOR("author");
MODULE_DESCRIPTION("Disable deferred_split_scan to prevent kswapd crash on LEND'd pages");
