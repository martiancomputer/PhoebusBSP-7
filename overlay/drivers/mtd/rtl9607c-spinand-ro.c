// SPDX-License-Identifier: GPL-2.0-only
/* RTL9607C stock-compatible SPI-NAND reader.
 * Register protocol and BCH layout follow AX10v3_GPL's luna_mtd_nand.
 * Program and erase are restricted to the selected physical system partition.
 * Physical offsets are preserved; this does NOT implement vendor skip-BBT.
 */
#include <linux/bitops.h>
#include <linux/delay.h>
#include <linux/dma-mapping.h>
#include <linux/io.h>
#include <linux/iopoll.h>
#include <linux/module.h>
#include <linux/jiffies.h>
#include <linux/ktime.h>
#include <linux/unaligned.h>
#include <linux/mtd/mtd.h>
#include <linux/mtd/partitions.h>
#include <linux/mutex.h>
#include <linux/of.h>
#include <linux/platform_device.h>
#include <linux/sizes.h>

#define PAGE_BYTES 2048
#define OOB_BYTES 64
#define BLOCK_BYTES (PAGE_BYTES * 64)
#define CHIP_BYTES SZ_128M
#define SCRATCH_OFF 2176 /* cacheline-aligned six tag + ten BCH bytes */
#define BUF_BYTES 4096
#define DMA_ADDRESS_LIMIT SZ_256M
#define SN_CFG 0x00
#define SN_CS 0x04
#define SN_WCMD 0x08
#define SN_RCMD 0x0c
#define SN_RDATA 0x10
#define SN_WDATA 0x14
#define SN_DMA_TRIG 0x18
#define SN_DMA_ADDR 0x1c
#define SN_DMA_LEN 0x24
#define SN_DMA_BUSY (BIT(1) | BIT(2) | BIT(5))
#define SN_STATUS 0x40
#define ECC_CFG 0x00
#define ECC_TRIG 0x08
#define ECC_DATA 0x0c
#define ECC_TAG 0x10
#define ECC_STATUS 0x14
#define ECC_IRQ 0x18

enum nand_buf_owner { NAND_BUF_CPU, NAND_BUF_NAND, NAND_BUF_BCH };

struct nand_read_buf {
	u8 *cpu;
	dma_addr_t dma;
	enum nand_buf_owner owner;
};

struct phoebus_nand {
	struct device *dev;
	void __iomem *sn, *ecc;
	struct mutex lock;
	struct mtd_info mtd;
	u8 *buf;
	dma_addr_t dma;
	u64 pages, raw_pages, corrected, failed, timeouts, bad_queries, marker_reads;
	u64 bch_sectors;
	u32 last_page, last_ecc, last_ecc_page;
	bool poisoned, dma_active, fast_read;
	u8 read_width;
	struct nand_read_buf read_buf[2], *active_read;
	u64 dma_pages, overlapped_pages, late_ready;
};

#ifdef CONFIG_RTL9607C_SINGLE_UBI_LAYOUT
#define SYSTEM_START 0x200000ULL
#define SYSTEM_END   0x8000000ULL
#define SYSTEM_PARTITION "system"
#else
#define SYSTEM_START 0x3500000ULL
#define SYSTEM_END   0x6800000ULL
#define SYSTEM_PARTITION "ubi_device_1"
#endif

static const struct mtd_partition stock_parts[] = {
	{ .name = "boot", .offset = 0, .size = SZ_1M, .mask_flags = MTD_WRITEABLE },
	{ .name = "env", .offset = SZ_1M, .size = SZ_1M, .mask_flags = MTD_WRITEABLE },
#ifdef CONFIG_RTL9607C_SINGLE_UBI_LAYOUT
	{ .name = "system", .offset = SYSTEM_START, .size = SYSTEM_END - SYSTEM_START },
#else
	{ .name = "ubi_device", .offset = 0x200000, .size = 0x3300000, .mask_flags = MTD_WRITEABLE },
	{ .name = "ubi_device_1", .offset = 0x3500000, .size = 0x3300000 },
	{ .name = "userconfig", .offset = 0x6800000, .size = SZ_8M, .mask_flags = MTD_WRITEABLE },
	{ .name = "tp_data", .offset = 0x7000000, .size = SZ_8M, .mask_flags = MTD_WRITEABLE },
	{ .name = "paniclog", .offset = 0x7800000, .size = SZ_4M, .mask_flags = MTD_WRITEABLE },
	{ .name = "defaults", .offset = 0x7c00000, .size = SZ_4M, .mask_flags = MTD_WRITEABLE },
#endif
};

/* The GPL driver uses native-endian volatile MMIO, not little-endian readl. */
static u32 rd(void __iomem *base, unsigned int reg)
{
	return __raw_readl(base + reg);
}

static void wr(void __iomem *base, unsigned int reg, u32 value)
{
	__raw_writel(value, base + reg);
	/* Order native-endian controller writes before polling or DMA kickoff. */
	wmb();
}

