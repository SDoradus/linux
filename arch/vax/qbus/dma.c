// SPDX-License-Identifier: GPL-2.0
/*
 * DMA from the Q22-bus.
 *
 * A device sees 4 MB of bus addresses. The CQBIC adapter maps each 512 bytes
 * of them to memory with one of 8192 registers, so that all of memory can be
 * reached, though not at the same time. What is contiguous on the bus need not
 * be so in memory: pieces of a scatterlist that begin and end at multiples of
 * 512 bytes become one bus address and length. MSCP controllers, which take
 * a single address for a transfer, depend on that.
 *
 * The registers are a window to a table in main memory of which the adapter
 * keeps some entries in a cache, so they are only accessed through the window.
 * The processor's caches see what the adapter writes: there is nothing to
 * synchronise.
 *
 * Reference: KA655 CPU Module Technical Manual, EK-KA655-TM.
 */
#include <linux/bitmap.h>
#include <linux/dma-map-ops.h>
#include <linux/export.h>
#include <linux/init.h>
#include <linux/io.h>
#include <linux/iommu-helper.h>
#include <linux/scatterlist.h>
#include <linux/sizes.h>
#include <linux/spinlock.h>
#include <linux/vmalloc.h>

#include <asm/qbus.h>

#include "qbus.h"

#define QMAP_PHYS	0x20088000
#define QMAP_ENTRIES	8192
#define QMAP_VALID	0x80000000

#define QMAP_SHIFT	9
#define QMAP_PAGE	(1UL << QMAP_SHIFT)
#define QMAP_MASK	(QMAP_PAGE - 1)

/*
 * Bus address 0 is not given out, because it is more often a mistake than an
 * address, and neither is the end of the space: that is the I/O page.
 */
#define QMAP_FIRST	1
#define QMAP_LIMIT	(QMAP_ENTRIES - (QBUS_IOPAGE_SIZE >> QMAP_SHIFT))

static __le32 __iomem *qmap;
static DECLARE_BITMAP(qmap_used, QMAP_ENTRIES);
static DEFINE_SPINLOCK(qmap_lock);

/* Finds and takes n entries in a row, or returns 0. */
static unsigned int qmap_alloc(struct device *dev, unsigned int n, u64 mask,
			       unsigned long align_mask)
{
	unsigned long limit = min_t(u64, (mask >> QMAP_SHIFT) + 1, QMAP_LIMIT);
	unsigned long flags, i;

	/*
	 * From the bottom every time. That keeps the top free, where a video
	 * board may have its own memory.
	 */
	spin_lock_irqsave(&qmap_lock, flags);
	i = bitmap_find_next_zero_area(qmap_used, limit, QMAP_FIRST, n,
				       align_mask);
	if (i + n <= limit)
		bitmap_set(qmap_used, i, n);
	else
		i = 0;
	spin_unlock_irqrestore(&qmap_lock, flags);

	if (!i)
		dev_dbg(dev, "no %u free Q-bus map registers\n", n);
	return i;
}

/*
 * Bus addresses that a board answers to itself. The adapter must not answer
 * there, too: the map registers are taken and stay invalid. -EBUSY if they are
 * in use, or if some other board answers.
 */
int qbus_claim_window(u32 addr, u32 size)
{
	unsigned int first = addr >> QMAP_SHIFT, n = size >> QMAP_SHIFT;
	void __iomem *mem;
	unsigned long flags;
	bool taken;
	u16 val;

	if (!size || (addr | size) & QMAP_MASK || first < QMAP_FIRST ||
	    first >= QMAP_ENTRIES || n > QMAP_ENTRIES - first)
		return -EINVAL;

	spin_lock_irqsave(&qmap_lock, flags);
	taken = find_next_bit(qmap_used, first + n, first) < first + n;
	if (!taken)
		bitmap_set(qmap_used, first, n);
	spin_unlock_irqrestore(&qmap_lock, flags);
	if (taken)
		return -EBUSY;

	mem = ioremap(QBUS_MEM_PHYS + addr, sizeof(val));
	if (!mem) {
		qbus_release_window(addr, size);
		return -ENOMEM;
	}
	taken = !vax_probe_readw(mem, &val);
	iounmap(mem);
	if (taken) {
		qbus_release_window(addr, size);
		return -EBUSY;
	}
	return 0;
}
EXPORT_SYMBOL(qbus_claim_window);

