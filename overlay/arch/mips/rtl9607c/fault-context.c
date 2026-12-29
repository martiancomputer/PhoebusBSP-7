// SPDX-License-Identifier: GPL-2.0-only
/* Record volatile state before the MIPS register and stack dump. */
#include <linux/init.h>
#include <linux/rtl9607c-flight.h>
#include <linux/interrupt.h>
#include <linux/kdebug.h>
#include <linux/notifier.h>
#include <linux/printk.h>
#include <linux/sched.h>
#include <asm/mipsregs.h>
#include <asm/ptrace.h>

extern u32 pll_ocp_freq_mhz(void);

static int rtl_fault_context(struct notifier_block *nb, unsigned long reason,
			     void *data)
{
	struct die_args *args = data;

	if (reason != DIE_OOPS || !args || !args->regs)
		return NOTIFY_DONE;

	rtl_flight_fault(args->regs->cp0_epc, args->regs->regs[31]);
	/* Read the platform decoder directly. CCF locks may already be held. */
	pr_emerg("rtl-fault cpu=%u pid=%d hardirq=%d softirq=%d preempt=%x mhz=%u count=%08x epc=%08lx ra=%08lx\n",
		 raw_smp_processor_id(), current->pid, !!in_hardirq(),
		 !!in_serving_softirq(), preempt_count(), pll_ocp_freq_mhz(),
		 read_c0_count(), args->regs->cp0_epc, args->regs->regs[31]);
	return NOTIFY_DONE;
}

static struct notifier_block rtl_fault_nb = {
	.notifier_call = rtl_fault_context,
};

static int __init rtl_fault_init(void)
{
	return register_die_notifier(&rtl_fault_nb);
}
late_initcall(rtl_fault_init);