static int sn_wait(struct phoebus_nand *n)
{
	u32 status;
	int ret;

	/* Preserve the established programming path's wait behaviour. Only
	 * read operations opt into the short atomic poll under the mutex.
	 */
	if (!n->fast_read) {
		ret = read_poll_timeout(rd, status, !(status & BIT(3)), 1, 2000,
					false, n->sn, SN_STATUS);
	} else {
		if (!(rd(n->sn, SN_STATUS) & BIT(3)))
			return 0;
		ret = read_poll_timeout_atomic(rd, status, !(status & BIT(3)), 1, 2000,
					       false, n->sn, SN_STATUS);
	}
	if (ret) {
		n->timeouts++;
		n->poisoned = true;
		dev_err_ratelimited(n->dev, "controller timeout; buffers quarantined\n");
	}
	return ret;
}

static int sn_tx(struct phoebus_nand *n, u32 word, unsigned int len)
{
	int ret = sn_wait(n);

	if (ret)
		return ret;
	wr(n->sn, SN_WCMD, len - 1);
	wr(n->sn, SN_WDATA, word);
	return sn_wait(n);
}

static int sn_rx(struct phoebus_nand *n, u8 *buf, unsigned int len)
{
	unsigned int i, chunk;
	u32 word;
	int ret;

	while (len) {
		chunk = min(len, 4U);
		wr(n->sn, SN_RCMD, chunk - 1);
		ret = sn_wait(n);
		if (ret)
			return ret;
		word = rd(n->sn, SN_RDATA);
		for (i = 0; i < chunk; i++)
			buf[i] = word >> (24 - i * 8);
		buf += chunk;
		len -= chunk;
	}
	return 0;
}

/* GEN2 CS writes are asynchronous. Observe deassertion before another
 * command, otherwise rapid cache reads can merge and return all ones.
 */
static int sn_select(struct phoebus_nand *n, bool inactive)
{
	u32 status;
	int ret;

	if (n->dma_active)
		return -EBUSY;
	ret = sn_wait(n);
	if (ret)
		return ret;
	wr(n->sn, SN_CS, inactive);
	if (!!(rd(n->sn, SN_STATUS) & BIT(0)) == inactive)
		return 0;
	ret = read_poll_timeout_atomic(rd, status,
				       !!(status & BIT(0)) == inactive, 1, 2000,
				       false, n->sn, SN_STATUS);
	if (ret) {
		n->timeouts++;
		n->poisoned = true;
		dev_err_ratelimited(n->dev, "chip select timeout (inactive=%u status=%08x)\n",
				    inactive, status);
	}
	return ret;
}

static int sn_feature(struct phoebus_nand *n, u8 addr, u8 *val)
{
	int ret, endret;

	ret = sn_select(n, false);
	if (ret)
		return ret;
	ret = sn_tx(n, (0x0fU << 24) | (addr << 16), 2);
	if (!ret)
		ret = sn_rx(n, val, 1);
	endret = sn_select(n, true);
	return ret ? ret : endret;
}

static int sn_start_page(struct phoebus_nand *n, u32 page)
{
	int ret, endret;

	if (n->poisoned)
		return -EIO;
	if (page >= CHIP_BYTES / PAGE_BYTES)
		return -EINVAL;
	ret = sn_select(n, false);
	if (ret)
		return ret;
	ret = sn_tx(n, (0x13U << 24) | page, 4);
	endret = sn_select(n, true);
	return ret ? ret : endret;
}

static int sn_finish_page(struct phoebus_nand *n, u32 page)
{
	u64 deadline = ktime_get_ns() + 10 * NSEC_PER_MSEC;
	unsigned int remaining = 10000;
	bool expired = false;
	u8 status;
	int ret;

	for (;;) {
		ret = sn_feature(n, 0xc0, &status);
		if (ret)
			return ret;
		if (!(status & BIT(0))) {
			if (expired)
				n->late_ready++;
			n->last_page = page;
			return 0;
		}

		/* A task can be preempted after sampling BUSY. As in iopoll,
		 * require a fresh sample after expiry before quarantining all
		 * flash I/O. Never retry a failed command or restart the read.
		 */
		if (expired)
			break;
		expired = --remaining == 0 || ktime_get_ns() >= deadline;
		if (!expired)
			udelay(1);
	}
	n->timeouts++;
	n->poisoned = true;
	dev_err_ratelimited(n->dev, "page %u still busy after final status read (%02x)\n",
			    page, status);
	return -ETIMEDOUT;
}

static int sn_load_page(struct phoebus_nand *n, u32 page)
{
	int ret = sn_start_page(n, page);

	return ret ? ret : sn_finish_page(n, page);
}

static bool sn_read_buffer_valid(struct phoebus_nand *n,
				 struct nand_read_buf *buf)
{
	return buf && (buf == &n->read_buf[0] || buf == &n->read_buf[1]) &&
		buf->cpu && buf->owner == NAND_BUF_CPU;
}

