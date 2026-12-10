#ifndef _VIDC_FORCE_COMPAT_618_H_
#define _VIDC_FORCE_COMPAT_618_H_

#include <linux/version.h>
#include <linux/compat.h>
#include <linux/device.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/dma-mapping.h>
#include <linux/err.h>
#include <linux/fs.h>
#include <linux/interconnect.h>
#include <linux/iosys-map.h>
#include <linux/of.h>
#include <linux/of_device.h>
#include <linux/pm_domain.h>
#include <linux/pm_qos.h>
#include <linux/pm_runtime.h>
#include <linux/qcom_scm.h>
#include <vidc/media/msm_media_info.h>
#include <vidc/media/msm_vidc_utils.h>

#ifndef DMA_ATTR_DELAYED_UNMAP
#define DMA_ATTR_DELAYED_UNMAP 0
#endif
#ifndef DMA_ATTR_IOMMU_USE_UPSTREAM_HINT
#define DMA_ATTR_IOMMU_USE_UPSTREAM_HINT 0
#endif
#ifndef DMA_ATTR_QTI_SMMU_PROXY_MAP
#define DMA_ATTR_QTI_SMMU_PROXY_MAP 0
#endif
#ifndef DMA_ATTR_STRONGLY_ORDERED
#define DMA_ATTR_STRONGLY_ORDERED 0
#endif

#ifndef ION_SYSTEM_HEAP_ID
#define ION_SYSTEM_HEAP_ID	0
#endif
#ifndef ION_ADSP_HEAP_ID
#define ION_ADSP_HEAP_ID	1
#endif
#ifndef ION_SECURE_HEAP_ID
#define ION_SECURE_HEAP_ID	2
#endif
#ifndef ION_QSECOM_HEAP_ID
#define ION_QSECOM_HEAP_ID	7
#endif
#ifndef ION_HEAP
#define ION_HEAP(bit)		(1U << (bit))
#endif
#ifndef ION_FLAG_CACHED
#define ION_FLAG_CACHED		1
#endif
#ifndef ION_FLAG_SECURE
#define ION_FLAG_SECURE		(1U << 31)
#endif
#ifndef ION_FLAG_CP_NON_PIXEL
#define ION_FLAG_CP_NON_PIXEL	(1U << 26)
#endif
#ifndef ION_FLAG_CP_BITSTREAM
#define ION_FLAG_CP_BITSTREAM	(1U << 27)
#endif
#ifndef ION_FLAG_CP_CAMERA
#define ION_FLAG_CP_CAMERA	(1U << 25)
#endif
#ifndef ION_FLAG_CP_PIXEL
#define ION_FLAG_CP_PIXEL	(1U << 24)
#endif

#ifndef DDR_TYPE_LPDDR4
#define DDR_TYPE_LPDDR4		0x6
#endif
#ifndef DDR_TYPE_LPDDR4X
#define DDR_TYPE_LPDDR4X	0x7
#endif
#ifndef DDR_TYPE_LPDDR5
#define DDR_TYPE_LPDDR5		0x8
#endif
#ifndef DDR_TYPE_LPDDR5X
#define DDR_TYPE_LPDDR5X	0x9
#endif

static inline int of_fdt_get_ddrtype(void)
{
	struct device_node *mem_node;
	u32 ddr_type = 0;
	int ret;

	mem_node = of_find_node_by_path("/memory");
	if (mem_node) {
		ret = of_property_read_u32(mem_node, "ddr_device_type", &ddr_type);
		of_node_put(mem_node);
		if (!ret && ddr_type)
			return ddr_type;
	}

	if (of_machine_is_compatible("qcom,sm7325"))
		return DDR_TYPE_LPDDR4X;
	return DDR_TYPE_LPDDR5;
}

static inline struct dma_buf *vidc_ion_alloc_compat(size_t len,
		unsigned int heap_id_mask, unsigned int flags)
{
	struct dma_heap *heap = NULL;
	struct dma_buf *dbuf;

	if (!(flags & ION_FLAG_CACHED))
		heap = dma_heap_find("system-uncached");
	if (IS_ERR_OR_NULL(heap))
		heap = dma_heap_find("system");
	if (IS_ERR_OR_NULL(heap))
		return ERR_PTR(-ENODEV);

	dbuf = dma_heap_buffer_alloc(heap, len, O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	return dbuf;
}

static inline int vidc_dma_buf_get_flags_compat(struct dma_buf *dmabuf,
		unsigned long *flags)
{
	int rc = dma_buf_get_flags(dmabuf, flags);

	if (rc == -EOPNOTSUPP || rc == -ENOSYS) {
		*flags = ION_FLAG_CACHED;
		return 0;
	}
	return rc;
}

#ifndef strlcpy
#define strlcpy strscpy
#endif

#ifndef devm_ioremap_nocache
#define devm_ioremap_nocache devm_ioremap
#endif

#ifndef ioremap_nocache
#define ioremap_nocache ioremap
#endif

#ifndef PM_QOS_CPU_DMA_LATENCY
#define PM_QOS_CPU_DMA_LATENCY 0
#endif
#define pm_qos_add_request(req, cls, val) cpu_latency_qos_add_request((req), (val))
#define pm_qos_remove_request(req) cpu_latency_qos_remove_request((req))
#define pm_qos_request_active(req) cpu_latency_qos_request_active((req))

#define dma_buf_map_attachment(attach, dir) \
	dma_buf_map_attachment_unlocked((attach), (dir))
#define dma_buf_unmap_attachment(attach, sgt, dir) \
	dma_buf_unmap_attachment_unlocked((attach), (sgt), (dir))

#define qcom_scm_mem_protect_video(a, b, c, d) \
	qcom_scm_mem_protect_video_var((a), (b), (c), (d))

#ifndef V4L2_CTRL_CLASS_MPEG
#define V4L2_CTRL_CLASS_MPEG V4L2_CTRL_CLASS_CODEC
#endif

#ifndef VFL_TYPE_GRABBER
#define VFL_TYPE_GRABBER VFL_TYPE_VIDEO
#endif

#ifndef ION_CP_MM_HEAP_ID
#define ION_CP_MM_HEAP_ID ION_SECURE_HEAP_ID
#endif

struct ion_prefetch_region {
	u64 vmid;
	u64 size;
};

static inline int msm_ion_heap_prefetch(int heap_id,
		struct ion_prefetch_region *regions, int nr_regions)
{
	return 0;
}

static inline int msm_ion_heap_drain(int heap_id,
		struct ion_prefetch_region *regions, int nr_regions)
{
	return 0;
}

#define ion_alloc vidc_ion_alloc_compat
#define dma_buf_get_flags vidc_dma_buf_get_flags_compat

#endif
