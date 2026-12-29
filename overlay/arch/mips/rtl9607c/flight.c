// SPDX-License-Identifier: GPL-2.0-only
/* Best-effort warm-reset evidence. Never use retained data to control boot. */
#include <linux/atomic.h>
#include <linux/crc32.h>
#include <linux/cpufreq.h>
#include <linux/io.h>
#include <linux/kernel_stat.h>
#include <linux/memblock.h>
#include <linux/panic_notifier.h>
#include <linux/proc_fs.h>
#include <linux/reboot.h>
#include <linux/rtl9607c-flight.h>
#include <linux/seq_file.h>
#include <linux/timekeeping.h>
#include <asm/addrspace.h>
#include <asm/sections.h>

#ifdef RTL_FLIGHT_ENABLED
#define LOG_PAGE 0x0c000000UL
#define VALID 0x57445431U
#define FORMAT 1
#define VPE 4

extern u32 pll_ocp_freq_mhz(void);
struct rtl_tick_sample rtl_ticks[NR_CPUS] ____cacheline_aligned;

struct progress {
	u32 beat_ms, beats, switches;
	struct rtl_tick_sample tick;
};

enum reason { SAMPLE = 1, MISS, STALL, RECOVERY, OOPS, PANIC, RESTART, PEER, RATE };
struct record {
	u32 format, seq, reason, cpu, ms, mhz, missing, streak, epc, ra;
	struct progress v[VPE];
	u32 crc;
};
struct slot {
	u32 valid;
	struct record data;
};
/* Alternating progress slots per writer. Exception slots cannot be
 * overwritten by subsequent normal heartbeats or shutdown notifications. */
enum { ERROR_BASE = 2 * VPE, PANIC_SLOT = ERROR_BASE + VPE,
       RESTART_SLOT, MISS_SLOT, RATE_SLOT, SLOTS };
static_assert(SLOTS * sizeof(struct slot) <= PAGE_SIZE);
static struct slot *ram;
static struct record previous, exception;
static u32 marker;
static bool marker_valid, reserved;
static atomic_t sequence = ATOMIC_INIT(0);
static struct { u32 beat_ms, beats; } live[VPE];
static u32 current_mhz;
static u32 streak, last_mask;
static atomic_t leader_late = ATOMIC_INIT(0);
static atomic_t fault_seen[VPE];

static u32 now_ms(void)
{
	return div_u64(ktime_get_mono_fast_ns(), NSEC_PER_MSEC);
}

static u32 checksum(const struct record *r)
{
	return crc32_le(~0U, (const u8 *)r, offsetof(struct record, crc));
}

static bool valid_record(const struct record *r)
{
	return r->format == FORMAT && r->cpu < VPE &&
		r->reason >= SAMPLE && r->reason <= RATE && r->seq &&
		r->crc == checksum(r);
}

void __init rtl_flight_early(u32 value, bool valid)
{
	marker = value;
	marker_valid = valid;
	/* Stock single-bank layout, well above kernel and its input image.
	 * Decline a conflicting mapping rather than moving any other owner. */
	if (NR_CPUS != VPE || !memblock_is_region_memory(0, SZ_256M) ||
	    __pa_symbol(&_end) > LOG_PAGE ||
	    memblock_is_region_reserved(LOG_PAGE, PAGE_SIZE))
		return;
	reserved = !memblock_reserve(LOG_PAGE, PAGE_SIZE);
}

static void snapshot(struct record *r, unsigned int cpu)
{
	unsigned int i;

	r->format = FORMAT;
	r->cpu = cpu;
	r->ms = now_ms();
	r->mhz = READ_ONCE(current_mhz);
	r->missing = READ_ONCE(last_mask);
	r->streak = READ_ONCE(streak);
	for (i = 0; i < VPE && i < NR_CPUS; i++) {
		struct progress *p = &r->v[i];
		struct rtl_tick_sample *t = &rtl_ticks[i];

		if (!cpu_possible(i))
			continue;
		p->beat_ms = READ_ONCE(live[i].beat_ms);
		p->beats = READ_ONCE(live[i].beats);
		/* Low 32 bits only, sampled for progress, never scheduling. */
		p->switches = (u32)nr_context_switches_cpu(i);
		p->tick.arm = READ_ONCE(t->arm);
		p->tick.enter = READ_ONCE(t->enter);
		p->tick.leave = READ_ONCE(t->leave);
		p->tick.delta = READ_ONCE(t->delta);
		p->tick.irq_jiffies = READ_ONCE(t->irq_jiffies);
		p->tick.armed_jiffies = READ_ONCE(t->armed_jiffies);
		p->tick.null_handler = READ_ONCE(t->null_handler);
	}
}

