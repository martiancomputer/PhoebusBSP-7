// SPDX-License-Identifier: GPL-2.0-or-later
/* Read-only, root-only live reserved-page accounting. No memory is reclaimed. */
#include <linux/capability.h>
#include <linux/debugfs.h>
#include <linux/init.h>
#include <linux/memblock.h>
#include <linux/mm.h>
#include <linux/mmzone.h>
#include <linux/page_ext.h>
#include <linux/seq_file.h>
#include <linux/sched.h>
#include <linux/sizes.h>
#include <asm/io.h>
#include <asm/pgtable.h>
#include <asm/sections.h>

#ifdef CONFIG_ARCH_KEEP_MEMBLOCK
struct diag_range {
	phys_addr_t start, end;
	const char *owner;
};

static bool overlaps(phys_addr_t start, phys_addr_t end,
		     const struct diag_range *range)
{
	return start < range->end && end > range->start;
}

static void report_range(struct seq_file *m, const char *kind,
			const struct diag_range *range)
{
	seq_printf(m, "%s %s 0x%llx 0x%llx bytes=%llu\n", kind, range->owner,
		   (u64)range->start, (u64)range->end,
		   (u64)(range->end - range->start));
}

static int memory_diag_show(struct seq_file *m, void *unused)
{
	/* This adapter is for the flatmem RTL9607C platform, without hotplug. */
	struct diag_range owners[32];
	struct pglist_data *pgdat;
	unsigned long physical = 0, valid = 0, reserved = 0, stale = 0;
	unsigned long invalid = 0, unmatched = 0, run_start = 0, run_end = 0;
	unsigned long owner_pages[ARRAY_SIZE(owners) + 1] = { 0 };
	unsigned int count = 0, region, j;
	int run_owner = -1;
	struct diag_range init = { __pa_symbol(__init_begin),
				 __pa_symbol(__init_end), "init-released-or-live" };

#define OWNER(first, last, label) do { \
	if (count < ARRAY_SIZE(owners)) \
		owners[count++] = (struct diag_range){ (first), (last), (label) }; \
} while (0)
	OWNER(__pa_symbol(_text), __pa_symbol(__init_begin), "kernel-permanent");
	OWNER(__pa_symbol(__bss_start), __pa_symbol(__bss_stop), "kernel-bss");
#ifdef CONFIG_FLATMEM
	for_each_online_pgdat(pgdat) {
		unsigned long start, end, offset;
		phys_addr_t base;

		if (!pgdat->node_spanned_pages || !pgdat->node_mem_map)
			continue;
		/* Same alignment/offset calculation as mm/mm_init.c. */
		start = pgdat->node_start_pfn & ~(MAX_ORDER_NR_PAGES - 1);
		offset = pgdat->node_start_pfn - start;
		end = ALIGN(pgdat_end_pfn(pgdat), MAX_ORDER_NR_PAGES);
		base = virt_to_phys(pgdat->node_mem_map - offset);
		OWNER(base, base + (end - start) * sizeof(struct page), "struct-page-array");
#ifdef CONFIG_PAGE_EXTENSION
		if (pgdat->node_page_ext && page_ext_size) {
			unsigned long pages = pgdat->node_spanned_pages;

			if (!IS_ALIGNED(pgdat->node_start_pfn, MAX_ORDER_NR_PAGES) ||
			    !IS_ALIGNED(pgdat_end_pfn(pgdat), MAX_ORDER_NR_PAGES))
				pages += MAX_ORDER_NR_PAGES;
			base = virt_to_phys(pgdat->node_page_ext);
			OWNER(base, base + pages * page_ext_size, "page-extension-array");
		}
#endif
	}
#endif
	if (empty_zero_page)
		OWNER(__pa(empty_zero_page), __pa(empty_zero_page) +
		      zero_page_mask + PAGE_SIZE, "mips-zero-pages");
#undef OWNER
	seq_puts(m, "RTL9607C-MEMORY-1\n");
	seq_printf(m, "page_size %lu\nstruct_page_size %zu\nmanaged_pages %lu\n",
		   PAGE_SIZE, sizeof(struct page), totalram_pages());
	seq_puts(m, "policy live-PageReserved-not-stale-memblock; ranges-end-exclusive; shared-boundary-page-first-owner\n");
	for (j = 0; j < count; j++)
		report_range(m, "object", &owners[j]);
	report_range(m, "object", &init);
	for (region = 0; region < memblock.reserved.cnt; region++) {
		struct memblock_region *r = &memblock.reserved.regions[region];
		struct diag_range range = { r->base, r->base + r->size, "memblock" };

		report_range(m, "reservation", &range);
	}
	for (region = 0; region < memblock.memory.cnt; region++) {
		struct memblock_region *r = &memblock.memory.regions[region];
		unsigned long pfn, end = PFN_DOWN(r->base + r->size);

		for (pfn = PFN_UP(r->base); pfn < end; pfn++) {
			phys_addr_t base = PFN_PHYS(pfn);
			int owner = -1;

			physical++;
			if (!pfn_valid(pfn)) {
				invalid++;
			} else {
				valid++;
				if (PageReserved(pfn_to_page(pfn))) {
					reserved++;
					for (j = 0; j < count; j++)
						if (overlaps(base, base + PAGE_SIZE, &owners[j]))
							break;
					owner = j;
					owner_pages[j]++;
					if (j == count)
						unmatched++;
				} else if (memblock_is_region_reserved(base, PAGE_SIZE)) {
					stale++;
				}
			}
			if (owner != run_owner || (run_owner >= 0 && pfn != run_end)) {
				if (run_owner >= 0)
					seq_printf(m, "reserved %s 0x%llx 0x%llx pages=%lu\n",
						   run_owner == count ? "unattributed-boot-reservation" : owners[run_owner].owner,
						   (u64)PFN_PHYS(run_start), (u64)PFN_PHYS(run_end), run_end - run_start);
				run_start = pfn;
				run_owner = owner;
			}
			run_end = pfn + 1;
			if (!(pfn & 1023))
				cond_resched();
		}
	}
	if (run_owner >= 0)
		seq_printf(m, "reserved %s 0x%llx 0x%llx pages=%lu\n",
			   run_owner == count ? "unattributed-boot-reservation" : owners[run_owner].owner,
			   (u64)PFN_PHYS(run_start), (u64)PFN_PHYS(run_end), run_end - run_start);
	for (j = 0; j <= count; j++)
		seq_printf(m, "owner_pages %s %lu\n", j == count ?
			   "unattributed-boot-reservation" : owners[j].owner, owner_pages[j]);
	seq_printf(m, "totals physical=%lu valid=%lu invalid=%lu reserved=%lu managed=%lu unaccounted=%ld stale_memblock_nonreserved=%lu unattributed=%lu\n",
		   physical, valid, invalid, reserved, totalram_pages(),
		   (long)valid - (long)reserved - (long)totalram_pages(), stale, unmatched);
	return 0;
}

static int memory_diag_open(struct inode *inode, struct file *file)
{
	if (!capable(CAP_SYS_ADMIN))
		return -EPERM;
	return single_open(file, memory_diag_show, NULL);
}

static const struct file_operations memory_diag_fops = {
	.owner = THIS_MODULE,
	.open = memory_diag_open,
	.read = seq_read,
	.llseek = seq_lseek,
	.release = single_release,
};

static int __init memory_diag_init(void)
{
	debugfs_create_file("rtl9607c-memory", 0400, NULL, NULL, &memory_diag_fops);
	return 0;
}
late_initcall(memory_diag_init);
#endif /* CONFIG_ARCH_KEEP_MEMBLOCK */
