#ifndef _CAM_COMPAT_618_OPLUS_OLC_H_
#define _CAM_COMPAT_618_OPLUS_OLC_H_
#include <linux/types.h>
#define OLC_FLAG_LOG_ANDROID	0x1
struct exception_info {
	u64 time;
	u32 exceptionId;
	u32 exceptionType;
	u32 level;
	u32 atomicLogs;
	char module[64];
	char logParams[128];
};
static inline int olc_raise_exception(struct exception_info *exp)
{
	return 0;
}
#endif
