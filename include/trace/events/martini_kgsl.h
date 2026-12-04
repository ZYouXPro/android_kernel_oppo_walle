/* SPDX-License-Identifier: GPL-2.0-only */
#undef TRACE_SYSTEM
#define TRACE_SYSTEM martini_kgsl

#if !defined(_TRACE_MARTINI_KGSL_H) || defined(TRACE_HEADER_MULTI_READ)
#define _TRACE_MARTINI_KGSL_H

#include <linux/tracepoint.h>

TRACE_EVENT(kgsl_init_stage,
	TP_PROTO(const char *stage, int ret),
	TP_ARGS(stage, ret),
	TP_STRUCT__entry(
		__string(stage, stage)
		__field(int, ret)
	),
	TP_fast_assign(
		__assign_str(stage);
		__entry->ret = ret;
	),
	TP_printk("%s ret=%d", __get_str(stage), __entry->ret)
);

#endif

#include <trace/define_trace.h>
