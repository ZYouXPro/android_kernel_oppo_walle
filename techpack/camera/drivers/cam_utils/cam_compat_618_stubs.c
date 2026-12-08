// SPDX-License-Identifier: GPL-2.0-only
#include <linux/types.h>
#include <linux/kernel.h>

int __weak wl2868c_check_ldo_status(void)
{
	return 0;
}

int __weak wl2868c_ldo_enable(unsigned int ldo_num, unsigned int mv)
{
	return 0;
}

int __weak wl2868c_ldo_disable(unsigned int ldo_num)
{
	return 0;
}

int __weak cam_flash_on(void *fctrl, void *flash_data, int mode)
{
	return 0;
}

int __weak cam_flash_off(void *fctrl)
{
	return 0;
}
