#ifndef _CAM_COMPAT_618_LEDS_QPNP_FLASH_H_
#define _CAM_COMPAT_618_LEDS_QPNP_FLASH_H_
#include <linux/leds.h>
#ifndef ENABLE_REGULATOR
#define ENABLE_REGULATOR		BIT(0)
#define DISABLE_REGULATOR		BIT(1)
#define QUERY_MAX_AVAIL_CURRENT		BIT(2)
#endif
static inline int qpnp_flash_led_prepare(struct led_trigger *trig, int options,
					 int *max_current)
{
	if ((options & QUERY_MAX_AVAIL_CURRENT) && max_current)
		*max_current = 1000;
	return 0;
}
#endif