/* DMA always targets an entire private page+OOB, never caller memory. */
static int sn_cache_begin(struct phoebus_nand *n, struct nand_read_buf *buf)
{
	dma_addr_t dma;
	int ret;

	if (n->poisoned)
		return -EIO;
	if (n->dma_active)
		return -EBUSY;
	if ((buf && !sn_read_buffer_valid(n, buf)) || (!buf && !n->buf))
		return -EINVAL;
	dma = buf ? buf->dma : n->dma;
	if (!IS_ALIGNED(dma, 32) || dma > DMA_ADDRESS_LIMIT - BUF_BYTES)
		return -EINVAL;
	ret = sn_select(n, false);
	if (ret)
		return ret;
	ret = sn_tx(n, n->read_width == 2 ? 0x6b000000 :
			  n->read_width == 1 ? 0x3b000000 : 0x03000000, 4);
	if (ret)
		goto deselect;
	if (buf) {
		dma_sync_single_for_device(n->dev, dma, BUF_BYTES, DMA_BIDIRECTIONAL);
		buf->owner = NAND_BUF_NAND;
	}
	dma_wmb();
	wr(n->sn, SN_DMA_ADDR, dma);
	wr(n->sn, SN_DMA_LEN, (n->read_width << 28) | (PAGE_BYTES + OOB_BYTES));
	ret = sn_wait(n);
	if (ret)
		goto deselect;
	n->active_read = buf;
	n->dma_active = true;
	wr(n->sn, SN_DMA_TRIG, 0); /* Read, never program. */
	return 0;
deselect:
	if (!n->dma_active)
		sn_select(n, true);
	return ret;
}

static int sn_cache_finish(struct phoebus_nand *n)
{
	struct nand_read_buf *buf = n->active_read;
	u32 status;
	int ret;

	if (!n->dma_active)
		return -EINVAL;
	ret = read_poll_timeout_atomic(rd, status, !(status & SN_DMA_BUSY),
				       1, 2000, false, n->sn, SN_STATUS);
	if (!ret)
		ret = sn_wait(n);
	if (ret) {
		/* Either ASIC may still own memory. Never unmap/free on timeout. */
		n->poisoned = true;
		n->timeouts++;
		dev_err_ratelimited(n->dev, "NAND DMA timeout; buffers quarantined\n");
		return ret;
	}
	dma_rmb();
	if (buf) {
		dma_sync_single_for_cpu(n->dev, buf->dma, BUF_BYTES, DMA_BIDIRECTIONAL);
		buf->owner = NAND_BUF_CPU;
	}
	n->active_read = NULL;
	n->dma_active = false;
	n->dma_pages++;
	return sn_select(n, true);
}

static int sn_cache_read(struct phoebus_nand *n, unsigned int column,
			 u8 *buf, unsigned int len)
{
	int ret, endret;

	if (n->poisoned || n->dma_active)
		return -EIO;
	if (!len || column >= PAGE_BYTES + OOB_BYTES ||
	    len > PAGE_BYTES + OOB_BYTES - column)
		return -EINVAL;
	if (!column && buf == n->buf && len == PAGE_BYTES + OOB_BYTES) {
		ret = sn_cache_begin(n, NULL);
		return ret ? ret : sn_cache_finish(n);
	}
	ret = sn_select(n, false);
	if (ret)
		return ret;
	/* Small marker reads keep the stock single-lane PIO command. */
	ret = sn_tx(n, 0x03000000 | (column << 8), 4);
	if (!ret)
		ret = sn_rx(n, buf, len);
	endret = sn_select(n, true);
	return ret ? ret : endret;
}

static int sn_read_page(struct phoebus_nand *n, u32 page,
			struct nand_read_buf *buf)
{
	int ret = sn_load_page(n, page);

	if (!ret)
		ret = sn_cache_begin(n, buf);
	if (!ret)
		ret = sn_cache_finish(n);
	return ret;
}

static int sn_page(struct phoebus_nand *n, u32 page)
{
	int ret = sn_read_page(n, page, NULL);

	if (!ret)
		n->pages++;
	return ret;
}

static int erased_sector(const u8 *data, const u8 *tag)
{
	unsigned int i, flips = 0;
	u32 word;

	for (i = 0; i < 512; i += sizeof(word)) {
		word = get_unaligned((const u32 *)(data + i));
		if (word != ~0U) {
			flips += hweight32(~word);
			if (flips > 4)
				return -1;
		}
	}
	for (i = 0; i < 16; i += sizeof(word)) {
		word = get_unaligned((const u32 *)(tag + i));
		if (word != ~0U) {
			flips += hweight32(~word);
			if (flips > 4)
				return -1;
		}
	}
	return flips;
}

/* Partial syncs are permitted by the DMA API. Only this sector and the
 * isolated scratch line belong to BCH; the rest of this mapping is untouched.
 */
static void sn_bch_device(struct phoebus_nand *n, struct nand_read_buf *buf,
			  unsigned int sector)
{
	if (!buf)
		return;
	dma_sync_single_for_device(n->dev, buf->dma + sector * 512, 512,
				   DMA_BIDIRECTIONAL);
	dma_sync_single_for_device(n->dev, buf->dma + SCRATCH_OFF, 32,
				   DMA_BIDIRECTIONAL);
	buf->owner = NAND_BUF_BCH;
}

static void sn_bch_cpu(struct phoebus_nand *n, struct nand_read_buf *buf,
		       unsigned int sector)
{
	if (!buf)
		return;
	dma_sync_single_for_cpu(n->dev, buf->dma + sector * 512, 512,
				DMA_BIDIRECTIONAL);
	dma_sync_single_for_cpu(n->dev, buf->dma + SCRATCH_OFF, 32,
				DMA_BIDIRECTIONAL);
	buf->owner = NAND_BUF_CPU;
}

