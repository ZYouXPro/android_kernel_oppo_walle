/* SPDX-License-Identifier: GPL-2.0 */

#ifndef __Q6CORE_H__
#define __Q6CORE_H__

struct q6core_svc_api_info {
	uint32_t service_id;
	uint32_t api_version;
	uint32_t api_branch_version;
};

bool q6core_is_adsp_ready(void);
int q6core_get_svc_api_info(int svc_id, struct q6core_svc_api_info *ainfo);


struct avcs_load_unload_modules_sec_payload {
	uint32_t module_type;
	uint32_t id1;
	uint32_t id2;
	uint32_t handle_lsw;
	uint32_t handle_msw;
} __packed;

struct avcs_load_unload_modules_payload {
	uint32_t num_modules;
	struct avcs_load_unload_modules_sec_payload load_unload_info[];
} __packed;

int q6core_avcs_load_unload_modules(struct avcs_load_unload_modules_payload *payload,
				    bool load);

#endif /* __Q6CORE_H__ */
