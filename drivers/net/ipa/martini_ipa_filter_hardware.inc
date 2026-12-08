/* SPDX-License-Identifier: GPL-2.0-only */
/* IPA v4.5+ filter rule layout, using the original Qualcomm equations. */
#define MARTINI_IPA_FILTER_BANK_SIZE 8192
#define MARTINI_IPA_FILTER_ALLOC_SIZE (4 * MARTINI_IPA_FILTER_BANK_SIZE + 32)

static u8 *martini_ipa_write_8(u8 value, u8 *dest)
{
	*dest = value;
	return dest + 1;
}

static u8 *martini_ipa_write_16(u16 value, u8 *dest)
{
	put_unaligned_le16(value, dest);
	return dest + 2;
}

static u8 *martini_ipa_write_32(u32 value, u8 *dest)
{
	put_unaligned_le32(value, dest);
	return dest + 4;
}

static u8 *martini_ipa_pad_64(u8 *dest)
{
	return PTR_ALIGN(dest, 8);
}

/* martini_ipa_encode_equations is selected from the original driver's
 * ipa_fltrt_generate_hw_rule_bdy_from_eq(), retaining the equation order.
 */

static int martini_ipa_extra_bytes(
	const struct ipa_filter_rule_type_v01 *attrib)
{
	int num = 0;

	/*
	 * tos_eq_present field has two meanings:
	 * tos equation for IPA ver < 4.5 (as the field name reveals)
	 * pure_ack equation for IPA ver >= 4.5
	 * In both cases it needs one extra word.
	 */
	if (attrib->tos_eq_present)
		num++;
	if (attrib->protocol_eq_present)
		num++;
	if (attrib->tc_eq_present)
		num++;
	num += attrib->num_offset_meq_128;
	num += attrib->num_offset_meq_32;
	num += attrib->num_ihl_offset_meq_32;
	num += attrib->num_ihl_offset_range_16;
	if (attrib->ihl_offset_eq_32_present)
		num++;
	if (attrib->ihl_offset_eq_16_present)
		num++;

	return num;
}