void qbus_release_window(u32 addr, u32 size)
{
	unsigned long flags;

	spin_lock_irqsave(&qmap_lock, flags);
	bitmap_clear(qmap_used, addr >> QMAP_SHIFT, size >> QMAP_SHIFT);
	spin_unlock_irqrestore(&qmap_lock, flags);
}
EXPORT_SYMBOL(qbus_release_window);

static void qmap_set(unsigned int i, phys_addr_t phys, unsigned int n)
{
	u32 entry = QMAP_VALID | (phys >> QMAP_SHIFT);

	while (n--)
		writel(entry++, &qmap[i++]);
}

static void qmap_free(dma_addr_t addr, size_t size)
{
	unsigned int first = addr >> QMAP_SHIFT;
	unsigned int n = iommu_num_pages(addr, size, QMAP_PAGE);
	unsigned int i;
	unsigned long flags;

	if (WARN_ON(first < QMAP_FIRST || first + n > QMAP_LIMIT))
		return;

	/* A device that goes on writing gets an error, not our memory. */
	for (i = first; i < first + n; i++)
		writel(0, &qmap[i]);

	spin_lock_irqsave(&qmap_lock, flags);
	bitmap_clear(qmap_used, first, n);
	spin_unlock_irqrestore(&qmap_lock, flags);
}

static dma_addr_t qbus_map(struct device *dev, phys_addr_t phys, size_t size,
			   u64 mask, unsigned long align_mask)
{
	unsigned int n = iommu_num_pages(phys, size, QMAP_PAGE);
	unsigned int i;

	i = qmap_alloc(dev, n, mask, align_mask);
	if (!i)
		return DMA_MAPPING_ERROR;
	qmap_set(i, phys, n);
	return ((dma_addr_t)i << QMAP_SHIFT) | (phys & QMAP_MASK);
}

static dma_addr_t qbus_map_page(struct device *dev, struct page *page,
				unsigned long offset, size_t size,
				enum dma_data_direction dir,
				unsigned long attrs)
{
	return qbus_map(dev, page_to_phys(page) + offset, size,
			dma_get_mask(dev), 0);
}

static void qbus_unmap_page(struct device *dev, dma_addr_t addr, size_t size,
			    enum dma_data_direction dir, unsigned long attrs)
{
	qmap_free(addr, size);
}

static void qbus_unmap_sg(struct device *dev, struct scatterlist *sgl,
			  int nents, enum dma_data_direction dir,
			  unsigned long attrs)
{
	struct scatterlist *sg;
	int i;

	for_each_sg(sgl, sg, nents, i) {
		if (!sg_dma_len(sg))
			break;
		qmap_free(sg_dma_address(sg), sg_dma_len(sg));
	}
}

/*
 * Pieces are joined as long as nothing is left over between them in the
 * 512-byte pages, and the sum is no longer than the device takes.
 */
static int qbus_map_sg(struct device *dev, struct scatterlist *sgl, int nents,
		       enum dma_data_direction dir, unsigned long attrs)
{
	unsigned int max = dma_get_max_seg_size(dev);
	struct scatterlist *sg = sgl, *out = sgl;
	int left = nents, count = 0;

	while (left) {
		struct scatterlist *s = sg;
		phys_addr_t start = sg_phys(sg);
		unsigned int entries = 0, len = 0, at;
		int run = 0;

		do {
			entries += iommu_num_pages(sg_phys(s), s->length,
						   QMAP_PAGE);
			len += s->length;
			run++;
			if ((sg_phys(s) + s->length) & QMAP_MASK)
				break;
			s = sg_next(s);
		} while (run < left && !(sg_phys(s) & QMAP_MASK) &&
			 len < max && s->length <= max - len);

		at = qmap_alloc(dev, entries, dma_get_mask(dev), 0);
		if (!at)
			goto fail;

		/*
		 * `out` is never ahead of `sg`, and what is written to it are
		 * only the fields for the bus.
		 */
		left -= run;
		entries = at;
		while (run--) {
			unsigned int n = iommu_num_pages(sg_phys(sg), sg->length,
							 QMAP_PAGE);

			qmap_set(entries, sg_phys(sg), n);
			entries += n;
			sg = sg_next(sg);
		}
		sg_dma_address(out) = ((dma_addr_t)at << QMAP_SHIFT) |
				      (start & QMAP_MASK);
		sg_dma_len(out) = len;
		out = sg_next(out);
		count++;
	}

