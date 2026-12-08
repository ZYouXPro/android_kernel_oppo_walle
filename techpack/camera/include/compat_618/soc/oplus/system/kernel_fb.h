#ifndef _CAM_COMPAT_618_OPLUS_KERNEL_FB_H_
#define _CAM_COMPAT_618_OPLUS_KERNEL_FB_H_
#define FB_CAMERA_ID 0
static inline int oplus_kevent_fb(int module_id, const char *event_id,
				  unsigned char *payload)
{
	return 0;
}
#endif
