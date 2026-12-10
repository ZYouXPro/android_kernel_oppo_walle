#ifndef _COMPAT_618_DMA_IOMMU_H_
#define _COMPAT_618_DMA_IOMMU_H_
#include <linux/iommu.h>
#include <linux/dma-mapping.h>
static inline void iommu_dma_enable_best_fit_algo(struct device *dev) {}
#endif
