/* SPDX-License-Identifier: GPL-2.0-only */
/* The audit attribute is diagnostic output and is not read during acquisition. */

#ifndef UMS9117_NANDC_AUDIT_H
#define UMS9117_NANDC_AUDIT_H

static ssize_t audit_show(struct device *dev, struct device_attribute *attr,
			  char *buf)
{
	struct ums9117_nandc *nandc = dev_get_drvdata(dev);
	const struct ums9117_nandc_error *first = &nandc->first_error;
	ssize_t ret;

	if (nandc->parallel_nand) {
		const char *state;

		if (mutex_lock_interruptible(&nandc->io_mutex))
			return -ERESTARTSYS;
		state = nandc->io_faulted ? "failed" :
			nandc->chip	  ? "ready" :
					    "idle";
		ret = sysfs_emit(
			buf,
			"state=%s read_only=1 identify_only=%u\n"
			"arm_boot_mode=0x%08x id_raw=0x%08x\n"
			"last_error=%d total_commands=%u\n"
			"int_raw=0x%08x\n"
			"raw_registered=%u io_faulted=%u runtime_sessions=%u runtime_pages=%llu\n"
			"lifecycle_restored=%u lifecycle_restore_error=%d\n"
			"read_id_completed=%u read_id_raw_40=0x%08x read_id_raw_44=0x%08x\n"
			"parallel_pairs_checked=%u parallel_distinct_pairs=0x%02x\n"
			"read_error=%d last_page=%u\n"
			"physical_page_bytes=%u page_count=%u raw_bytes=%llu\n"
			"first_error=%d first_error_stage=%s first_error_regs_valid=%u\n"
			"first_error_int=0x%08x first_error_start=0x%08x\n"
			"first_error_cfg0=0x%08x first_error_cfg1=0x%08x\n"
			"first_error_cfg2=0x%08x first_error_cfg4=0x%08x\n"
			"first_error_timing0=0x%08x first_error_timing1=0x%08x\n"
			"first_error_readback_valid=%u first_error_address=0x%016llx\n"
			"first_error_expected=0x%08x first_error_observed=0x%08x first_error_mask=0x%08x\n",
			state, nandc->parallel_id_only, nandc->arm_boot_mode,
			nandc->id_raw, nandc->last_error,
			nandc->completed_operations, nandc->last_int_raw,
			nandc->raw_registered, nandc->io_faulted,
			nandc->runtime_sessions_completed,
			nandc->runtime_pages_completed,
			nandc->lifecycle_restored,
			nandc->lifecycle_restore_error,
			nandc->read_id_completed, nandc->parallel_id_result[0],
			nandc->parallel_id_result[1],
			nandc->parallel_pairs_checked,
			nandc->parallel_distinct_pairs, nandc->page_read_error,
			nandc->last_page, nandc->physical_page_bytes,
			nandc->page_count, nandc->raw_bytes, first->error,
			first->stage ? first->stage : "none", first->regs_valid,
			first->int_raw, first->start, first->cfg0, first->cfg1,
			first->cfg2, first->cfg4, first->timing0,
			first->timing1, first->readback_valid, first->address,
			first->expected, first->observed, first->mask);
		mutex_unlock(&nandc->io_mutex);
		return ret;
	}
	return sysfs_emit(
		buf,
		"state=%s read_only=1\n"
		"arm_boot_mode=0x%08x id_raw=0x%08x\n"
		"last_error=%d total_commands=%u\n"
		"feature_a0=0x%08x feature_b0=0x%08x feature_c0=0x%08x\n"
		"int_raw=0x%08x spi_status=0x%08x axim_status=0x%08x\n"
		"read_error=%d status_polls=%u page_status=0x%08x\n"
		"last_page=%u feature_state_valid=%u read_ecc_disabled=%u\n"
		"raw_feature_b0=0x%08x restored_feature_b0=0x%08x\n"
		"nand_feature_restored=%u feature_restore_error=%d\n"
		"physical_page_bytes=%u page_count=%u raw_bytes=%llu\n"
		"raw_registered=%u io_faulted=%u runtime_sessions=%u runtime_pages=%llu\n"
		"lifecycle_restored=%u lifecycle_restore_error=%d\n"
		"shared_aon_pin_gates_retained=1\n",
		nandc->failed			  ? "failed" :
		nandc->runtime_sessions_completed ? "ready" :
						    "idle",
		nandc->arm_boot_mode, nandc->id_raw, nandc->last_error,
		nandc->completed_operations, nandc->feature_raw[0],
		nandc->feature_raw[1], nandc->feature_raw[2],
		nandc->last_int_raw, nandc->last_spi_status,
		nandc->last_axim_status, nandc->page_read_error,
		nandc->status_poll_count, nandc->page_status, nandc->last_page,
		nandc->features_valid, nandc->read_ecc_disabled,
		nandc->raw_feature_b0, nandc->restored_feature_b0,
		nandc->nand_feature_restored, nandc->feature_restore_error,
		nandc->physical_page_bytes, nandc->page_count, nandc->raw_bytes,
		nandc->raw_registered, nandc->io_faulted,
		nandc->runtime_sessions_completed,
		nandc->runtime_pages_completed, nandc->lifecycle_restored,
		nandc->lifecycle_restore_error);
}

#endif /* UMS9117_NANDC_AUDIT_H */