	/* Marks the end for unmapping */
	if (count < nents) {
		sg_dma_address(out) = DMA_MAPPING_ERROR;
		sg_dma_len(out) = 0;
	}
	return count;

fail:
	if (out)
		sg_dma_len(out) = 0;
	qbus_unmap_sg(dev, sgl, count, dir, attrs);
	return -ENOMEM;
}

static void qbus_free_mem(void *mem, size_t size)
{
	if (is_vmalloc_addr(mem))
		vfree(mem);
	else
		free_pages_exact(mem, size);
}

/*
 * Several pages come from vmalloc() if possible: with little memory, there may
 * not be as many in a row, and thanks to the map there need not be.
 */
static void *qbus_alloc(struct device *dev, size_t size, dma_addr_t *handle,
			gfp_t gfp, unsigned long attrs)
{
	unsigned long align, off;
	unsigned int at;
	void *mem;

	size = PAGE_ALIGN(size);
	gfp = (gfp & ~__GFP_COMP) | __GFP_ZERO;
	if (size > PAGE_SIZE && gfpflags_allow_blocking(gfp))
		mem = __vmalloc(size, gfp);
	else
		mem = alloc_pages_exact(size, gfp);
	if (!mem)
		return NULL;

	/* The bus address is aligned to the size, as the DMA API promises. */
	align = roundup_pow_of_two(size) >> QMAP_SHIFT;
	at = qmap_alloc(dev, size >> QMAP_SHIFT, dev->coherent_dma_mask,
			align - 1);
	if (!at) {
		qbus_free_mem(mem, size);
		return NULL;
	}
	for (off = 0; off < size; off += PAGE_SIZE) {
		struct page *page = is_vmalloc_addr(mem) ?
				    vmalloc_to_page(mem + off) :
				    virt_to_page(mem + off);

		qmap_set(at + (off >> QMAP_SHIFT), page_to_phys(page),
			 PAGE_SIZE >> QMAP_SHIFT);
	}
	*handle = (dma_addr_t)at << QMAP_SHIFT;
	return mem;
}

static void qbus_free(struct device *dev, size_t size, void *mem,
		      dma_addr_t handle, unsigned long attrs)
{
	size = PAGE_ALIGN(size);
	qmap_free(handle, size);
	qbus_free_mem(mem, size);
}

static int qbus_dma_supported(struct device *dev, u64 mask)
{
	/* Some boards made for the older Q-bus have 18 address bits. */
	return mask >= DMA_BIT_MASK(18);
}

static u64 qbus_get_required_mask(struct device *dev)
{
	return DMA_BIT_MASK(22);
}

static size_t qbus_max_mapping_size(struct device *dev)
{
	return SZ_256K;
}

static unsigned long qbus_get_merge_boundary(struct device *dev)
{
	return QMAP_MASK;
}

/*
 * No .mmap and .get_sgtable: the common ones expect that coherent memory is in
 * one piece, and no driver for this bus needs them.
 */
const struct dma_map_ops qbus_dma_ops = {
	.alloc			= qbus_alloc,
	.free			= qbus_free,
	.alloc_pages_op		= dma_common_alloc_pages,
	.free_pages		= dma_common_free_pages,
	.map_page		= qbus_map_page,
	.unmap_page		= qbus_unmap_page,
	.map_sg			= qbus_map_sg,
	.unmap_sg		= qbus_unmap_sg,
	.dma_supported		= qbus_dma_supported,
	.get_required_mask	= qbus_get_required_mask,
	.max_mapping_size	= qbus_max_mapping_size,
	.get_merge_boundary	= qbus_get_merge_boundary,
};

int __init qbus_dma_init(void)
{
	unsigned int i;

	qmap = ioremap(QMAP_PHYS, QMAP_ENTRIES * sizeof(*qmap));
	if (!qmap)
		return -ENOMEM;

	/* The boot ROM leaves entries behind. */
	for (i = 0; i < QMAP_ENTRIES; i++)
		writel(0, &qmap[i]);
	return 0;
}
