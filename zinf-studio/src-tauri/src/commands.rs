/// Tauri command implementations: device scanning, data extraction, integrity check, config.
use crate::hardware::{loop_backing_file, scan_zinf_devices as hw_scan, DeviceInfo};
use crate::zinf_ffi::{self, ScrubReport, STORAGE_OK};
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, HashMap};
use std::ffi::CString;
use std::fs;
use std::io::{BufRead, Write as IoWrite};
use std::path::Path;
use std::process::Command;
use std::sync::Mutex;
use tauri::{AppHandle, Emitter};

/// Global lock to serialise all C library calls (not thread-safe internally)
static ZINF_LOCK: Mutex<()> = Mutex::new(());

fn openable_path(device_path: &str) -> String {
    if device_path.contains("loop") {
        loop_backing_file(device_path).unwrap_or_else(|| device_path.to_owned())
    } else {
        device_path.to_owned()
    }
}

/// Wire linux_driver into zinf_ctx and call setup_storage (driver init only).
/// Must be called inside ZINF_LOCK. `c_path` must outlive all subsequent FFI calls.
unsafe fn init_zinf_ctx(c_path: &std::ffi::CStr) -> Result<*mut zinf_ffi::ZinfCtx, String> {
    zinf_ffi::linux_driver_set_path(c_path.as_ptr());
    zinf_ffi::zinf_studio_use_linux_driver();
    let ctx = zinf_ffi::zinf_ctx;
    if ctx.is_null() {
        return Err("zinf_ctx is null".into());
    }
    let rc = zinf_ffi::setup_storage(ctx);
    if rc != STORAGE_OK {
        return Err(format!(
            "setup_storage failed (rc={rc}) — check device path and permissions"
        ));
    }
    zinf_ffi::zinf_studio_fix_mirror_offset();
    Ok(ctx)
}

/// Open an existing ZINF v5 or legacy v4 volume read-only (never writes bytes).
unsafe fn open_zinf_readonly(
    c_path: &std::ffi::CStr,
    yaml_cfg: Option<&ZinfYamlConfig>,
) -> Result<(*mut zinf_ffi::ZinfCtx, u16), String> {
    let ctx = init_zinf_ctx(c_path)?;
    if let Some(cfg) = yaml_cfg {
        zinf_ffi::zinf_studio_apply_yaml_geometry(cfg.mirror_count, cfg.metadata_sectors);
    }
    let rc = zinf_ffi::zinf_studio_open_readonly();
    if rc != STORAGE_OK {
        return Err(match rc {
            7 => "Selected image/device is not a ZINF volume (STORAGE_ERR_INVALID_FORMAT)".into(),
            8 => "ZINF metadata checkpoints are damaged (STORAGE_ERR_CORRUPT)".into(),
            12 => "Unsupported ZINF format version (STORAGE_ERR_UNSUPPORTED_VERSION)".into(),
            _ => format!("Cannot open ZINF volume (rc={rc})"),
        });
    }
    let ver = zinf_ffi::zinf_studio_format_version();
    Ok((ctx, ver))
}