static int martini_ipa_encode_equations(
		const struct ipa_filter_rule_type_v01 *attrib, u8 **buf)
{
	u8 num_offset_meq_32 = attrib->num_offset_meq_32;
	u8 num_ihl_offset_range_16 = attrib->num_ihl_offset_range_16;
	u8 num_ihl_offset_meq_32 = attrib->num_ihl_offset_meq_32;
	u8 num_offset_meq_128 = attrib->num_offset_meq_128;
	int i;
	int extra_bytes;
	u8 *extra;
	u8 *rest;

	extra_bytes = martini_ipa_extra_bytes(attrib);
	/* only 3 eq does not have extra word param, 13 out of 16 is the number
	 * of equations that needs extra word param
	 */
	if (extra_bytes > 13) {
		pr_err("too much extra bytes\n");
		return -EPERM;
	} else if (extra_bytes > 8) {
		/* two extra words */
		extra = *buf;
		rest = *buf + 8 * 2;
	} else if (extra_bytes > 0) {
		/* single exra word */
		extra = *buf;
		rest = *buf + 8;
	} else {
		/* no extra words */
		extra = NULL;
		rest = *buf;
	}

	/*
	 * tos_eq_present field has two meanings:
	 * tos equation for IPA ver < 4.5 (as the field name reveals)
	 * pure_ack equation for IPA ver >= 4.5
	 * In both cases it needs one extra word.
	 */
	if (attrib->tos_eq_present) {
		extra = martini_ipa_write_8(0, extra);
	}

	if (attrib->protocol_eq_present)
		extra = martini_ipa_write_8(attrib->protocol_eq, extra);

	if (attrib->tc_eq_present)
		extra = martini_ipa_write_8(attrib->tc_eq, extra);

	if (num_offset_meq_128) {
		extra = martini_ipa_write_8(attrib->offset_meq_128[0].offset, extra);
		for (i = 0; i < 8; i++)
			rest = martini_ipa_write_8(attrib->offset_meq_128[0].mask[i],
				rest);
		for (i = 0; i < 8; i++)
			rest = martini_ipa_write_8(attrib->offset_meq_128[0].value[i],
				rest);
		for (i = 8; i < 16; i++)
			rest = martini_ipa_write_8(attrib->offset_meq_128[0].mask[i],
				rest);
		for (i = 8; i < 16; i++)
			rest = martini_ipa_write_8(attrib->offset_meq_128[0].value[i],
				rest);
		num_offset_meq_128--;
	}

	if (num_offset_meq_128) {
		extra = martini_ipa_write_8(attrib->offset_meq_128[1].offset, extra);
		for (i = 0; i < 8; i++)
			rest = martini_ipa_write_8(attrib->offset_meq_128[1].mask[i],
				rest);
		for (i = 0; i < 8; i++)
			rest = martini_ipa_write_8(attrib->offset_meq_128[1].value[i],
				rest);
		for (i = 8; i < 16; i++)
			rest = martini_ipa_write_8(attrib->offset_meq_128[1].mask[i],
				rest);
		for (i = 8; i < 16; i++)
			rest = martini_ipa_write_8(attrib->offset_meq_128[1].value[i],
				rest);
		num_offset_meq_128--;
	}

	if (num_offset_meq_32) {
		extra = martini_ipa_write_8(attrib->offset_meq_32[0].offset, extra);
		rest = martini_ipa_write_32(attrib->offset_meq_32[0].mask, rest);
		rest = martini_ipa_write_32(attrib->offset_meq_32[0].value, rest);
		num_offset_meq_32--;
	}

	if (num_offset_meq_32) {
		extra = martini_ipa_write_8(attrib->offset_meq_32[1].offset, extra);
		rest = martini_ipa_write_32(attrib->offset_meq_32[1].mask, rest);
		rest = martini_ipa_write_32(attrib->offset_meq_32[1].value, rest);
		num_offset_meq_32--;
	}

	if (num_ihl_offset_meq_32) {
		extra = martini_ipa_write_8(attrib->ihl_offset_meq_32[0].offset,
		extra);

		rest = martini_ipa_write_32(attrib->ihl_offset_meq_32[0].mask, rest);
		rest = martini_ipa_write_32(attrib->ihl_offset_meq_32[0].value, rest);
		num_ihl_offset_meq_32--;
	}

	if (num_ihl_offset_meq_32) {
		extra = martini_ipa_write_8(attrib->ihl_offset_meq_32[1].offset,
		extra);

		rest = martini_ipa_write_32(attrib->ihl_offset_meq_32[1].mask, rest);
		rest = martini_ipa_write_32(attrib->ihl_offset_meq_32[1].value, rest);
		num_ihl_offset_meq_32--;
	}

	if (attrib->metadata_meq32_present) {
		rest = martini_ipa_write_32(attrib->metadata_meq32.mask, rest);
		rest = martini_ipa_write_32(attrib->metadata_meq32.value, rest);
	}

	if (num_ihl_offset_range_16) {
		extra = martini_ipa_write_8(attrib->ihl_offset_range_16[0].offset,
		extra);

		rest = martini_ipa_write_16(attrib->ihl_offset_range_16[0].range_high,
				rest);
		rest = martini_ipa_write_16(attrib->ihl_offset_range_16[0].range_low,
				rest);
		num_ihl_offset_range_16--;
	}

	if (num_ihl_offset_range_16) {
		extra = martini_ipa_write_8(attrib->ihl_offset_range_16[1].offset,
		extra);

		rest = martini_ipa_write_16(attrib->ihl_offset_range_16[1].range_high,
				rest);
		rest = martini_ipa_write_16(attrib->ihl_offset_range_16[1].range_low,
				rest);
		num_ihl_offset_range_16--;
	}

	if (attrib->ihl_offset_eq_32_present) {
		extra = martini_ipa_write_8(attrib->ihl_offset_eq_32.offset, extra);
		rest = martini_ipa_write_32(attrib->ihl_offset_eq_32.value, rest);
	}

	if (attrib->ihl_offset_eq_16_present) {
		extra = martini_ipa_write_8(attrib->ihl_offset_eq_16.offset, extra);
		rest = martini_ipa_write_16(attrib->ihl_offset_eq_16.value, rest);
		rest = martini_ipa_write_16(0, rest);
	}

	if (attrib->flow_eq_present)
		rest = martini_ipa_write_32(attrib->flow_eq & 0xFFFFF, rest);

	if (extra)
		extra = martini_ipa_pad_64(extra);
	rest = martini_ipa_pad_64(rest);
	*buf = rest;

	return 0;
}


