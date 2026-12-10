#ifndef _CAM_FORCE_COMPAT_618_H_
#define _CAM_FORCE_COMPAT_618_H_

#include <linux/types.h>
#include <linux/time.h>
#include <linux/time64.h>
#include <linux/ktime.h>
#include <linux/vmalloc.h>
#include <linux/slab.h>
#include <linux/pinctrl/consumer.h>
#include <linux/pm_runtime.h>
#include <linux/gpio.h>
#include <linux/gpio/consumer.h>
#include <linux/gpio/driver.h>
#include <linux/of.h>
#include <linux/dma-buf.h>
#include <linux/dma-heap.h>
#include <linux/iommu.h>
#include <linux/err.h>
#include <linux/fcntl.h>
#include <linux/io.h>

#ifndef _CAM_COMPAT_STRUCT_TIMEVAL
#define _CAM_COMPAT_STRUCT_TIMEVAL
struct timeval {
	long tv_sec;
	long tv_usec;
};
struct timespec {
	long tv_sec;
	long tv_nsec;
};

static inline struct timespec ktime_to_timespec(const ktime_t kt)
{
	struct timespec64 ts64 = ktime_to_timespec64(kt);
	struct timespec ts = { .tv_sec = (long)ts64.tv_sec, .tv_nsec = ts64.tv_nsec };
	return ts;
}

static inline void getnstimeofday(struct timespec *ts)
{
	struct timespec64 ts64;
	ktime_get_real_ts64(&ts64);
	ts->tv_sec = (long)ts64.tv_sec;
	ts->tv_nsec = ts64.tv_nsec;
}
#endif

#ifndef _CAM_COMPAT_STRUCT_GPIO
#define _CAM_COMPAT_STRUCT_GPIO
struct gpio {
	unsigned int gpio;
	unsigned long flags;
	const char *label;
};

static inline int gpio_request_array(const struct gpio *array, size_t num)
{
	int i, err;

	for (i = 0; i < num; i++, array++) {
		err = gpio_request_one(array->gpio, array->flags, array->label);
		if (err)
			goto err_free;
	}
	return 0;
err_free:
	while (i--)
		gpio_free((--array)->gpio);
	return err;
}

static inline void gpio_free_array(const struct gpio *array, size_t num)
{
	while (num--)
		gpio_free((array++)->gpio);
}

static inline int of_gpio_count(struct device_node *np)
{
	return of_count_phandle_with_args(np, "gpios", "#gpio-cells");
}

static inline int of_get_gpio(struct device_node *np, int index)
{
	struct of_phandle_args args;
	struct gpio_device *gdev;
	int ret;

	ret = of_parse_phandle_with_args(np, "gpios", "#gpio-cells",
					 index, &args);
	if (ret)
		return ret;
	gdev = gpio_device_find_by_fwnode(of_fwnode_handle(args.np));
	of_node_put(args.np);
	if (!gdev)
		return -EPROBE_DEFER;
	ret = gpio_device_get_base(gdev) + args.args[0];
	gpio_device_put(gdev);
	return ret;
}
#endif

#ifndef VFL_TYPE_GRABBER
#define VFL_TYPE_GRABBER VFL_TYPE_VIDEO
#endif

#ifndef V4L2_SUBDEV_NAME_SIZE
#define V4L2_SUBDEV_NAME_SIZE 32
#endif

#ifndef DMA_ATTR_DELAYED_UNMAP
#define DMA_ATTR_DELAYED_UNMAP 0
#endif

#ifndef kzfree
#define kzfree(p) kfree_sensitive(p)
#endif

#ifndef rtc_time_to_tm
#define rtc_time_to_tm(t, tm) rtc_time64_to_tm((time64_t)(t), (tm))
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
		return 0x7; /* LPDDR4X fallback on SM7325 (Yupik) */
	return 0x8; /* LPDDR5 fallback on SM8350/9RT */
}

struct iommu_fault_ids {
	u32 bid;
	u32 pid;
	u32 mid;
};

static inline int iommu_get_fault_ids(struct iommu_domain *domain,
				      struct iommu_fault_ids *ids)
{
	return -ENODEV;
}

static inline void iommu_dma_enable_best_fit_algo(struct device *dev)
{
}

static inline int iommu_dma_reserve_iova(struct device *dev, dma_addr_t base,
					 u64 size)
{
	return 0;
}

#ifndef writel_relaxed_no_log
#define writel_relaxed_no_log(v, c) writel_relaxed((v), (c))
#endif

#ifndef readl_relaxed_no_log
#define readl_relaxed_no_log(c) readl_relaxed((c))
#endif

#ifndef ION_FLAG_CACHED
#define ION_FLAG_CACHED			1
#endif
#ifndef ION_FLAG_SECURE
#define ION_FLAG_SECURE			BIT(31)
#endif
#ifndef ION_FLAG_CP_CAMERA
#define ION_FLAG_CP_CAMERA		BIT(20)
#endif
#ifndef ION_FLAG_CP_CDSP
#define ION_FLAG_CP_CDSP		BIT(29)
#endif
#ifndef ION_SYSTEM_HEAP_ID
#define ION_SYSTEM_HEAP_ID		25
#endif
#ifndef ION_CAMERA_HEAP_ID
#define ION_CAMERA_HEAP_ID		20
#endif
#ifndef ION_SECURE_DISPLAY_HEAP_ID
#define ION_SECURE_DISPLAY_HEAP_ID	10
#endif
#ifndef ION_HEAP
#define ION_HEAP(bit)			BIT(bit)
#endif

static inline struct dma_buf *cam_618_ion_alloc(size_t len,
						unsigned int heap_id_mask,
						unsigned int flags)
{
	struct dma_heap *heap;
	struct dma_buf *dmabuf;

	if (flags & ION_FLAG_CACHED)
		heap = dma_heap_find("system");
	else
		heap = dma_heap_find("system-uncached");
	if (!heap)
		heap = dma_heap_find("system");
	if (!heap)
		heap = dma_heap_find("linux,cma");
	if (!heap)
		return ERR_PTR(-ENODEV);

	dmabuf = dma_heap_buffer_alloc(heap, len, O_RDWR | O_CLOEXEC, 0);
	dma_heap_put(heap);
	return dmabuf;
}
#define ion_alloc cam_618_ion_alloc

#ifndef ENABLE_REGULATOR
#define ENABLE_REGULATOR		BIT(0)
#define DISABLE_REGULATOR		BIT(1)
#define QUERY_MAX_AVAIL_CURRENT		BIT(2)
#endif

#endif /* _CAM_FORCE_COMPAT_618_H_ */
