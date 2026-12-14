/// Volume inspection, scrubbing, linear & ring-wrapped decoding, and export orchestration.
use crate::exporters::{
    write_csv, write_jsonl, write_parquet, ExportFormat, ExportLayout,
};
use crate::ffi::{
    self, ScrubReport, STORAGE_OK, ZINF_CKPT_FLAG_RING_MODE, ZINF_CKPT_FLAG_RING_WRAPPED,
    ZINF_LOCK,
};
use crate::hardware::openable_path;
use crate::schema::{
    decode_field_value, format_timestamp, parse_zinf_config, resolve_schema, FieldValue,
    ZinfYamlConfig,
};
use serde::{Deserialize, Serialize};
use std::ffi::{CStr, CString};

/// RAII guard to close the global C driver when leaving a locked FFI block.
struct CloseGuard;
impl Drop for CloseGuard {
    fn drop(&mut self) {
        unsafe {
            ffi::zinf_core_close();
        }
    }
}

unsafe fn init_zinf_ctx(c_path: &CStr) -> Result<*mut ffi::ZinfCtx, String> {
    ffi::linux_driver_set_path(c_path.as_ptr());
    ffi::zinf_core_use_linux_driver();
    let ctx = ffi::zinf_ctx;
    if ctx.is_null() {
        return Err("zinf_ctx is null".into());
    }
    let rc = ffi::setup_storage(ctx);
    if rc != STORAGE_OK {
        return Err(format!(
            "setup_storage failed (rc={rc}) — check device path and permissions"
        ));
    }
    ffi::zinf_core_fix_mirror_offset();
    Ok(ctx)
}

