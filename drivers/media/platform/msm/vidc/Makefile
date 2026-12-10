# SPDX-License-Identifier: GPL-2.0-only
UBSAN_SANITIZE := n
ccflags-y += -fstrict-flex-arrays=0
ccflags-y += -I$(srctree)/drivers/media/platform/msm/vidc/
ccflags-y += -I$(srctree)/drivers/media/platform/msm/vidc/compat_618_vidc
ccflags-y += -include $(srctree)/drivers/media/platform/msm/vidc/compat_618_vidc/vidc_force_compat.h
ccflags-y += -Wno-unused-function -Wno-unused-variable -Wno-format \
	-Wno-missing-prototypes -Wno-missing-declarations -Wno-enum-conversion \
	-Wno-array-bounds -Wno-strict-prototypes -Wno-pointer-to-int-cast \
	-Wno-implicit-fallthrough -Wno-macro-redefined -Wno-misleading-indentation \
	-Wno-frame-larger-than

msm-vidc-objs := msm_v4l2_vidc.o \
	msm_vidc_platform.o \
	msm_vidc_common.o \
	msm_vidc.o \
	msm_vdec.o \
	msm_venc.o \
	msm_smem.o \
	msm_vidc_debug.o \
	msm_vidc_res_parse.o \
	hfi_common.o \
	hfi_ar50_lt.o \
	hfi_iris2.o \
	hfi_response_handler.o \
	hfi_packetization.o \
	vidc_hfi.o \
	msm_vidc_clocks.o \
	msm_vidc_bus_ar50lite.o \
	msm_vidc_bus_iris2.o \
	msm_vidc_buffer_calculations.o

obj-$(CONFIG_MSM_VIDC_V4L2) := msm-vidc.o