static int bch_decode_buffer(struct phoebus_nand *n, struct nand_read_buf *buf)
{
	u8 *data, *tag;
	dma_addr_t dma;
	u8 packed[16] __aligned(4);
	unsigned int sector, bits, max_bits = 0;
	u32 cfg, status;
	int ret;
	bool ecc_error = false;

	if ((buf && !sn_read_buffer_valid(n, buf)) ||
	    (n->dma_active && n->active_read == buf))
		return -EBUSY;
	data = buf ? buf->cpu : n->buf;
	dma = buf ? buf->dma : n->dma;
	tag = data + SCRATCH_OFF;
	for (sector = 0; sector < 4; sector++) {
		memcpy(packed, data + PAGE_BYTES + sector * 6, 6);
		memcpy(packed + 6, data + PAGE_BYTES + 24 + sector * 10, 10);
		ret = erased_sector(data + sector * 512, packed);
		if (ret >= 0) {
			if (ret) {
				memset(data + sector * 512, 0xff, 512);
				memset(data + PAGE_BYTES + sector * 6, 0xff, 6);
				memset(data + PAGE_BYTES + 24 + sector * 10, 0xff, 10);
			}
			n->mtd.ecc_stats.corrected += ret;
			n->corrected += ret;
			max_bits = max_t(unsigned int, max_bits, ret);
			continue;
		}
		memcpy(tag, packed, sizeof(packed));
		sn_bch_device(n, buf, sector);
		cfg = (rd(n->ecc, ECC_CFG) & ~GENMASK(29, 28)) | BIT(20);
		wr(n->ecc, ECC_CFG, cfg);
		wr(n->ecc, ECC_IRQ, BIT(0));
		wr(n->ecc, ECC_TAG, dma + SCRATCH_OFF);
		wr(n->ecc, ECC_DATA, dma + sector * 512);
		dma_wmb();
		n->bch_sectors++;
		n->last_ecc_page = n->last_page;
		wr(n->ecc, ECC_TRIG, 0);
		ret = read_poll_timeout_atomic(rd, status, !(status & 3), 1, 2000,
					       false, n->ecc, ECC_STATUS);
		n->last_ecc = status;
		if (ret) {
			n->timeouts++;
			n->poisoned = true;
			dev_err_ratelimited(n->dev, "BCH timeout; buffers quarantined\n");
			return ret;
		}
		dma_rmb();
		sn_bch_cpu(n, buf, sector);
		bits = (status >> 12) & 0xff;
		if ((status & BIT(8)) || bits > 6) {
			n->mtd.ecc_stats.failed++;
			n->failed++;
			ecc_error = true;
			dev_warn_ratelimited(n->dev, "uncorrectable BCH page=%u sector=%u status=%08x\n",
					    n->last_page, sector, status);
			continue;
		}
		n->mtd.ecc_stats.corrected += bits;
		n->corrected += bits;
		max_bits = max(max_bits, bits);
		if (bits)
			memcpy(data + PAGE_BYTES + sector * 6, tag, 6);
	}
	return ecc_error ? -EBADMSG : (int)max_bits;
}

static int bch_decode(struct phoebus_nand *n)
{
	return bch_decode_buffer(n, NULL);
}

static int nand_read_oob(struct mtd_info *mtd, loff_t from, struct mtd_oob_ops *ops)
{
	struct phoebus_nand *n = mtd->priv;
	struct nand_read_buf *page_buf = n->read_buf[0].cpu ? &n->read_buf[0] : NULL;
	struct nand_read_buf *next_buf = n->read_buf[1].cpu ? &n->read_buf[1] : NULL;
	size_t data_left = ops->len, oob_left = ops->ooblen, chunk;
	unsigned int off = from % PAGE_BYTES, oob_off = ops->ooboffs;
	unsigned int avail = ops->mode == MTD_OPS_AUTO_OOB ? 20 : OOB_BYTES;
	u32 page = from / PAGE_BYTES;
	int ret = 0, max_bits = 0;
	bool ecc_error = false, array_pending = false, ready = false, more;
	u8 *data;

	if (ops->mode != MTD_OPS_RAW && ops->mode != MTD_OPS_PLACE_OOB &&
	    ops->mode != MTD_OPS_AUTO_OOB)
		return -EINVAL;
	if (oob_left && oob_off >= avail)
		return -EINVAL;
	ops->retlen = ops->oobretlen = 0;
	mutex_lock(&n->lock);
	n->fast_read = true;
	if (n->poisoned) {
		ret = -EIO;
		goto out;
	}
	while (data_left || oob_left) {
		if (page >= CHIP_BYTES / PAGE_BYTES) {
			ret = -EINVAL;
			break;
		}
		if (ready) {
			ready = false;
			ret = 0;
			n->last_page = page;
		} else {
			ret = array_pending ? sn_finish_page(n, page) : sn_load_page(n, page);
			array_pending = false;
			if (!ret)
				ret = sn_cache_begin(n, page_buf);
			if (!ret)
				ret = sn_cache_finish(n);
		}
		if (ret)
			break;
		n->pages++;
		more = page + 1 < CHIP_BYTES / PAGE_BYTES &&
			(data_left > PAGE_BYTES - off || oob_left > avail - oob_off);
		if (more) {
			ret = sn_start_page(n, page + 1);
			array_pending = !ret;
			if (!ret && next_buf) {
				ret = sn_finish_page(n, page + 1);
				array_pending = false;
				if (!ret) {
					ret = sn_cache_begin(n, next_buf);
					if (!ret)
						n->overlapped_pages++;
				}
				n->last_page = page;
			}
		}
		if (!ret && ops->mode != MTD_OPS_RAW)
			ret = bch_decode_buffer(n, page_buf);
		else if (!ret)
			n->raw_pages++;
		if (ret == -EBADMSG) {
			ecc_error = true;
			ret = 0;
		}
		if (ret < 0)
			break;
		max_bits = max(max_bits, ret);
		data = page_buf ? page_buf->cpu : n->buf;
		chunk = min_t(size_t, data_left, PAGE_BYTES - off);
		if (chunk) {
			memcpy(ops->datbuf + ops->retlen, data + off, chunk);
			ops->retlen += chunk;
			data_left -= chunk;
		}
		chunk = min_t(size_t, oob_left, avail - oob_off);
		if (chunk) {
			memcpy(ops->oobbuf + ops->oobretlen,
			       data + PAGE_BYTES + oob_off +
			       (ops->mode == MTD_OPS_AUTO_OOB ? 2 : 0), chunk);
			ops->oobretlen += chunk;
			oob_left -= chunk;
		}
		if (n->dma_active) {
			ret = sn_cache_finish(n);
			if (ret)
				break;
			swap(page_buf, next_buf);
			ready = true;
		}
		off = oob_off = 0;
		page++;
		cond_resched(); /* No NAND cache DMA is active across a voluntary yield. */
	}
	/* Drain the independent SPI engine even when BCH failed. A timed-out
	 * engine is never reused or freed; the caller receives the original error.
	 */
	if (n->dma_active) {
		int endret = sn_cache_finish(n);

		if (endret && ret >= 0)
			ret = endret;
	}
	if (array_pending && !n->poisoned) {
		int endret = sn_finish_page(n, page + 1);

		if (endret && ret >= 0)
			ret = endret;
	}
out:
	n->fast_read = false;
	mutex_unlock(&n->lock);
	return ret < 0 ? ret : ecc_error ? -EBADMSG : max_bits;
}