static int martini_ipa_encode_rule(const struct ipa_filter_spec_ex_type_v01 *rule,
				 unsigned int index, u8 *dest, size_t *length)
{
	const struct ipa_filter_rule_type_v01 *eq = &rule->filter_rule;
	u8 *end = dest + 8;
	u64 header;
	int ret;

	if (rule->ip_type > 1 || rule->filter_action > 3 ||
	    rule->route_table_index > 31 || rule->rule_id >= 1023 ||
	    eq->num_offset_meq_128 > 2 || eq->num_offset_meq_32 > 2 ||
	    eq->num_ihl_offset_meq_32 > 2 || eq->num_ihl_offset_range_16 > 2)
		return -EINVAL;

	header = eq->rule_eq_bitmap;
	header |= (u64)rule->filter_action << 16;
	header |= (u64)rule->route_table_index << 21;
	header |= BIT_ULL(26); /* retain the QMAP header */
	header |= (u64)(1023 - index) << 32;
	header |= (u64)rule->rule_id << 48;
	put_unaligned_le64(header, dest);
	ret = martini_ipa_encode_equations(eq, &end);
	if (ret)
		return ret;
	*length = end - dest;
	return 0;
}

static int martini_ipa_install_rules(struct ipa *ipa,
		const struct ipa_install_fltr_rule_req_msg_v01 *req)
{
	struct ipa_endpoint *endpoint = ipa->name_map[IPA_ENDPOINT_AP_MODEM_TX];
	const struct ipa_mem *mem;
	struct gsi_trans *trans;
	dma_addr_t address[2];
	u32 sizes[2] = { };
	u32 bank = ipa->martini_filter_bank ^ 1;
	u32 endpoint_slot;
	u32 i;
	u8 *staging;
	int ret;

	dev_info(ipa->dev, "martini_ipa_install_input: ex=%u ex2=%u count=%u source=%u/%u expected=%u xlat=%u/%u firewall=%u/%u\n",
		 req->filter_spec_ex_list_valid, req->filter_spec_ex2_list_valid,
		 req->filter_spec_ex_list_len, req->source_pipe_index_valid,
		 req->source_pipe_index, endpoint->endpoint_id,
		 req->xlat_filter_indices_list_valid, req->xlat_filter_indices_list_len,
		 req->ul_firewall_indices_list_valid, req->ul_firewall_indices_list_len);
	if (!req->filter_spec_ex_list_valid || req->filter_spec_ex2_list_valid ||
	    req->filter_spec_ex_list_len > QMI_IPA_MAX_FILTERS_V01)
		return -EOPNOTSUPP;
	if (!ipa->martini_filter_virt || ipa->version != IPA_VERSION_4_9 ||
	    !(ipa->filtered & BIT_ULL(endpoint->endpoint_id)))
		return -ENODEV;
	staging = kzalloc(2 * MARTINI_IPA_FILTER_BANK_SIZE, GFP_KERNEL);
	if (!staging)
		return -ENOMEM;

	for (i = 0; i < 2; i++) {
		u32 offset = (2 * bank + i) * MARTINI_IPA_FILTER_BANK_SIZE;

		address[i] = ipa->martini_filter_addr + offset;
	}
	for (i = 0; i < req->filter_spec_ex_list_len; i++) {
		const struct ipa_filter_spec_ex_type_v01 *rule = &req->filter_spec_ex_list[i];
		u32 family = rule->ip_type;
		u8 *dest;
		size_t length;

		if (family > 1 || sizes[family] + 256 > MARTINI_IPA_FILTER_BANK_SIZE) {
			ret = -E2BIG;
			goto out_staging;
		}
		dest = staging + family * MARTINI_IPA_FILTER_BANK_SIZE + sizes[family];
		ret = martini_ipa_encode_rule(rule, i, dest, &length);
		if (ret)
			goto out_staging;
		sizes[family] += length;
	}
	ret = pm_runtime_resume_and_get(ipa->dev);
	if (ret < 0)
		goto out_staging;
	/* Drain users of the previous bank before it can be reused. */
	trans = ipa_cmd_trans_alloc(ipa, ipa_cmd_pipeline_clear_count());
	if (!trans) {
		ret = -EBUSY;
		goto out_power;
	}
	ipa_cmd_pipeline_clear_add(trans);
	gsi_trans_commit_wait(trans);
	ipa_cmd_pipeline_clear_wait(ipa);
	memcpy(ipa->martini_filter_virt + 2 * bank * MARTINI_IPA_FILTER_BANK_SIZE,
	       staging, 2 * MARTINI_IPA_FILTER_BANK_SIZE);
	trans = ipa_cmd_trans_alloc(ipa, 4);
	if (!trans) {
		ret = -EBUSY;
		goto out_power;
	}
	endpoint_slot = 1 + hweight64(ipa->filtered & (BIT_ULL(endpoint->endpoint_id) - 1));
	for (i = 0; i < 2; i++) {
		u32 pointer_offset = 4 * MARTINI_IPA_FILTER_BANK_SIZE + (2 * bank + i) * 8;
		__le64 *pointer = ipa->martini_filter_virt + pointer_offset;

		*pointer = cpu_to_le64(address[i]);
		mem = ipa_mem_find(ipa, i ? IPA_MEM_V6_FILTER : IPA_MEM_V4_FILTER);
		ipa_cmd_dma_shared_mem_add(trans, mem->offset + endpoint_slot * 8,
					  8, ipa->martini_filter_addr + pointer_offset, true);
		/* All supplied rules are evaluated in order in the nonhash table. */
		mem = ipa_mem_find(ipa, i ? IPA_MEM_V6_FILTER_HASHED : IPA_MEM_V4_FILTER_HASHED);
		ipa_cmd_dma_shared_mem_add(trans, mem->offset + endpoint_slot * 8,
					  8, ipa->table_addr + 16, true);
	}
	dma_wmb();
	gsi_trans_commit_wait(trans);
	ret = ipa_table_hash_flush(ipa);
	if (!ret)
		ipa->martini_filter_bank = bank;
	dev_info(ipa->dev, "martini_ipa_rules_installed: count=%u ep=%u slot=%u v4=%u v6=%u ret=%d\n",
		 req->filter_spec_ex_list_len, endpoint->endpoint_id,
		 endpoint_slot, sizes[0], sizes[1], ret);
out_power:
	pm_runtime_mark_last_busy(ipa->dev);
	pm_runtime_put_autosuspend(ipa->dev);
out_staging:
	kfree(staging);
	return ret;
}