/* Uncached, aligned word stores only. An interrupted write cannot publish
 * a partial entry. Readers validate every field they use for indexing. */
static void save(unsigned int index, struct record *r)
{
	struct slot *s;
	const u32 *src = (const u32 *)r;
	u32 *dst;
	unsigned int i;

	if (!ram || index >= SLOTS)
		return;
	s = &ram[index];
	dst = (u32 *)&s->data;
	r->seq = (u32)atomic_inc_return(&sequence);
	r->crc = checksum(r);
	WRITE_ONCE(s->valid, 0);
	mb();
	for (i = 0; i < sizeof(*r) / sizeof(u32); i++)
		WRITE_ONCE(dst[i], src[i]);
	mb();
	WRITE_ONCE(s->valid, VALID);
	mb();
}

static void report(const char *event, const struct record *r)
{
	unsigned int i;

	pr_info("rtl-diag event=%s seq=%u reason=%u cpu=%u ms=%u mhz=%u missing=%x streak=%u epc=%08x ra=%08x\n",
		event, r->seq, r->reason, r->cpu, r->ms, r->mhz, r->missing,
		r->streak, r->epc, r->ra);
	for (i = 0; i < VPE; i++) {
		const struct progress *p = &r->v[i];

		pr_info("rtl-diag event=progress seq=%u cpu=%u beat_ms=%u beats=%u cs=%u arms=%u irq=%u done=%u delta=%u irq_j=%u arm_j=%u null=%u\n",
			r->seq, i, p->beat_ms, p->beats, p->switches,
			p->tick.arm, p->tick.enter, p->tick.leave, p->tick.delta,
			p->tick.irq_jiffies, p->tick.armed_jiffies, p->tick.null_handler);
	}
}

static void boot_report(void)
{
	pr_info("rtl-diag event=boot marker_valid=%u marker=%08x reserved=%u previous=%u exception=%u\n",
		marker_valid, marker, reserved, previous.seq, exception.seq);
	if (previous.seq)
		report("previous", &previous);
	if (exception.seq && exception.seq != previous.seq)
		report("retained", &exception);
}

static u32 next_reason(u32 missing, u32 prior, u32 *count)
{
	if (!missing) {
		*count = 0;
		return prior ? RECOVERY : SAMPLE;
	}
	if (!(missing & prior)) {
		*count = 1;
		return MISS;
	}
	if (*count < U32_MAX)
		++*count;
	return STALL;
}

void rtl_flight_beat(unsigned int cpu, u32 missing, u32 interval)
{
	struct record r = {};
	u32 beats, old, elapsed, count, late;

	if (cpu >= VPE || NR_CPUS != VPE)
		return;
	beats = READ_ONCE(live[cpu].beats) + 1;
	WRITE_ONCE(live[cpu].beat_ms, now_ms());
	WRITE_ONCE(live[cpu].beats, beats);
	snapshot(&r, cpu);
	r.reason = SAMPLE;
	if (cpu) {
		/* A stalled coordinator cannot diagnose itself. No IPI or lock.
		 * Unsigned age tolerates wrap; ignore a racing newer timestamp. */
		elapsed = r.ms - r.v[0].beat_ms;
		if (interval && elapsed < 0x80000000U &&
		    elapsed > 2 * interval * 1000U &&
		    (r.v[0].beats || beats > 2)) {
			r.reason = PEER;
			r.missing |= BIT(0);
		}
		save(cpu * 2 + (beats & 1), &r);
		if (r.reason == PEER && !atomic_xchg(&leader_late, 1))
			report("leader-late", &r);
		return;
	}

	old = READ_ONCE(last_mask);
	count = READ_ONCE(streak);
	r.reason = next_reason(missing, old, &count);
	WRITE_ONCE(last_mask, missing);
	WRITE_ONCE(streak, count);
	r.missing = missing;
	r.streak = count;
	save(beats & 1, &r);
	if (r.reason == MISS)
		save(MISS_SLOT, &r);
	late = atomic_xchg(&leader_late, 0);
	if (late)
		report("leader-recovered", &r);
	if (r.reason == MISS)
		report("miss", &r);
	else if (r.reason == STALL && (count == 2 || count == 4))
		report("stall", &r);
	else if (r.reason == RECOVERY)
		report("recovered", &r);
	/* One replay when the LAN relay has had time to come up. */
	if (beats == 6) {
		boot_report();
		report("online", &r);
	}
}