/* Physical controller guard also protects whole-chip MTD accesses. */
static bool env_write_range(loff_t pos, u64 len, u32 alignment)
{
 return alignment && pos >= SYSTEM_START && pos < SYSTEM_END && len &&
        len <= SYSTEM_END - pos && !(pos % alignment) && !(len % alignment);
}

static int sn_command(struct phoebus_nand *n, u32 word, unsigned int bytes)
{
	int ret;

	wr(n->sn, SN_CS, 0);
	ret = sn_tx(n, word, bytes);
	wr(n->sn, SN_CS, 1);
	return ret;
}

static int sn_env_write_enable(struct phoebus_nand *n)
{
	u8 protection, status;
	int ret;

	if (n->poisoned)
		return -EIO;
	/* Do not unlock or change chip features, OTP, QE or on-die ECC. */
	ret = sn_feature(n, 0xa0, &protection);
	if (ret)
		return ret;
	if (protection)
		return -EROFS;
	ret = sn_command(n, 0x06000000, 1);
	if (!ret)
		ret = sn_feature(n, 0xc0, &status);
	if (!ret && !(status & BIT(1)))
		ret = -EACCES;
	return ret;
}

static int sn_mutation_ready(struct phoebus_nand *n, u8 failure)
{
	unsigned long deadline = jiffies + msecs_to_jiffies(3000);
	u8 status;
	int ret;

	do {
		ret = sn_feature(n, 0xc0, &status);
		if (ret)
			return ret;
		if (!(status & 1))
			return status & failure ? -EIO : 0;
		udelay(50);
		cond_resched();
	} while (time_before(jiffies, deadline));
	n->poisoned = true;
	return -ETIMEDOUT;
}

static int sn_env_good_block(struct phoebus_nand *n, u32 offset)
{
	u8 marker;
	int ret = sn_load_page(n, (offset / BLOCK_BYTES) * 64);

	if (!ret)
		ret = sn_cache_read(n, PAGE_BYTES, &marker, 1);
	return ret ? ret : marker == 0xff ? 0 : -EIO;
}

static int env_bch_encode(struct phoebus_nand *n)
{
	u8 *tag = n->buf + SCRATCH_OFF;
	u32 status, cfg;
	unsigned int sector;
	int ret;

	memset(n->buf + PAGE_BYTES, 0xff, OOB_BYTES);
	for (sector = 0; sector < 4; sector++) {
		memset(tag, 0xff, 16);
		cfg = (rd(n->ecc, ECC_CFG) & ~GENMASK(29, 28)) | BIT(20);
		wr(n->ecc, ECC_CFG, cfg);
		wr(n->ecc, ECC_IRQ, BIT(0));
		wr(n->ecc, ECC_TAG, n->dma + SCRATCH_OFF);
		wr(n->ecc, ECC_DATA, n->dma + sector * 512);
		wmb();
		wr(n->ecc, ECC_TRIG, 1); /* GEN2 dmawren: encode into RAM only */
		ret = read_poll_timeout(rd, status, !(status & 3), 1, 2000,
					false, n->ecc, ECC_STATUS);
		if (ret) {
			n->poisoned = true;
			return ret;
		}
		rmb();
		memcpy(n->buf + PAGE_BYTES + 24 + sector * 10, tag + 6, 10);
	}
	return 0;
}