static void martini_ipa_notify_rules_work(struct work_struct *work)
{
	struct ipa_qmi *ipa_qmi = container_of(work, struct ipa_qmi, martini_notify_work);
	struct ipa *ipa = container_of(ipa_qmi, struct ipa, qmi);
	struct ipa_fltr_installed_notif_req_msg_v01 *req;
	struct ipa_fltr_installed_notif_resp_msg_v01 rsp = { };
	struct qmi_txn txn;
	int ret;

	req = kzalloc(sizeof(*req), GFP_KERNEL);
	if (!req)
		return;
	mutex_lock(&ipa_qmi->martini_rules_lock);
	if (!ipa_qmi->martini_rules) {
		mutex_unlock(&ipa_qmi->martini_rules_lock);
		kfree(req);
		return;
	}
	req->source_pipe_index = ipa->name_map[IPA_ENDPOINT_AP_MODEM_TX]->endpoint_id;
	req->install_status = ipa_qmi->martini_install_status;
	req->rule_id_valid = !req->install_status;
	if (req->rule_id_valid) {
		unsigned int i;

		req->rule_id_len = ipa_qmi->martini_rules->filter_spec_ex_list_len;
		for (i = 0; i < req->rule_id_len; i++)
			req->rule_id[i] = ipa_qmi->martini_rules->filter_spec_ex_list[i].rule_id;
	}
	mutex_unlock(&ipa_qmi->martini_rules_lock);
	ret = qmi_txn_init(&ipa_qmi->client_handle, &txn,
			   ipa3_fltr_installed_notif_resp_msg_data_v01_ei, &rsp);
	if (ret < 0)
		goto out;
	ret = qmi_send_request(&ipa_qmi->client_handle, &ipa_qmi->modem_sq, &txn,
			       QMI_IPA_FILTER_INSTALLED_NOTIF_REQ_V01,
			       QMI_IPA_FILTER_INSTALLED_NOTIF_REQ_MAX_MSG_LEN_V01,
			       ipa3_fltr_installed_notif_req_msg_data_v01_ei, req);
	if (ret)
		qmi_txn_cancel(&txn);
	else
		ret = qmi_txn_wait(&txn, msecs_to_jiffies(5000));
out:
	dev_info(ipa->dev, "martini_ipa_rules_notify: installed=%u count=%u ret=%d result=%u error=%u\n",
		 !req->install_status, req->rule_id_len, ret, rsp.resp.result, rsp.resp.error);
	kfree(req);
}