void rtl_flight_fault(u32 epc, u32 ra)
{
	struct record r = {};
	unsigned int cpu = raw_smp_processor_id();

	if (cpu >= VPE || atomic_xchg(&fault_seen[cpu], 1))
		return;
	snapshot(&r, cpu);
	r.reason = OOPS;
	r.epc = epc;
	r.ra = ra;
	save(ERROR_BASE + cpu, &r);
}

/* Sample the actual PLL once at startup and after CPUFreq changes.
 * A heartbeat never needs to take clock locks or poll the PLL. */
static int rate_event(struct notifier_block *nb, unsigned long event, void *data)
{
	struct record r = {};

	if (event != CPUFREQ_POSTCHANGE)
		return NOTIFY_DONE;
	WRITE_ONCE(current_mhz, pll_ocp_freq_mhz());
	snapshot(&r, raw_smp_processor_id());
	r.reason = RATE;
	save(RATE_SLOT, &r);
	return NOTIFY_OK;
}

static struct notifier_block rate_nb = { .notifier_call = rate_event };

static int terminal(struct notifier_block *nb, unsigned long event, void *data);
static struct notifier_block panic_nb = { .notifier_call = terminal, .priority = INT_MAX };
static struct notifier_block reboot_nb = { .notifier_call = terminal };

static int terminal(struct notifier_block *nb, unsigned long event, void *data)
{
	struct record r = {};

	snapshot(&r, raw_smp_processor_id());
	r.reason = nb == &panic_nb ? PANIC : RESTART;
	save(nb == &panic_nb ? PANIC_SLOT : RESTART_SLOT, &r);
	return NOTIFY_DONE;
}

static int flight_show(struct seq_file *m, void *arg)
{
	struct record r = {};
	unsigned int i;

	snapshot(&r, raw_smp_processor_id());
	seq_printf(m, "marker_valid=%u marker=%08x reserved=%u previous=%u exception=%u ms=%u mhz=%u missing=%x streak=%u\n",
		marker_valid, marker, reserved, previous.seq, exception.seq,
		r.ms, r.mhz, r.missing, r.streak);
	for (i = 0; i < VPE; i++) {
		struct progress *p = &r.v[i];

		seq_printf(m, "cpu=%u beat_ms=%u beats=%u cs=%u arms=%u irq=%u done=%u delta=%u irq_j=%u arm_j=%u null=%u\n",
			i, p->beat_ms, p->beats, p->switches, p->tick.arm,
			p->tick.enter, p->tick.leave, p->tick.delta, p->tick.irq_jiffies,
			p->tick.armed_jiffies, p->tick.null_handler);
	}
	return 0;
}

static int __init flight_init(void)
{
	unsigned int i, j;

	if (reserved) {
		ram = (struct slot *)CKSEG1ADDR(LOG_PAGE);
		for (i = 0; i < SLOTS; i++) {
			struct record r;
			u32 *dst = (u32 *)&r;
			const u32 *src = (const u32 *)&ram[i].data;

			if (READ_ONCE(ram[i].valid) != VALID)
				continue;
			for (j = 0; j < sizeof(r) / sizeof(u32); j++)
				dst[j] = READ_ONCE(src[j]);
			WRITE_ONCE(ram[i].valid, 0);
			if (!valid_record(&r))
				continue;
			if (r.seq > previous.seq)
				previous = r;
			if ((r.reason == OOPS || r.reason == PANIC) &&
			    (!exception.seq || (r.reason == OOPS && exception.reason != OOPS)))
				exception = r;
		}
		mb();
	}
	WRITE_ONCE(current_mhz, pll_ocp_freq_mhz());
	if (cpufreq_register_notifier(&rate_nb, CPUFREQ_TRANSITION_NOTIFIER))
		pr_warn("rtl-diag event=rate-unavailable\n");
	boot_report();
	atomic_notifier_chain_register(&panic_notifier_list, &panic_nb);
	register_reboot_notifier(&reboot_nb);
	if (!proc_create_single("rtl_flight", 0400, NULL, flight_show))
		pr_warn("rtl-diag event=proc-unavailable\n");
	return 0;
}
subsys_initcall(flight_init);
#endif