static int nand_slot_write_locked(struct mtd_info *mtd, loff_t to, size_t len,
			  size_t *retlen, const u8 *data)
{
	struct phoebus_nand *n = mtd->priv;
	u64 off, end = to + (u64)len;
	int ret = 0;

	*retlen = 0;
	if (!env_write_range(to, len, PAGE_BYTES))
		return -EROFS;
	for (off = to - to % BLOCK_BYTES; off < end; off += BLOCK_BYTES) {
		ret = sn_env_good_block(n, off);
		if (ret)
			return ret;
	}
	while (len) {
		unsigned int i, chunk;
		u32 page = to / PAGE_BYTES;

		memcpy(n->buf, data, PAGE_BYTES);
		ret = env_bch_encode(n);
		if (ret)
			break;
		ret = sn_env_write_enable(n);
		if (ret)
			break;
		wr(n->sn, SN_CS, 0);
		ret = sn_tx(n, 0x02000000, 3); /* PROGRAM LOAD, column zero */
		for (i = 0; !ret && i < PAGE_BYTES + OOB_BYTES; i += chunk) {
			u32 word = 0;
			chunk = min_t(unsigned int, 4, PAGE_BYTES + OOB_BYTES - i);
			for (unsigned int j = 0; j < chunk; j++)
				word |= (u32)n->buf[i + j] << (24 - 8 * j);
			ret = sn_tx(n, word, chunk);
		}
		wr(n->sn, SN_CS, 1);
		if (!ret)
			ret = sn_command(n, 0x10000000 | page, 4);
		if (!ret)
			ret = sn_mutation_ready(n, BIT(3));
		/* Clear WEL even after a failed load/execute; never leave it armed. */
		if (!n->poisoned)
			sn_command(n, 0x04000000, 1);
		if (ret)
			break;
		to += PAGE_BYTES; data += PAGE_BYTES; len -= PAGE_BYTES;
		*retlen += PAGE_BYTES;
		cond_resched();
	}
	return ret;
}

static int nand_slot_erase_locked(struct mtd_info *mtd, struct erase_info *instr)
{
	struct phoebus_nand *n = mtd->priv;
	u64 off;
	int ret;

	if (!env_write_range(instr->addr, instr->len, BLOCK_BYTES))
		return -EROFS;
	for (off = instr->addr; off < instr->addr + instr->len; off += BLOCK_BYTES) {
		ret = sn_env_good_block(n, off);
		if (ret)
			return ret;
	}
	for (off = instr->addr; off < instr->addr + instr->len; off += BLOCK_BYTES) {
		ret = sn_env_write_enable(n);
		if (!ret)
			ret = sn_command(n, 0xd8000000 | (off / PAGE_BYTES), 4);
		if (!ret)
			ret = sn_mutation_ready(n, BIT(2));
		if (!n->poisoned)
			sn_command(n, 0x04000000, 1);
		if (ret)
			return ret;
	}
	return 0;
}
static int nand_slot_write(struct mtd_info *mtd, loff_t to, size_t len,
                           size_t *retlen, const u8 *data)
{
 struct phoebus_nand *n = mtd->priv;
 int ret;
 mutex_lock(&n->lock);
 ret = nand_slot_write_locked(mtd, to, len, retlen, data);
 mutex_unlock(&n->lock);
 return ret;
}
static int nand_slot_erase(struct mtd_info *mtd, struct erase_info *instr)
{
 struct phoebus_nand *n = mtd->priv;
 int ret;
 mutex_lock(&n->lock);
 ret = nand_slot_erase_locked(mtd, instr);
 mutex_unlock(&n->lock);
 return ret;
}

static int nand_slot_markbad(struct mtd_info *mtd, loff_t pos)
{
 struct phoebus_nand *n = mtd->priv;
 u32 page = pos / PAGE_BYTES;
 u8 marker;
 int ret;
 if (!env_write_range(pos, BLOCK_BYTES, BLOCK_BYTES))
  return -EROFS;
 mutex_lock(&n->lock);
 ret = sn_env_write_enable(n);
 if (!ret) {
  wr(n->sn, SN_CS, 0);
  ret = sn_tx(n, 0x02080000, 3); /* PROGRAM LOAD at first OOB byte */
  if (!ret)
   ret = sn_tx(n, 0, 1);
  wr(n->sn, SN_CS, 1);
 }
 if (!ret)
  ret = sn_command(n, 0x10000000 | page, 4);
 if (!ret)
  ret = sn_mutation_ready(n, BIT(3));
 if (!n->poisoned)
  sn_command(n, 0x04000000, 1);
 if (!ret)
  ret = sn_load_page(n, page);
 if (!ret)
  ret = sn_cache_read(n, PAGE_BYTES, &marker, 1);
 if (!ret && marker != 0)
  ret = -EIO;
 mutex_unlock(&n->lock);
 return ret;
}

static int nand_isbad(struct mtd_info *mtd, loff_t pos)
{
	struct phoebus_nand *n = mtd->priv;
	u32 page = (pos / BLOCK_BYTES) * 64;
	int ret;

	mutex_lock(&n->lock);
	n->fast_read = true;
	n->bad_queries++;
	/* MTD partition registration asks about every eraseblock. Read only
	 * the marker for the usual good block, avoiding a slow full-page sweep.
	 */
	ret = sn_load_page(n, page);
	if (!ret)
		ret = sn_cache_read(n, PAGE_BYTES, n->buf + PAGE_BYTES, 1);
	if (!ret)
		n->marker_reads++;
	/* Stock uses the first page's first tag byte, with BCH correction. */
	if (!ret && n->buf[PAGE_BYTES] != 0xff) {
		ret = sn_page(n, page);
		if (!ret)
			ret = bch_decode(n);
		if (ret == -EBADMSG) {
			/* An undecodable marker is conservatively bad, never good. */
			ret = 1;
			goto out;
		}
	}
	if (ret >= 0)
		ret = n->buf[PAGE_BYTES] != 0xff;
out:
	if (ret == 1)
		dev_warn_ratelimited(n->dev, "bad/suspect marker block=%u\n", page / 64);
	n->fast_read = false;
	mutex_unlock(&n->lock);
	return ret;
}