unsafe fn open_zinf_readonly(
    c_path: &CStr,
    yaml_cfg: Option<&ZinfYamlConfig>,
) -> Result<(*mut ffi::ZinfCtx, VolumeInfo), String> {
    let ctx = init_zinf_ctx(c_path)?;
    if let Some(cfg) = yaml_cfg {
        ffi::zinf_core_apply_yaml_geometry(cfg.mirror_count, cfg.metadata_sectors);
    }
    let rc = ffi::zinf_core_open_readonly();
    if rc != STORAGE_OK {
        return Err(match rc {
            7 => "Selected image/device is not a ZINF volume (STORAGE_ERR_INVALID_FORMAT)".into(),
            8 => "ZINF metadata checkpoints are damaged (STORAGE_ERR_CORRUPT)".into(),
            12 => "Unsupported ZINF format version (STORAGE_ERR_UNSUPPORTED_VERSION)".into(),
            _ => format!("Cannot open ZINF volume (rc={rc})"),
        });
    }

    let mut first_sector: u64 = 0;
    let committed = ffi::zinf_core_committed_sectors(&mut first_sector);
    let flags = ffi::zinf_core_ckpt_flags();
    let ver = ffi::zinf_core_format_version();

    let info = VolumeInfo {
        format_version: ver,
        ring_mode: (flags & ZINF_CKPT_FLAG_RING_MODE) != 0,
        ring_wrapped: (flags & ZINF_CKPT_FLAG_RING_WRAPPED) != 0,
        ring_wraps: ffi::zinf_core_ring_wraps(),
        tail_sector: ffi::zinf_core_tail_sector(),
        first_committed_sector: first_sector,
        last_sector: ffi::zinf_core_last_sector(),
        committed_sectors: committed,
        usable_sectors: ffi::zinf_core_ring_capacity(),
        total_sectors: ffi::zinf_core_total_sectors(),
        generation: ffi::zinf_core_generation(),
        boot_session: ffi::zinf_core_boot_session(),
        next_seq: ffi::zinf_core_next_seq(),
        active_slot: ffi::zinf_core_active_slot(),
        sector_size: ffi::zinf_core_sector_size(),
        metadata_sectors: ffi::zinf_core_metadata_sectors(),
        mirror_count: ffi::zinf_core_mirror_count(),
        mirror_offset: ffi::zinf_core_mirror_offset(),
        msg_write_pos: ffi::zinf_core_msg_write_pos(),
        msg_capacity: ffi::zinf_core_msg_capacity(),
    };

    Ok((ctx, info))
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct VolumeInfo {
    pub format_version: u16,
    pub ring_mode: bool,
    pub ring_wrapped: bool,
    pub ring_wraps: u32,
    pub tail_sector: u64,
    pub first_committed_sector: u64,
    pub last_sector: u64,
    pub committed_sectors: u64,
    pub usable_sectors: u64,
    pub total_sectors: u64,
    pub generation: u64,
    pub boot_session: u32,
    pub next_seq: u64,
    pub active_slot: u8,
    pub sector_size: u32,
    pub metadata_sectors: u8,
    pub mirror_count: u8,
    pub mirror_offset: u64,
    pub msg_write_pos: u16,
    pub msg_capacity: u16,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ScrubResult {
    pub checked: u32,
    pub healthy: u32,
    pub repaired: u32,
    pub unrecoverable: u32,
    pub repair_failed: u32,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct ExtractProgress {
    pub current: u64,
    pub total: u64,
}

#[derive(Clone, Debug, Serialize, Deserialize)]
pub struct SectorRow {
    pub seq: u64,
    pub sector: u64,
    pub index: usize,
    pub boot_session: Option<u32>,
    pub record_type: String,
    pub time_base: String,
    pub timestamp: String,
    pub values: Vec<String>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Extraction {
    pub rows: Vec<SectorRow>,
    pub columns: Vec<String>,
    pub output_files: Vec<String>,
    pub format_version: u16,
    pub legacy: bool,
    pub gaps: Vec<(u64, u64)>,
    pub volume: VolumeInfo,
    pub total_records: usize,
}

pub struct DecodedRecord {
    pub seq: u64,
    pub sector: u64,
    pub index: usize,
    pub boot_session: Option<u32>,
    pub type_id: u8,
    pub time_base: &'static str,
    pub timestamp: String,
    pub values: Vec<Option<FieldValue>>,
}

/// Strictly read-only inspection of a ZINF device or image.
pub fn inspect_volume(device_path: &str) -> Result<VolumeInfo, String> {
    let open_path = openable_path(device_path);
    let c_path = CString::new(open_path.as_str()).map_err(|e| e.to_string())?;
    let _guard = ZINF_LOCK.lock().map_err(|e| e.to_string())?;
    let _close = CloseGuard;
    unsafe {
        let (_, info) = open_zinf_readonly(&c_path, None)?;
        Ok(info)
    }
}

/// Verify and repair all committed mirrors (handles linear & ring-wrapped volumes).
pub fn scrub_device(device_path: &str) -> Result<ScrubResult, String> {
    let open_path = openable_path(device_path);
    let c_path = CString::new(open_path.as_str()).map_err(|e| e.to_string())?;
    let _guard = ZINF_LOCK.lock().map_err(|e| e.to_string())?;
    let _close = CloseGuard;

    unsafe {
        let (_, info) = open_zinf_readonly(&c_path, None)?;
        if info.committed_sectors == 0 {
            return Ok(ScrubResult {
                checked: 0,
                healthy: 0,
                repaired: 0,
                unrecoverable: 0,
                repair_failed: 0,
            });
        }
        let mut report = ScrubReport::default();
        let rc = ffi::zinf_core_scrub_volume(&mut report);
        if rc != STORAGE_OK {
            return Err(format!("zinf_scrub_volume failed (rc={rc})"));
        }
        Ok(ScrubResult {
            checked: report.checked,
            healthy: report.healthy,
            repaired: report.repaired,
            unrecoverable: report.unrecoverable,
            repair_failed: report.repair_failed,
        })
    }
}

/// Export all committed measurements from `device_path` to CSV, JSONL, or Parquet
/// in either Combined or Per-Type layout. Handles linear v5, ring-wrapped v5,
/// counted 0x81, and legacy v4 0x01 sectors.
pub fn export_measurements(
    device_path: &str,
    output_path: &str,
    yaml_text: &str,
    format: ExportFormat,
    layout: ExportLayout,
    preview_limit: usize,
    progress: impl Fn(ExtractProgress),
) -> Result<Extraction, String> {
    let config = parse_zinf_config(yaml_text)?;
    let schema = resolve_schema(&config)?;

    let open_path = openable_path(device_path);
    let c_path = CString::new(open_path.as_str()).map_err(|e| e.to_string())?;
    let sector_size = config.sector_size as usize;
    let payload_size = unsafe { ffi::zinf_core_payload_size() };
    if sector_size != payload_size + config.header_size as usize + 4 {
        return Err("YAML sector geometry differs from the compiled storage driver".into());
    }

    let mut payload = vec![0u8; payload_size];
    let mut records: Vec<DecodedRecord> = Vec::new();
    let mut legacy = false;
    let mut gaps: Vec<(u64, u64)> = Vec::new();
    let mut fallback_seq: u64 = 0;

    let volume = {
        let _guard = ZINF_LOCK.lock().map_err(|e| e.to_string())?;
        let _close = CloseGuard;
        let (ctx, vol) = unsafe { open_zinf_readonly(&c_path, Some(&config))? };

        if vol.format_version == 4 {
            legacy = true;
        }

        let total_sectors = vol.committed_sectors;
        let mut lba = vol.first_committed_sector;

        for step in 0..total_sectors {
            let mut header = 0u8;
            let rc = unsafe {
                ffi::raid_read_with_header(ctx, lba, payload.as_mut_ptr(), &mut header)
            };

            if rc == STORAGE_OK {
                if header == 0x82 {
                    if payload.len() >= 16 {
                        let boot_session =
                            u32::from_le_bytes(payload[0..4].try_into().unwrap());
                        let first_seq =
                            u64::from_le_bytes(payload[4..12].try_into().unwrap());
                        let rec_count =
                            u16::from_le_bytes(payload[12..14].try_into().unwrap()) as usize;
                        let used_bytes =
                            u16::from_le_bytes(payload[14..16].try_into().unwrap()) as usize;
                        let max_used = payload.len() - 16;

                        if used_bytes <= max_used {
                            let end = 16 + used_bytes;
                            let mut off = 16usize;
                            for ridx in 0..rec_count {
                                if off + 4 > end {
                                    break;
                                }
                                let type_id = payload[off];
                                let rec_flags = payload[off + 1];
                                let wire_len = u16::from_le_bytes([
                                    payload[off + 2],
                                    payload[off + 3],
                                ]) as usize;
                                off += 4;

                                let time_base_code = rec_flags & 0x07;
                                let (tb_str, ts_str) = if time_base_code != 0 {
                                    if off + 8 > end {
                                        break;
                                    }
                                    let raw_ts = u64::from_le_bytes(
                                        payload[off..off + 8].try_into().unwrap(),
                                    );
                                    off += 8;
                                    match format_timestamp(time_base_code, raw_ts) {
                                        Ok(pair) => pair,
                                        Err(()) => {
                                            off = off.saturating_add(wire_len);
                                            continue;
                                        }
                                    }
                                } else {
                                    ("", String::new())
                                };

                                if off + wire_len > end {
                                    break;
                                }
                                let wire_slice = &payload[off..off + wire_len];
                                off += wire_len;

                                if let Some(rt) = schema.types_by_id.get(&type_id) {
                                    if wire_len >= rt.wire_size {
                                        let mut foff = 0usize;
                                        let values: Vec<Option<FieldValue>> = rt
                                            .fields
                                            .iter()
                                            .map(|f| {
                                                decode_field_value(
                                                    wire_slice,
                                                    &mut foff,
                                                    &f.field_type,
                                                )
                                            })
                                            .collect();
                                        let seq = first_seq + ridx as u64;
                                        if seq >= fallback_seq {
                                            fallback_seq = seq + 1;
                                        }
                                        records.push(DecodedRecord {
                                            seq,
                                            sector: lba,
                                            index: ridx,
                                            boot_session: Some(boot_session),
                                            type_id,
                                            time_base: tb_str,
                                            timestamp: ts_str,
                                            values,
                                        });
                                    }
                                }
                            }
                        }
                    }
                } else {
                    let rt = &schema.types_by_id[&schema.first_type_id];
                    let max_records = if header == 0x81 {
                        (payload_size.saturating_sub(2)) / rt.wire_size
                    } else {
                        payload_size / rt.wire_size
                    };
                    let record_count = if header == 0x81 {
                        let stored = u16::from_le_bytes([
                            payload[payload_size - 2],
                            payload[payload_size - 1],
                        ]) as usize;
                        stored.min(max_records)
                    } else {
                        legacy = true;
                        max_records
                    };

                    for i in 0..record_count {
                        let start = i * rt.wire_size;
                        let rec = &payload[start..start + rt.wire_size];
                        if header != 0x81 && rec.iter().all(|&b| b == 0) {
                            continue;
                        }
                        let mut foff = 0usize;
                        let values: Vec<Option<FieldValue>> = rt
                            .fields
                            .iter()
                            .map(|f| decode_field_value(rec, &mut foff, &f.field_type))
                            .collect();
                        let seq = fallback_seq;
                        fallback_seq += 1;
                        records.push(DecodedRecord {
                            seq,
                            sector: lba,
                            index: i,
                            boot_session: None,
                            type_id: rt.id,
                            time_base: "",
                            timestamp: String::new(),
                            values,
                        });
                    }
                }
            } else {
                match gaps.last_mut() {
                    Some((_, end)) if *end + 1 == lba => *end = lba,
                    _ => gaps.push((lba, lba)),
                }
            }

            if step % 20 == 0 || step + 1 == total_sectors {
                progress(ExtractProgress {
                    current: step + 1,
                    total: total_sectors,
                });
            }

            lba = unsafe { ffi::zinf_core_next_logical_sector(lba) };
        }

        vol
    };

    let output_files = if output_path.is_empty() {
        Vec::new()
    } else {
        match format {
            ExportFormat::Csv => write_csv(output_path, layout, &schema, &records)?,
            ExportFormat::Jsonl => write_jsonl(output_path, layout, &schema, &records)?,
            ExportFormat::Parquet => write_parquet(output_path, layout, &schema, &records)?,
        }
    };

    let total_records = records.len();
    let preview_cap = preview_limit.min(total_records);
    let mut preview_rows: Vec<SectorRow> = Vec::with_capacity(preview_cap);
    for rec in records.iter().take(preview_cap) {
        let Some(rt) = schema.types_by_id.get(&rec.type_id) else {
            continue;
        };
        let mut combined_vals = vec![String::new(); schema.combined_columns.len()];
        for (i, fv) in rec.values.iter().enumerate() {
            if let Some(&col_idx) = rt.combined_offsets.get(i) {
                combined_vals[col_idx] = fv.map(|x| x.format_csv()).unwrap_or_default();
            }
        }
        preview_rows.push(SectorRow {
            seq: rec.seq,
            sector: rec.sector,
            index: rec.index,
            boot_session: rec.boot_session,
            record_type: rt.name.clone(),
            time_base: rec.time_base.to_owned(),
            timestamp: rec.timestamp.clone(),
            values: combined_vals,
        });
    }

    Ok(Extraction {
        rows: preview_rows,
        columns: schema.combined_columns,
        output_files,
        format_version: volume.format_version,
        legacy,
        gaps,
        volume,
        total_records,
    })
}
