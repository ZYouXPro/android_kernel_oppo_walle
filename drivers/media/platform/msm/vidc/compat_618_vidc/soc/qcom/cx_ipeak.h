#ifndef _COMPAT_618_CX_IPEAK_H_
#define _COMPAT_618_CX_IPEAK_H_
#include <linux/of.h>
struct cx_ipeak_client;
static inline struct cx_ipeak_client *cx_ipeak_register(
		struct device_node *dev_node, const char *client_name)
{
	return NULL;
}
static inline void cx_ipeak_unregister(struct cx_ipeak_client *client) {}
static inline int cx_ipeak_update(struct cx_ipeak_client *client, bool vote)
{
	return 0;
}
#endif
