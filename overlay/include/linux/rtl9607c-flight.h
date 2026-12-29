/* SPDX-License-Identifier: GPL-2.0-only */
#ifndef _LINUX_RTL9607C_FLIGHT_H
#define _LINUX_RTL9607C_FLIGHT_H
#include <linux/types.h>
#include <linux/init.h>

#if defined(CONFIG_RTK_SOC_RTL9607C) && defined(CONFIG_COMMON_CLK_RTK_APRO) && defined(CONFIG_LUNA_WDT_KTHREAD) && defined(CONFIG_SMP)
#define RTL_FLIGHT_ENABLED
struct rtl_tick_sample {
	u32 arm, enter, leave, delta, irq_jiffies, armed_jiffies, null_handler;
};
extern struct rtl_tick_sample rtl_ticks[];
void __init rtl_flight_early(u32 marker, bool valid);
void rtl_flight_beat(unsigned int cpu, u32 missing, u32 interval);
void rtl_flight_fault(u32 epc, u32 ra);
#else
static inline void rtl_flight_early(u32 marker, bool valid) {}
static inline void rtl_flight_beat(unsigned int cpu, u32 missing, u32 interval) {}
static inline void rtl_flight_fault(u32 epc, u32 ra) {}
#endif
#endif