// ---------------------------------------------------------------------------
// YAML config types
// ---------------------------------------------------------------------------

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct YamlField {
    pub name: String,
    #[serde(rename = "type")]
    pub field_type: String,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct YamlDataType {
    pub name: String,
    #[serde(default)]
    pub id: Option<u8>,
    pub fields: Vec<YamlField>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ZinfYamlConfig {
    pub sector_size: u16,
    pub mirror_count: u8,
    #[serde(default = "default_metadata_sectors")]
    pub metadata_sectors: u8,
    #[serde(default = "default_header_size")]
    pub header_size: u8,
    #[serde(default = "default_max_bad_sectors")]
    pub max_bad_sectors: u32,
    pub data_types: Vec<YamlDataType>,
}

fn default_metadata_sectors() -> u8 {
    4
}
fn default_header_size() -> u8 {
    1
}
fn default_max_bad_sectors() -> u32 {
    64
}

#[derive(Serialize, Deserialize)]
struct ZinfYamlRoot {
    zinf: ZinfYamlConfig,
}

fn parse_zinf_config(yaml_text: &str) -> Result<ZinfYamlConfig, String> {
    if let Ok(root) = serde_yaml::from_str::<ZinfYamlRoot>(yaml_text) {
        return Ok(root.zinf);
    }
    serde_yaml::from_str::<ZinfYamlConfig>(yaml_text)
        .map_err(|e| format!("YAML parse error: {e}"))
}

// ---------------------------------------------------------------------------
// Wire & timestamp helpers
// ---------------------------------------------------------------------------

fn field_wire_size(field_type: &str) -> Result<usize, String> {
    match field_type {
        "float" | "f32" | "int32_t" | "i32" | "int" | "uint32_t" | "u32" | "unsigned int" => Ok(4),
        "double" | "f64" | "int64_t" | "i64" | "uint64_t" | "u64" => Ok(8),
        "int16_t" | "i16" | "uint16_t" | "u16" => Ok(2),
        "int8_t" | "i8" | "char" | "uint8_t" | "u8" => Ok(1),
        other => Err(format!("Unsupported YAML field type '{other}'")),
    }
}

fn format_field_value(payload: &[u8], offset: &mut usize, field_type: &str) -> String {
    match field_type {
        "float" | "f32" => {
            if *offset + 4 <= payload.len() {
                let b: [u8; 4] = payload[*offset..*offset + 4].try_into().unwrap();
                *offset += 4;
                format!("{:.4}", f32::from_le_bytes(b))
            } else {
                *offset += 4;
                String::new()
            }
        }
        "double" | "f64" => {
            if *offset + 8 <= payload.len() {
                let b: [u8; 8] = payload[*offset..*offset + 8].try_into().unwrap();
                *offset += 8;
                format!("{:.6}", f64::from_le_bytes(b))
            } else {
                *offset += 8;
                String::new()
            }
        }
        "int64_t" | "i64" => {
            if *offset + 8 <= payload.len() {
                let b: [u8; 8] = payload[*offset..*offset + 8].try_into().unwrap();
                *offset += 8;
                i64::from_le_bytes(b).to_string()
            } else {
                *offset += 8;
                String::new()
            }
        }
        "uint64_t" | "u64" => {
            if *offset + 8 <= payload.len() {
                let b: [u8; 8] = payload[*offset..*offset + 8].try_into().unwrap();
                *offset += 8;
                u64::from_le_bytes(b).to_string()
            } else {
                *offset += 8;
                String::new()
            }
        }
        "int32_t" | "i32" | "int" => {
            if *offset + 4 <= payload.len() {
                let b: [u8; 4] = payload[*offset..*offset + 4].try_into().unwrap();
                *offset += 4;
                i32::from_le_bytes(b).to_string()
            } else {
                *offset += 4;
                String::new()
            }
        }
        "uint32_t" | "u32" | "unsigned int" => {
            if *offset + 4 <= payload.len() {
                let b: [u8; 4] = payload[*offset..*offset + 4].try_into().unwrap();
                *offset += 4;
                u32::from_le_bytes(b).to_string()
            } else {
                *offset += 4;
                String::new()
            }
        }
        "int16_t" | "i16" => {
            if *offset + 2 <= payload.len() {
                let b: [u8; 2] = payload[*offset..*offset + 2].try_into().unwrap();
                *offset += 2;
                i16::from_le_bytes(b).to_string()
            } else {
                *offset += 2;
                String::new()
            }
        }
        "uint16_t" | "u16" => {
            if *offset + 2 <= payload.len() {
                let b: [u8; 2] = payload[*offset..*offset + 2].try_into().unwrap();
                *offset += 2;
                u16::from_le_bytes(b).to_string()
            } else {
                *offset += 2;
                String::new()
            }
        }
        "int8_t" | "i8" | "char" => {
            let v = if *offset < payload.len() {
                (payload[*offset] as i8).to_string()
            } else {
                String::new()
            };
            *offset += 1;
            v
        }
        _ => {
            let v = if *offset < payload.len() {
                payload[*offset].to_string()
            } else {
                String::new()
            };
            *offset += 1;
            v
        }
    }
}

fn unix_secs_to_ymd_hms(secs: u64) -> (i64, u64, u64, u64, u64, u64) {
    let days = (secs / 86_400) as i64;
    let tod = secs % 86_400;
    let hour = tod / 3600;
    let min = (tod % 3600) / 60;
    let sec = tod % 60;

    // Howard Hinnant civil-from-days algorithm
    let z = days + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = (z - era * 146_097) as u64;
    let yoe = (doe - doe / 1460 + doe / 36_524 - doe / 146_096) / 365;
    let y = (yoe as i64) + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let d = doy - (153 * mp + 2) / 5 + 1;
    let m = if mp < 10 { mp + 3 } else { mp - 9 };
    let yr = if m <= 2 { y + 1 } else { y };
    (yr, m, d, hour, min, sec)
}

fn format_timestamp(time_base: u8, value: u64) -> Result<(&'static str, String), ()> {
    match time_base {
        0 => Ok(("", String::new())),
        1 => {
            let (yr, mo, dy, hh, mm, ss) = unix_secs_to_ymd_hms(value / 1_000);
            let ms = value % 1_000;
            Ok((
                "utc_ms",
                format!("{yr:04}-{mo:02}-{dy:02}T{hh:02}:{mm:02}:{ss:02}.{ms:03}Z"),
            ))
        }
        2 => Ok(("boot_ms", value.to_string())),
        3 => {
            let (yr, mo, dy, hh, mm, ss) = unix_secs_to_ymd_hms(value / 1_000_000);
            let us = value % 1_000_000;
            Ok((
                "utc_us",
                format!("{yr:04}-{mo:02}-{dy:02}T{hh:02}:{mm:02}:{ss:02}.{us:06}Z"),
            ))
        }
        4 => Ok(("boot_us", value.to_string())),
        _ => Err(()),
    }
}

struct ResolvedType {
    id: u8,
    name: String,
    fields: Vec<YamlField>,
    wire_size: usize,
    combined_offsets: Vec<usize>,
}

struct ResolvedSchema {
    types_by_id: BTreeMap<u8, ResolvedType>,
    first_type_id: u8,
    combined_columns: Vec<String>,
}

fn resolve_schema(config: &ZinfYamlConfig) -> Result<ResolvedSchema, String> {
    if config.data_types.is_empty() {
        return Err("Invalid YAML: data_types is empty".into());
    }

    // Count field name occurrences across types to qualify colliding field names cleanly
    let mut name_counts: HashMap<&str, usize> = HashMap::new();
    for dt in &config.data_types {
        for f in &dt.fields {
            *name_counts.entry(f.name.as_str()).or_insert(0) += 1;
        }
    }

    let mut combined_columns = Vec::new();
    let mut types_by_id = BTreeMap::new();
    let mut first_type_id = 0u8;

    for (idx, dt) in config.data_types.iter().enumerate() {
        let type_id = dt.id.unwrap_or((idx + 1) as u8);
        if type_id == 0 {
            return Err(format!("Invalid YAML: data_type '{}' has id=0", dt.name));
        }
        if types_by_id.contains_key(&type_id) {
            return Err(format!("Invalid YAML: duplicate data_type id={type_id}"));
        }
        if idx == 0 {
            first_type_id = type_id;
        }

        let mut wire_size = 0usize;
        let mut combined_offsets = Vec::with_capacity(dt.fields.len());
        for f in &dt.fields {
            wire_size += field_wire_size(&f.field_type)?;
            let col_name = if name_counts.get(f.name.as_str()).copied().unwrap_or(0) > 1 {
                format!("{}.{}", dt.name, f.name)
            } else {
                f.name.clone()
            };
            combined_offsets.push(combined_columns.len());
            combined_columns.push(col_name);
        }
        if wire_size == 0 {
            return Err(format!(
                "Invalid YAML: data_type '{}' has zero wire size",
                dt.name
            ));
        }

        types_by_id.insert(
            type_id,
            ResolvedType {
                id: type_id,
                name: dt.name.clone(),
                fields: dt.fields.clone(),
                wire_size,
                combined_offsets,
            },
        );
    }

    Ok(ResolvedSchema {
        types_by_id,
        first_type_id,
        combined_columns,
    })
}

fn per_type_csv_path(base_output: &str, type_name: &str) -> String {
    let p = Path::new(base_output);
    let parent = p.parent().unwrap_or_else(|| Path::new(""));
    let stem = p
        .file_stem()
        .and_then(|s| s.to_str())
        .filter(|s| !s.is_empty())
        .unwrap_or("zinf_data");
    let filename = format!("{stem}_{type_name}.csv");
    if parent.as_os_str().is_empty() {
        filename
    } else {
        parent.join(filename).to_string_lossy().into_owned()
    }
}

// ---------------------------------------------------------------------------
// Tauri commands
// ---------------------------------------------------------------------------

#[tauri::command]
pub fn get_config(yaml_text: String) -> Result<ZinfYamlConfig, String> {
    parse_zinf_config(&yaml_text)
}

#[tauri::command]
pub fn serialize_config(config: ZinfYamlConfig) -> Result<String, String> {
    let root = ZinfYamlRoot { zinf: config };
    serde_yaml::to_string(&root).map_err(|e| format!("YAML serialization error: {e}"))
}

/// Read first 1000 rows of a ZINF-exported CSV (supports both legacy and v5 mixed CSV headers).
#[tauri::command]
pub fn preview_csv(path: String) -> Result<(Vec<String>, Vec<SectorRow>), String> {
    let file = fs::File::open(&path).map_err(|e| format!("Cannot open CSV: {e}"))?;
    let reader = std::io::BufReader::new(file);
    let mut lines = reader.lines();

    let header_line = lines
        .next()
        .ok_or("CSV is empty")?
        .map_err(|e| e.to_string())?;
    let cols: Vec<&str> = header_line.split(',').collect();

    let is_v5_combined = cols.len() >= 7
        && cols[0] == "seq"
        && cols[1] == "sector"
        && cols[2] == "index"
        && cols[3] == "boot_session"
        && cols[4] == "record_type";
    let is_v5_per_type = cols.len() >= 6
        && cols[0] == "seq"
        && cols[1] == "sector"
        && cols[2] == "index"
        && cols[3] == "boot_session"
        && cols[4] == "time_base";

    let headers: Vec<String> = if is_v5_combined {
        cols.iter().skip(7).map(|s| (*s).to_string()).collect()
    } else if is_v5_per_type {
        cols.iter().skip(6).map(|s| (*s).to_string()).collect()
    } else {
        cols.iter().skip(2).map(|s| (*s).to_string()).collect()
    };

    let mut rows = Vec::with_capacity(1000);
    for (row_idx, line_res) in lines.take(1000).enumerate() {
        let line = line_res.map_err(|e| e.to_string())?;
        let parts: Vec<&str> = line.split(',').collect();
        if is_v5_combined && parts.len() >= 7 {
            rows.push(SectorRow {
                seq: parts[0].parse().unwrap_or(row_idx as u64),
                sector: parts[1].parse().unwrap_or(0),
                index: parts[2].parse().unwrap_or(0),
                boot_session: parts[3].parse().ok(),
                record_type: parts[4].to_string(),
                time_base: parts[5].to_string(),
                timestamp: parts[6].to_string(),
                values: parts.iter().skip(7).map(|s| s.trim().to_string()).collect(),
            });
        } else if is_v5_per_type && parts.len() >= 6 {
            rows.push(SectorRow {
                seq: parts[0].parse().unwrap_or(row_idx as u64),
                sector: parts[1].parse().unwrap_or(0),
                index: parts[2].parse().unwrap_or(0),
                boot_session: parts[3].parse().ok(),
                record_type: String::new(),
                time_base: parts[4].to_string(),
                timestamp: parts[5].to_string(),
                values: parts.iter().skip(6).map(|s| s.trim().to_string()).collect(),
            });
        } else if parts.len() >= 2 {
            rows.push(SectorRow {
                seq: row_idx as u64,
                sector: parts[0].parse().unwrap_or(0),
                index: parts[1].parse().unwrap_or(0),
                boot_session: None,
                record_type: String::new(),
                time_base: String::new(),
                timestamp: String::new(),
                values: parts.iter().skip(2).map(|s| s.trim().to_string()).collect(),
            });
        }
    }

    Ok((headers, rows))
}

#[tauri::command]
pub fn scan_devices() -> Vec<DeviceInfo> {
    hw_scan()
}

#[derive(Debug, Serialize)]
pub struct ScrubResult {
    pub checked: u32,
    pub healthy: u32,
    pub repaired: u32,
    pub unrecoverable: u32,
    pub repair_failed: u32,
}

#[tauri::command]
pub fn verify_integrity(device_path: String) -> Result<ScrubResult, String> {
    let open_path = openable_path(&device_path);
    let c_path = CString::new(open_path.as_str()).map_err(|e| e.to_string())?;
    let _guard = ZINF_LOCK.lock().map_err(|e| e.to_string())?;

    unsafe {
        let (ctx, _) = open_zinf_readonly(&c_path, None)?;
        let mut last: u64 = 0;
        if zinf_ffi::get_last_sector(ctx, &mut last) != STORAGE_OK {
            return Err("Cannot read the end-of-log sector".into());
        }
        let first = zinf_ffi::zinf_studio_first_data_sector();
        if last < first {
            return Ok(ScrubResult {
                checked: 0,
                healthy: 0,
                repaired: 0,
                unrecoverable: 0,
                repair_failed: 0,
            });
        }
        let mut report = ScrubReport::default();
        zinf_ffi::zinf_scrub(ctx, first, last, &mut report);
        Ok(ScrubResult {
            checked: report.checked,
            healthy: report.healthy,
            repaired: report.repaired,
            unrecoverable: report.unrecoverable,
            repair_failed: report.repair_failed,
        })
    }
}

#[derive(Clone, Serialize)]
pub struct ExtractProgress {
    pub current: u64,
    pub total: u64,
}

/// One decoded measurement row (supports mixed record types, optional timestamps, boot sessions)
#[derive(Clone, Debug, Serialize)]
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

#[derive(Debug, Serialize)]
pub struct Extraction {
    pub rows: Vec<SectorRow>,
    pub columns: Vec<String>,
    pub output_files: Vec<String>,
    pub format_version: u16,
    pub legacy: bool,
    pub gaps: Vec<(u64, u64)>,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExportLayout {
    Combined,
    PerType,
}

impl ExportLayout {
    pub fn parse(s: Option<&str>) -> Result<Self, String> {
        match s.unwrap_or("combined") {
            "combined" => Ok(Self::Combined),
            "per_type" => Ok(Self::PerType),
            other => Err(format!(
                "Unknown export layout '{other}' (expected 'combined' or 'per_type')"
            )),
        }
    }
}

#[tauri::command]
pub async fn extract_data(
    app: AppHandle,
    device_path: String,
    output_csv: String,
    yaml_text: String,
    layout: Option<String>,
) -> Result<Extraction, String> {
    let parsed_layout = ExportLayout::parse(layout.as_deref())?;
    export_measurements(device_path, output_csv, yaml_text, parsed_layout, |progress| {
        let _ = app.emit("extract-progress", progress);
    })
}

struct DecodedRecord {
    seq: u64,
    sector: u64,
    index: usize,
    boot_session: Option<u32>,
    type_id: u8,
    time_base: &'static str,
    timestamp: String,
    type_values: Vec<String>,
}

pub fn export_measurements(
    device_path: String,
    output_csv: String,
    yaml_text: String,
    layout: ExportLayout,
    progress: impl Fn(ExtractProgress),
) -> Result<Extraction, String> {
    let config = parse_zinf_config(&yaml_text)?;
    let schema = resolve_schema(&config)?;

    let open_path = openable_path(&device_path);
    let c_path = CString::new(open_path.as_str()).map_err(|e| e.to_string())?;
    let sector_size = config.sector_size as usize;
    let payload_size = unsafe { zinf_ffi::zinf_studio_payload_size() };
    if sector_size != payload_size + config.header_size as usize + 4 {
        return Err("YAML sector geometry differs from the compiled storage driver".into());
    }

    let _guard = ZINF_LOCK.lock().map_err(|e| e.to_string())?;
    let (last_sector, first_sector, format_version) = unsafe {
        let (ctx, ver) = open_zinf_readonly(&c_path, Some(&config))?;
        let mut ls: u64 = 0;
        if zinf_ffi::get_last_sector(ctx, &mut ls) != STORAGE_OK {
            return Err("Cannot read the end-of-log sector".into());
        }
        let first = zinf_ffi::zinf_studio_first_data_sector();
        (ls, first, ver)
    };

    let mut output_files: Vec<String> = Vec::new();
    let mut combined_file: Option<fs::File> = None;
    let mut per_type_files: BTreeMap<u8, fs::File> = BTreeMap::new();

    if !output_csv.is_empty() && layout == ExportLayout::Combined {
        let mut f =
            fs::File::create(&output_csv).map_err(|e| format!("Cannot create CSV: {e}"))?;
        let hdr = format!(
            "seq,sector,index,boot_session,record_type,time_base,timestamp,{}\n",
            schema.combined_columns.join(",")
        );
        f.write_all(hdr.as_bytes())
            .map_err(|e| format!("Write error: {e}"))?;
        output_files.push(output_csv.clone());
        combined_file = Some(f);
    }

    let mut rows: Vec<SectorRow> = Vec::with_capacity(1000);
    let mut payload = vec![0u8; payload_size];
    let mut legacy = format_version == 4;
    let mut gaps: Vec<(u64, u64)> = Vec::new();
    let mut synthetic_seq: u64 = 0;

    if last_sector >= first_sector {
        let first_dt = &schema.types_by_id[&schema.first_type_id];
        let records_per_legacy_sector = payload_size / first_dt.wire_size;

        for sector in first_sector..=last_sector {
            let mut header = 0u8;
            let rc = unsafe {
                zinf_ffi::raid_read_with_header(
                    zinf_ffi::zinf_ctx,
                    sector,
                    payload.as_mut_ptr(),
                    &mut header,
                )
            };

            let mut decoded: Option<Vec<DecodedRecord>> = None;
            if rc == STORAGE_OK {
                if header == 0x82 {
                    decoded = decode_typed_sector(sector, &payload, &schema);
                    if let Some(ref recs) = decoded {
                        if let Some(last_rec) = recs.last() {
                            synthetic_seq = last_rec.seq + 1;
                        }
                    }
                } else if header == 0x81 {
                    let count =
                        u16::from_le_bytes([payload[payload_size - 2], payload[payload_size - 1]])
                            as usize;
                    if count > 0 && count <= (payload_size - 2) / first_dt.wire_size {
                        let mut recs = Vec::with_capacity(count);
                        for i in 0..count {
                            let off = i * first_dt.wire_size;
                            let chunk = &payload[off..off + first_dt.wire_size];
                            let mut foff = 0usize;
                            let vals = first_dt
                                .fields
                                .iter()
                                .map(|f| format_field_value(chunk, &mut foff, &f.field_type))
                                .collect();
                            recs.push(DecodedRecord {
                                seq: synthetic_seq,
                                sector,
                                index: i,
                                boot_session: None,
                                type_id: first_dt.id,
                                time_base: "",
                                timestamp: String::new(),
                                type_values: vals,
                            });
                            synthetic_seq += 1;
                        }
                        decoded = Some(recs);
                    }
                } else {
                    legacy = true;
                    let mut recs = Vec::new();
                    for i in 0..records_per_legacy_sector {
                        let off = i * first_dt.wire_size;
                        let chunk = &payload[off..off + first_dt.wire_size];
                        if chunk.iter().all(|&b| b == 0) {
                            continue;
                        }
                        let mut foff = 0usize;
                        let vals = first_dt
                            .fields
                            .iter()
                            .map(|f| format_field_value(chunk, &mut foff, &f.field_type))
                            .collect();
                        recs.push(DecodedRecord {
                            seq: synthetic_seq,
                            sector,
                            index: i,
                            boot_session: None,
                            type_id: first_dt.id,
                            time_base: "",
                            timestamp: String::new(),
                            type_values: vals,
                        });
                        synthetic_seq += 1;
                    }
                    decoded = Some(recs);
                }
            }

            let Some(recs) = decoded else {
                match gaps.last_mut() {
                    Some((_, end)) if end.checked_add(1) == Some(sector) => *end = sector,
                    _ => gaps.push((sector, sector)),
                }
                if sector % 100 == 0 || sector == last_sector {
                    progress(ExtractProgress {
                        current: sector,
                        total: last_sector,
                    });
                }
                continue;
            };

            for rec in recs {
                let dt = &schema.types_by_id[&rec.type_id];
                let sess_str = rec
                    .boot_session
                    .map(|s| s.to_string())
                    .unwrap_or_default();

                // Build combined column vector (empty strings for inapplicable fields)
                let mut combined_vals = vec![String::new(); schema.combined_columns.len()];
                for (val, &col_idx) in rec.type_values.iter().zip(dt.combined_offsets.iter()) {
                    combined_vals[col_idx] = val.clone();
                }

                if !output_csv.is_empty() {
                    match layout {
                        ExportLayout::Combined => {
                            if let Some(f) = combined_file.as_mut() {
                                let line = format!(
                                    "{},{},{},{},{},{},{},{}\n",
                                    rec.seq,
                                    rec.sector,
                                    rec.index,
                                    sess_str,
                                    dt.name,
                                    rec.time_base,
                                    rec.timestamp,
                                    combined_vals.join(",")
                                );
                                f.write_all(line.as_bytes())
                                    .map_err(|e| format!("Write error: {e}"))?;
                            }
                        }
                        ExportLayout::PerType => {
                            if !per_type_files.contains_key(&rec.type_id) {
                                let path = per_type_csv_path(&output_csv, &dt.name);
                                let mut f = fs::File::create(&path)
                                    .map_err(|e| format!("Cannot create CSV '{path}': {e}"))?;
                                let fnames: Vec<&str> =
                                    dt.fields.iter().map(|fld| fld.name.as_str()).collect();
                                let hdr = format!(
                                    "seq,sector,index,boot_session,time_base,timestamp,{}\n",
                                    fnames.join(",")
                                );
                                f.write_all(hdr.as_bytes())
                                    .map_err(|e| format!("Write error: {e}"))?;
                                output_files.push(path);
                                per_type_files.insert(rec.type_id, f);
                            }
                            if let Some(f) = per_type_files.get_mut(&rec.type_id) {
                                let line = format!(
                                    "{},{},{},{},{},{},{}\n",
                                    rec.seq,
                                    rec.sector,
                                    rec.index,
                                    sess_str,
                                    rec.time_base,
                                    rec.timestamp,
                                    rec.type_values.join(",")
                                );
                                f.write_all(line.as_bytes())
                                    .map_err(|e| format!("Write error: {e}"))?;
                            }
                        }
                    }
                }

                if rows.len() < 1000 {
                    rows.push(SectorRow {
                        seq: rec.seq,
                        sector: rec.sector,
                        index: rec.index,
                        boot_session: rec.boot_session,
                        record_type: dt.name.clone(),
                        time_base: rec.time_base.to_string(),
                        timestamp: rec.timestamp,
                        values: combined_vals,
                    });
                }
            }

            if sector % 100 == 0 || sector == last_sector {
                progress(ExtractProgress {
                    current: sector,
                    total: last_sector,
                });
            }
        }
    }

    Ok(Extraction {
        rows,
        columns: schema.combined_columns,
        output_files,
        format_version,
        legacy,
        gaps,
    })
}

fn decode_typed_sector(
    sector: u64,
    payload: &[u8],
    schema: &ResolvedSchema,
) -> Option<Vec<DecodedRecord>> {
    if payload.len() < 16 {
        return None;
    }
    let boot_session = u32::from_le_bytes(payload[0..4].try_into().ok()?);
    let first_seq = u64::from_le_bytes(payload[4..12].try_into().ok()?);
    let record_count = u16::from_le_bytes(payload[12..14].try_into().ok()?) as usize;
    let used_bytes = u16::from_le_bytes(payload[14..16].try_into().ok()?) as usize;

    if record_count == 0 || 16 + used_bytes > payload.len() {
        return None;
    }

    let mut pos = 16usize;
    let end = 16 + used_bytes;
    let mut recs = Vec::with_capacity(record_count);

    for i in 0..record_count {
        if pos + 4 > end {
            return None;
        }
        let type_id = payload[pos];
        let flags = payload[pos + 1];
        let wire_len = u16::from_le_bytes([payload[pos + 2], payload[pos + 3]]) as usize;
        pos += 4;

        let tb_code = flags & 0x07;
        let ts_val = if tb_code != 0 {
            if pos + 8 > end {
                return None;
            }
            let v = u64::from_le_bytes(payload[pos..pos + 8].try_into().ok()?);
            pos += 8;
            v
        } else {
            0
        };
        let (time_base, timestamp) = format_timestamp(tb_code, ts_val).ok()?;

        if pos + wire_len > end {
            return None;
        }
        let chunk = &payload[pos..pos + wire_len];
        pos += wire_len;

        let dt = schema.types_by_id.get(&type_id)?;
        if dt.wire_size != wire_len {
            return None;
        }

        let mut foff = 0usize;
        let vals = dt
            .fields
            .iter()
            .map(|f| format_field_value(chunk, &mut foff, &f.field_type))
            .collect();

        recs.push(DecodedRecord {
            seq: first_seq + i as u64,
            sector,
            index: i,
            boot_session: Some(boot_session),
            type_id,
            time_base,
            timestamp,
            type_values: vals,
        });
    }

    if pos != end {
        return None;
    }
    Some(recs)
}

#[tauri::command]
pub fn load_yaml() -> Result<String, String> {
    for candidate in &["zinf.yaml", "../../zinf.yaml", "../zinf.yaml"] {
        if let Ok(text) = fs::read_to_string(candidate) {
            return Ok(text);
        }
    }
    Err("zinf.yaml not found".into())
}

#[tauri::command]
pub fn generate_config(yaml_text: String) -> Result<String, String> {
    let _ = parse_zinf_config(&yaml_text)?;
    let yaml_path = find_yaml_path()?;
    fs::write(&yaml_path, &yaml_text).map_err(|e| format!("Write error: {e}"))?;

    let gen_py = find_gen_py()?;
    let config_dir = yaml_path
        .parent()
        .ok_or("No parent dir")?
        .join("src/config/");

    let out = Command::new("python3")
        .args([
            gen_py.to_str().unwrap(),
            yaml_path.to_str().unwrap(),
            config_dir.to_str().unwrap(),
        ])
        .output()
        .map_err(|e| format!("python3 error: {e}"))?;

    if !out.status.success() {
        return Err(format!(
            "zinf_gen.py failed:\n{}",
            String::from_utf8_lossy(&out.stderr)
        ));
    }

    Ok("Config regenerated successfully.".into())
}

fn find_yaml_path() -> Result<std::path::PathBuf, String> {
    for candidate in &["zinf.yaml", "../../zinf.yaml", "../zinf.yaml"] {
        let p = std::path::PathBuf::from(candidate);
        if p.exists() {
            return Ok(p);
        }
    }
    Err("zinf.yaml not found".into())
}

fn find_gen_py() -> Result<std::path::PathBuf, String> {
    for candidate in &[
        "tools/zinf_gen.py",
        "../../tools/zinf_gen.py",
        "../tools/zinf_gen.py",
    ] {
        let p = std::path::PathBuf::from(candidate);
        if p.exists() {
            return Ok(p);
        }
    }
    Err("tools/zinf_gen.py not found".into())
}

#[cfg(test)]
mod export_tests {
    use super::*;
    use std::os::unix::fs::FileExt;

    #[repr(C)]
    struct ZinfTimestamp {
        time_base: u8,
        value: u64,
    }

    extern "C" {
        fn raid_sensor_values(ctx: *mut zinf_ffi::ZinfCtx, samples: *const [f32; 2], len: usize) -> u8;
        fn log_raid_u8bit_values(ctx: *mut zinf_ffi::ZinfCtx, buf: *mut u8, len: usize, header: *mut u8) -> u8;
        fn zinf_write_record(
            ctx: *mut zinf_ffi::ZinfCtx,
            type_id: u8,
            wire_data: *const u8,
            wire_len: u16,
            ts: *const ZinfTimestamp,
        ) -> u8;
    }

    #[test]
    fn counted_batches_and_skipped_sectors() {
        let dir = std::env::temp_dir().join(format!("zinf-export-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let image = dir.join("measurements.img");
        let csv = dir.join("measurements.csv");
        let disk = fs::File::create(&image).unwrap();
        // 4 metadata sectors + 3 mirrors * 100 sectors = 304 sectors
        disk.set_len(512 * 304).unwrap();
        let mut expected = Vec::new();
        {
            let _guard = ZINF_LOCK.lock().unwrap();
            let path = CString::new(image.to_str().unwrap()).unwrap();
            unsafe {
                let ctx = init_zinf_ctx(&path).unwrap();
                assert_eq!(zinf_ffi::zinf_format(ctx), STORAGE_OK);
                for len in [63, 64, 190, 1] {
                    let mut batch: Vec<_> = (0..len)
                        .map(|i| [i as f32, (expected.len() + i) as f32])
                        .collect();
                    batch[len - 1] = [0.0, 0.0];
                    assert_eq!(raid_sensor_values(ctx, batch.as_ptr(), len), STORAGE_OK);
                    expected.extend(batch);
                }
            }
        }

        let export = || {
            export_measurements(
                image.to_str().unwrap().into(),
                csv.to_str().unwrap().into(),
                include_str!("../../../zinf.yaml").into(),
                ExportLayout::Combined,
                |_| {},
            )
            .unwrap()
        };

        let complete = export();
        assert_eq!(complete.format_version, 5);
        assert!(complete.gaps.is_empty() && !complete.legacy);
        assert_eq!(complete.rows.len(), expected.len());
        let data = fs::read_to_string(&csv).unwrap();
        let values: Vec<Vec<f32>> = data
            .lines()
            .skip(1)
            .map(|row| row.split(',').skip(7).map(|v| v.parse().unwrap()).collect())
            .collect();
        assert_eq!(values, expected);

        // Corrupt all 3 mirrors of logical sector 5 (second data sector after 4 metadata sectors)
        for mirror in 0..3 {
            disk.write_all_at(&[0; 512], (5 + 100 * mirror) * 512).unwrap();
        }
        let partial = export();
        assert_eq!(partial.gaps, vec![(5, 5)]);
        assert_eq!(partial.rows.len(), expected.len() - 63);
        assert_eq!(partial.rows[63].sector, 6);

        // Append a legacy 0x01 sector and verify legacy compatibility notice
        {
            let _guard = ZINF_LOCK.lock().unwrap();
            let path = CString::new(image.to_str().unwrap()).unwrap();
            unsafe {
                let ctx = init_zinf_ctx(&path).unwrap();
                assert_eq!(zinf_ffi::zinf_open(ctx), STORAGE_OK);
                let mut legacy_buf = [0u8; 16];
                legacy_buf[..4].copy_from_slice(&12.5f32.to_le_bytes());
                assert_eq!(
                    log_raid_u8bit_values(ctx, legacy_buf.as_mut_ptr(), legacy_buf.len(), &mut 1),
                    STORAGE_OK
                );
            }
        }
        let mixed = export();
        assert!(mixed.legacy);
        assert_eq!(mixed.gaps, partial.gaps);
        assert_eq!(mixed.rows.len(), partial.rows.len() + 1);
        assert_eq!(mixed.rows.last().unwrap().values, vec!["12.5000", "0.0000"]);
        fs::remove_dir_all(dir).unwrap();
    }

    #[test]
    fn mixed_types_timestamps_sessions_and_dual_csv_layouts() {
        let dir = std::env::temp_dir().join(format!("zinf-mixed-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let image = dir.join("mixed.img");
        let combined_csv = dir.join("combined.csv");
        let per_type_base = dir.join("split.csv");
        let disk = fs::File::create(&image).unwrap();
        disk.set_len(512 * 304).unwrap();

        let schema_yaml = include_str!("../../../examples/mixed_schema.yaml");

        // Session 1: write interleaved env_t (id=1) and imu_t (id=2) with boot_ms, utc_ms, none
        {
            let _guard = ZINF_LOCK.lock().unwrap();
            let path = CString::new(image.to_str().unwrap()).unwrap();
            unsafe {
                let ctx = init_zinf_ctx(&path).unwrap();
                assert_eq!(zinf_ffi::zinf_format(ctx), STORAGE_OK);
                assert_eq!(zinf_ffi::zinf_open(ctx), STORAGE_OK);

                // Rec 0: env_t, boot_ms=100
                let mut w = [0u8; 8];
                w[0..4].copy_from_slice(&22.5f32.to_le_bytes());
                w[4..8].copy_from_slice(&55.0f32.to_le_bytes());
                let ts = ZinfTimestamp { time_base: 2, value: 100 };
                assert_eq!(zinf_write_record(ctx, 1, w.as_ptr(), 8, &ts), STORAGE_OK);

                // Rec 1: imu_t, utc_ms=1797170400123 (2026-12-13T14:00:00.123Z)
                let mut iw = [0u8; 8];
                iw[0..2].copy_from_slice(&(-15i16).to_le_bytes());
                iw[2..4].copy_from_slice(&42i16.to_le_bytes());
                iw[4..6].copy_from_slice(&981i16.to_le_bytes());
                iw[6..8].copy_from_slice(&7u16.to_le_bytes());
                let ts2 = ZinfTimestamp { time_base: 1, value: 1797170400123 };
                assert_eq!(zinf_write_record(ctx, 2, iw.as_ptr(), 8, &ts2), STORAGE_OK);

                // Rec 2: env_t all zeros, no timestamp
                let zeros = [0u8; 8];
                assert_eq!(zinf_write_record(ctx, 1, zeros.as_ptr(), 8, std::ptr::null()), STORAGE_OK);
            }
        }

        // Session 2 (reboot): open again (session=2), write boot_ms=50 and utc_us + boot_us
        {
            let _guard = ZINF_LOCK.lock().unwrap();
            let path = CString::new(image.to_str().unwrap()).unwrap();
            unsafe {
                let ctx = init_zinf_ctx(&path).unwrap();
                assert_eq!(zinf_ffi::zinf_open(ctx), STORAGE_OK);

                // Rec 3: imu_t, boot_ms=50 (session 2!)
                let mut iw = [0u8; 8];
                iw[0..2].copy_from_slice(&100i16.to_le_bytes());
                iw[2..4].copy_from_slice(&(-200i16).to_le_bytes());
                iw[4..6].copy_from_slice(&300i16.to_le_bytes());
                iw[6..8].copy_from_slice(&9u16.to_le_bytes());
                let ts = ZinfTimestamp { time_base: 2, value: 50 };
                assert_eq!(zinf_write_record(ctx, 2, iw.as_ptr(), 8, &ts), STORAGE_OK);

                // Rec 4: env_t, utc_us=1797170500123456
                let mut w = [0u8; 8];
                w[0..4].copy_from_slice(&25.75f32.to_le_bytes());
                w[4..8].copy_from_slice(&60.25f32.to_le_bytes());
                let ts_us = ZinfTimestamp { time_base: 3, value: 1797170500123456 };
                assert_eq!(zinf_write_record(ctx, 1, w.as_ptr(), 8, &ts_us), STORAGE_OK);

                // Rec 5: imu_t, boot_us=75500
                let ts_bus = ZinfTimestamp { time_base: 4, value: 75500 };
                assert_eq!(zinf_write_record(ctx, 2, iw.as_ptr(), 8, &ts_bus), STORAGE_OK);
            }
        }

        // Layout 1: combined CSV
        let comb = export_measurements(
            image.to_str().unwrap().into(),
            combined_csv.to_str().unwrap().into(),
            schema_yaml.into(),
            ExportLayout::Combined,
            |_| {},
        )
        .unwrap();
        assert_eq!(comb.rows.len(), 6);
        assert_eq!(comb.columns, vec!["temp", "humidity", "ax", "ay", "az", "status"]);
        assert!(comb.gaps.is_empty() && !comb.legacy);
        let comb_text = fs::read_to_string(&combined_csv).unwrap();
        let comb_lines: Vec<&str> = comb_text.lines().collect();
        assert_eq!(
            comb_lines[0],
            "seq,sector,index,boot_session,record_type,time_base,timestamp,temp,humidity,ax,ay,az,status"
        );
        assert_eq!(comb_lines[1], "0,4,0,1,env_t,boot_ms,100,22.5000,55.0000,,,,");
        assert_eq!(comb_lines[2], "1,5,0,1,imu_t,utc_ms,2026-12-13T14:00:00.123Z,,,-15,42,981,7");
        assert_eq!(comb_lines[3], "2,6,0,1,env_t,,,0.0000,0.0000,,,,");
        assert_eq!(comb_lines[4], "3,7,0,2,imu_t,boot_ms,50,,,100,-200,300,9");
        assert_eq!(comb_lines[5], "4,8,0,2,env_t,utc_us,2026-12-13T14:01:40.123456Z,25.7500,60.2500,,,,");
        assert_eq!(comb_lines[6], "5,9,0,2,imu_t,boot_us,75500,,,100,-200,300,9");

        // Layout 2: per-type CSVs with shared global seq
        let split = export_measurements(
            image.to_str().unwrap().into(),
            per_type_base.to_str().unwrap().into(),
            schema_yaml.into(),
            ExportLayout::PerType,
            |_| {},
        )
        .unwrap();
        assert_eq!(split.output_files.len(), 2);
        let env_csv = fs::read_to_string(dir.join("split_env_t.csv")).unwrap();
        let imu_csv = fs::read_to_string(dir.join("split_imu_t.csv")).unwrap();
        let env_lines: Vec<&str> = env_csv.lines().collect();
        let imu_lines: Vec<&str> = imu_csv.lines().collect();
        assert_eq!(env_lines[0], "seq,sector,index,boot_session,time_base,timestamp,temp,humidity");
        assert_eq!(env_lines[1], "0,4,0,1,boot_ms,100,22.5000,55.0000");
        assert_eq!(env_lines[2], "2,6,0,1,,,0.0000,0.0000");
        assert_eq!(env_lines[3], "4,8,0,2,utc_us,2026-12-13T14:01:40.123456Z,25.7500,60.2500");

        assert_eq!(imu_lines[0], "seq,sector,index,boot_session,time_base,timestamp,ax,ay,az,status");
        assert_eq!(imu_lines[1], "1,5,0,1,utc_ms,2026-12-13T14:00:00.123Z,-15,42,981,7");
        assert_eq!(imu_lines[2], "3,7,0,2,boot_ms,50,100,-200,300,9");
        assert_eq!(imu_lines[3], "5,9,0,2,boot_us,75500,100,-200,300,9");

        fs::remove_dir_all(dir).unwrap();
    }

    /// Invoked by automated Renode acceptance scripts to run the exact Studio exporter
    /// on a Renode-generated SD image in both combined and per-type CSV layouts.
    #[test]
    #[ignore]
    fn studio_export_from_env() {
        let img = std::env::var("ZINF_EXPORT_IMG").expect("ZINF_EXPORT_IMG");
        let yaml_path = std::env::var("ZINF_EXPORT_YAML").expect("ZINF_EXPORT_YAML");
        let out_dir = std::env::var("ZINF_EXPORT_OUT_DIR").expect("ZINF_EXPORT_OUT_DIR");
        let yaml_text = fs::read_to_string(&yaml_path).expect("read yaml");
        fs::create_dir_all(&out_dir).unwrap();

        let comb_path = format!("{out_dir}/combined.csv");
        let split_path = format!("{out_dir}/per_type.csv");

        let c_res = export_measurements(
            img.clone(),
            comb_path.clone(),
            yaml_text.clone(),
            ExportLayout::Combined,
            |_| {},
        )
        .expect("combined export");
        let s_res = export_measurements(
            img,
            split_path,
            yaml_text,
            ExportLayout::PerType,
            |_| {},
        )
        .expect("per_type export");

        println!(
            "STUDIO_EXPORT_OK format_v={} rows={} gaps={} legacy={} files={:?}",
            c_res.format_version,
            c_res.rows.len(),
            c_res.gaps.len(),
            c_res.legacy,
            s_res.output_files
        );
    }
}