static int oob_free(struct mtd_info *mtd, int section, struct mtd_oob_region *r)
{
	if (section)
		return -ERANGE;
	r->offset = 2;
	r->length = 20;
	return 0;
}

static int oob_ecc(struct mtd_info *mtd, int section, struct mtd_oob_region *r)
{
	if (section)
		return -ERANGE;
	r->offset = 24;
	r->length = 40;
	return 0;
}

static const struct mtd_ooblayout_ops oob_ops = { .free = oob_free, .ecc = oob_ecc };

static ssize_t telemetry_show(struct device *dev, struct device_attribute *attr, char *buf)
{
	struct phoebus_nand *n = dev_get_drvdata(dev);
	ssize_t len;

	mutex_lock(&n->lock);
	len = sysfs_emit(buf, "write_scope=%s physical_offsets=1 skip_bbt=0 pages=%llu raw_pages=%llu bch_sectors=%llu corrected=%llu failed=%llu timeouts=%llu bad_queries=%llu marker_reads=%llu poisoned=%u last_page=%u last_ecc_page=%u last_ecc=%08x\n", SYSTEM_PARTITION,
			n->pages, n->raw_pages, n->bch_sectors, n->corrected, n->failed, n->timeouts,
			n->bad_queries, n->marker_reads, n->poisoned, n->last_page,
			n->last_ecc_page, n->last_ecc);
	len += sysfs_emit_at(buf, len, "read_lanes=%u cached_buffers=%u dma_pages=%llu overlapped_pages=%llu late_ready=%llu\n",
			     n->read_width == 2 ? 4 : n->read_width == 1 ? 2 : 1,
			     !!n->read_buf[0].cpu + !!n->read_buf[1].cpu,
			     n->dma_pages, n->overlapped_pages, n->late_ready);
	mutex_unlock(&n->lock);
	return len;
}
static DEVICE_ATTR_RO(telemetry);

static int sn_choose_read_width(struct phoebus_nand *n, unsigned int lanes)
{
	static const u32 pages[] = { 0, 128, 512, CHIP_BYTES / PAGE_BYTES - 1 };
	u8 *reference;
	u8 width;
	unsigned int i;
	int ret = 0;

	if (lanes == 1)
		return 0;
	if (lanes != 2 && lanes != 4)
		return -EINVAL;
	width = lanes == 4 ? 2 : 1;
	reference = kmalloc(PAGE_BYTES + OOB_BYTES, GFP_KERNEL);
	if (!reference)
		return -ENOMEM;
	for (i = 0; i < ARRAY_SIZE(pages); i++) {
		n->read_width = 0;
		ret = sn_page(n, pages[i]);
		if (ret)
			break;
		memcpy(reference, n->buf, PAGE_BYTES + OOB_BYTES);
		n->read_width = width;
		ret = sn_cache_read(n, 0, n->buf, PAGE_BYTES + OOB_BYTES);
		if (ret)
			break;
		if (memcmp(reference, n->buf, PAGE_BYTES + OOB_BYTES)) {
			n->read_width = 0;
			dev_warn(n->dev, "wide read comparison failed; using single lane\n");
			break;
		}
	}
	kfree(reference);
	return ret;
}

static void sn_alloc_read_buffers(struct phoebus_nand *n)
{
	unsigned int i;

	for (i = 0; i < ARRAY_SIZE(n->read_buf); i++) {
		struct nand_read_buf *buf = &n->read_buf[i];

		buf->cpu = dma_alloc_noncoherent(n->dev, BUF_BYTES, &buf->dma,
						DMA_BIDIRECTIONAL, GFP_KERNEL);
		if (!buf->cpu)
			break;
		if (!IS_ALIGNED(buf->dma, 32) ||
		    buf->dma > DMA_ADDRESS_LIMIT - BUF_BYTES) {
			dma_free_noncoherent(n->dev, BUF_BYTES, buf->cpu, buf->dma,
					     DMA_BIDIRECTIONAL);
			buf->cpu = NULL;
			break;
		}
		buf->owner = NAND_BUF_CPU;
	}
	if (i != ARRAY_SIZE(n->read_buf))
		dev_warn(n->dev, "only %u cached read buffers; fallback remains available\n", i);
}

static void sn_free_buffers(struct phoebus_nand *n)
{
	unsigned int i;

	if (n->poisoned || n->dma_active)
		return;
	for (i = 0; i < ARRAY_SIZE(n->read_buf); i++)
		if (n->read_buf[i].cpu && n->read_buf[i].owner != NAND_BUF_CPU) {
			n->poisoned = true;
			return;
		}
	for (i = 0; i < ARRAY_SIZE(n->read_buf); i++)
		if (n->read_buf[i].cpu)
			dma_free_noncoherent(n->dev, BUF_BYTES, n->read_buf[i].cpu,
					     n->read_buf[i].dma, DMA_BIDIRECTIONAL);
	if (n->buf)
		dma_free_coherent(n->dev, BUF_BYTES, n->buf, n->dma);
}

static int phoebus_nand_probe(struct platform_device *pdev)
{
	struct phoebus_nand *n;
	u8 id[5], config;
	u32 lanes = 1;
	int ret;

	n = devm_kzalloc(&pdev->dev, sizeof(*n), GFP_KERNEL);
	if (!n)
		return -ENOMEM;
	n->dev = &pdev->dev;
	n->sn = devm_platform_ioremap_resource(pdev, 0);
	if (IS_ERR(n->sn))
		return PTR_ERR(n->sn);
	n->ecc = devm_platform_ioremap_resource(pdev, 1);
	if (IS_ERR(n->ecc))
		return PTR_ERR(n->ecc);
	mutex_init(&n->lock);
	/* Retain the bootloader's tested divider, byte order and bus timings. */
	wr(n->sn, SN_CFG, rd(n->sn, SN_CFG) & ~BIT(20));
	wr(n->sn, SN_CS, 0);
	ret = sn_tx(n, 0x9f000000, 2); /* READ_ID + dummy */
	if (!ret)
		ret = sn_rx(n, id, sizeof(id));
	wr(n->sn, SN_CS, 1);
	if (ret)
		return ret;
	dev_info(n->dev, "ID=%02x:%02x:%02x SN_CFG=%08x ECC_CFG=%08x\n",
		 id[0], id[1], id[2], rd(n->sn, SN_CFG), rd(n->ecc, ECC_CFG));
	if (id[0] != 0xc8 || id[1] != 0x01 ||
	    id[2] != 0x7f || id[3] != 0x7f || id[4] != 0x7f)
		return dev_err_probe(n->dev, -ENODEV, "only stock ESMT F50L1G41LB (c8:01) supported\n");
	ret = sn_feature(n, 0xb0, &config);
	if (ret)
		return ret;
	if (config & BIT(4))
		return dev_err_probe(n->dev, -EOPNOTSUPP, "on-die ECC enabled; refusing incompatible stock-layout reads\n");
	ret = dma_set_mask_and_coherent(n->dev, DMA_BIT_MASK(32));
	if (ret)
		return ret;
	n->buf = dma_alloc_coherent(n->dev, BUF_BYTES, &n->dma, GFP_KERNEL);
	if (!n->buf)
		return -ENOMEM;
	of_property_read_u32(pdev->dev.of_node, "spi-rx-bus-width", &lanes);
	ret = sn_choose_read_width(n, lanes);
	if (ret) {
		sn_free_buffers(n);
		return ret;
	}
	sn_alloc_read_buffers(n);
	n->mtd = (struct mtd_info) {
		.name = "spinand", .type = MTD_NANDFLASH,
		.flags = MTD_CAP_NANDFLASH,
		.size = CHIP_BYTES, .erasesize = BLOCK_BYTES,
		.writesize = PAGE_BYTES, .writebufsize = PAGE_BYTES,
		.oobsize = OOB_BYTES, .oobavail = 20,
		.ecc_strength = 6, .ecc_step_size = 512,
		.bitflip_threshold = 4, .owner = THIS_MODULE, .priv = n,
		._erase = nand_slot_erase, ._write = nand_slot_write, ._read_oob = nand_read_oob,
		._block_isbad = nand_isbad, ._block_markbad = nand_slot_markbad,
	};
	n->mtd.dev.parent = n->dev;
	mtd_set_ooblayout(&n->mtd, &oob_ops);
	platform_set_drvdata(pdev, n);
	/* No cmdline parser: even a malicious mtdparts cannot enable writes. */
	ret = mtd_device_register(&n->mtd, stock_parts, ARRAY_SIZE(stock_parts));
	if (ret) {
		/* Registration scans markers and can start BCH DMA. A timeout
		 * must retain this buffer even when the probe itself fails.
		 */
		sn_free_buffers(n);
		if (n->poisoned)
			dev_err(n->dev, "registration failed after timeout; DMA buffers retained\n");
		return ret;
	}
	ret = device_create_file(n->dev, &dev_attr_telemetry);
	if (ret)
		dev_warn(n->dev, "telemetry unavailable: %d\n", ret);
	dev_info(n->dev, "read lanes=%u cached buffers=%u; inherited SPI clock preserved\n",
		 n->read_width == 2 ? 4 : n->read_width == 1 ? 2 : 1,
		 !!n->read_buf[0].cpu + !!n->read_buf[1].cpu);
	dev_info(n->dev, "128 MiB physical MTD, stock BCH6/tag layout; writes scoped to %s; other partitions protected\n", SYSTEM_PARTITION);
	return 0;
}

static const struct of_device_id phoebus_nand_match[] = {
	{ .compatible = "realtek,rtl9607c-spinand-ro" }, {}
};

/* Built-in, no unbind: a timed-out BCH engine must never DMA into freed RAM. */
static struct platform_driver phoebus_nand_driver = {
	.probe = phoebus_nand_probe,
	.driver = { .name = "phoebus-spinand-ro", .of_match_table = phoebus_nand_match,
		    .suppress_bind_attrs = true },
};
builtin_platform_driver(phoebus_nand_driver);
