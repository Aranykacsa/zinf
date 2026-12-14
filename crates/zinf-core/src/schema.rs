/// YAML schema parsing, typed field decoding, and timestamp formatting.
use serde::{Deserialize, Serialize};
use std::collections::{BTreeMap, HashMap};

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
pub struct ZinfYamlRoot {
    pub zinf: ZinfYamlConfig,
}

pub fn parse_zinf_config(yaml_text: &str) -> Result<ZinfYamlConfig, String> {
    if let Ok(root) = serde_yaml::from_str::<ZinfYamlRoot>(yaml_text) {
        return Ok(root.zinf);
    }
    serde_yaml::from_str::<ZinfYamlConfig>(yaml_text)
        .map_err(|e| format!("YAML parse error: {e}"))
}

pub fn serialize_zinf_config(config: &ZinfYamlConfig) -> Result<String, String> {
    let root = ZinfYamlRoot {
        zinf: config.clone(),
    };
    serde_yaml::to_string(&root).map_err(|e| format!("YAML serialization error: {e}"))
}

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum FieldKind {
    F32,
    F64,
    I64,
    U64,
}

#[derive(Debug, Clone, Copy)]
pub enum FieldValue {
    F32(f32),
    F64(f64),
    I64(i64),
    U64(u64),
}

impl FieldValue {
    pub fn format_csv(&self) -> String {
        match *self {
            FieldValue::F32(v) => format!("{v:.4}"),
            FieldValue::F64(v) => format!("{v:.6}"),
            FieldValue::I64(v) => v.to_string(),
            FieldValue::U64(v) => v.to_string(),
        }
    }

    pub fn to_json(&self) -> serde_json::Value {
        match *self {
            FieldValue::F32(v) => serde_json::Number::from_f64(v as f64)
                .map(serde_json::Value::Number)
                .unwrap_or(serde_json::Value::Null),
            FieldValue::F64(v) => serde_json::Number::from_f64(v)
                .map(serde_json::Value::Number)
                .unwrap_or(serde_json::Value::Null),
            FieldValue::I64(v) => serde_json::Value::Number(serde_json::Number::from(v)),
            FieldValue::U64(v) => serde_json::Value::Number(serde_json::Number::from(v)),
        }
    }
}

pub fn field_wire_size(field_type: &str) -> Result<usize, String> {
    match field_type {
        "float" | "f32" | "int32_t" | "i32" | "int" | "uint32_t" | "u32" | "unsigned int" => Ok(4),
        "double" | "f64" | "int64_t" | "i64" | "uint64_t" | "u64" => Ok(8),
        "int16_t" | "i16" | "uint16_t" | "u16" => Ok(2),
        "int8_t" | "i8" | "char" | "uint8_t" | "u8" => Ok(1),
        other => Err(format!("Unsupported YAML field type '{other}'")),
    }
}

pub fn field_kind(field_type: &str) -> Result<FieldKind, String> {
    match field_type {
        "float" | "f32" => Ok(FieldKind::F32),
        "double" | "f64" => Ok(FieldKind::F64),
        "int8_t" | "i8" | "char" | "int16_t" | "i16" | "int32_t" | "i32" | "int" | "int64_t"
        | "i64" => Ok(FieldKind::I64),
        "uint8_t" | "u8" | "uint16_t" | "u16" | "uint32_t" | "u32" | "unsigned int"
        | "uint64_t" | "u64" => Ok(FieldKind::U64),
        other => Err(format!("Unsupported YAML field type '{other}'")),
    }
}

pub fn decode_field_value(
    payload: &[u8],
    offset: &mut usize,
    field_type: &str,
) -> Option<FieldValue> {
    match field_type {
        "float" | "f32" => {
            if *offset + 4 <= payload.len() {
                let b: [u8; 4] = payload[*offset..*offset + 4].try_into().unwrap();
                *offset += 4;
                Some(FieldValue::F32(f32::from_le_bytes(b)))
            } else {
                *offset += 4;
                None
            }
        }
        "double" | "f64" => {
            if *offset + 8 <= payload.len() {
                let b: [u8; 8] = payload[*offset..*offset + 8].try_into().unwrap();
                *offset += 8;
                Some(FieldValue::F64(f64::from_le_bytes(b)))
            } else {
                *offset += 8;
                None
            }
        }
        "int64_t" | "i64" => {
            if *offset + 8 <= payload.len() {
                let b: [u8; 8] = payload[*offset..*offset + 8].try_into().unwrap();
                *offset += 8;
                Some(FieldValue::I64(i64::from_le_bytes(b)))
            } else {
                *offset += 8;
                None
            }
        }
        "uint64_t" | "u64" => {
            if *offset + 8 <= payload.len() {
                let b: [u8; 8] = payload[*offset..*offset + 8].try_into().unwrap();
                *offset += 8;
                Some(FieldValue::U64(u64::from_le_bytes(b)))
            } else {
                *offset += 8;
                None
            }
        }
        "int32_t" | "i32" | "int" => {
            if *offset + 4 <= payload.len() {
                let b: [u8; 4] = payload[*offset..*offset + 4].try_into().unwrap();
                *offset += 4;
                Some(FieldValue::I64(i32::from_le_bytes(b) as i64))
            } else {
                *offset += 4;
                None
            }
        }
        "uint32_t" | "u32" | "unsigned int" => {
            if *offset + 4 <= payload.len() {
                let b: [u8; 4] = payload[*offset..*offset + 4].try_into().unwrap();
                *offset += 4;
                Some(FieldValue::U64(u32::from_le_bytes(b) as u64))
            } else {
                *offset += 4;
                None
            }
        }
        "int16_t" | "i16" => {
            if *offset + 2 <= payload.len() {
                let b: [u8; 2] = payload[*offset..*offset + 2].try_into().unwrap();
                *offset += 2;
                Some(FieldValue::I64(i16::from_le_bytes(b) as i64))
            } else {
                *offset += 2;
                None
            }
        }
        "uint16_t" | "u16" => {
            if *offset + 2 <= payload.len() {
                let b: [u8; 2] = payload[*offset..*offset + 2].try_into().unwrap();
                *offset += 2;
                Some(FieldValue::U64(u16::from_le_bytes(b) as u64))
            } else {
                *offset += 2;
                None
            }
        }
        "int8_t" | "i8" | "char" => {
            let v = if *offset < payload.len() {
                Some(FieldValue::I64((payload[*offset] as i8) as i64))
            } else {
                None
            };
            *offset += 1;
            v
        }
        _ => {
            let v = if *offset < payload.len() {
                Some(FieldValue::U64(payload[*offset] as u64))
            } else {
                None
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

pub fn format_timestamp(time_base: u8, value: u64) -> Result<(&'static str, String), ()> {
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

pub struct ResolvedType {
    pub id: u8,
    pub name: String,
    pub fields: Vec<YamlField>,
    pub field_kinds: Vec<FieldKind>,
    pub wire_size: usize,
    pub combined_offsets: Vec<usize>,
}

pub struct ResolvedSchema {
    pub types_by_id: BTreeMap<u8, ResolvedType>,
    pub first_type_id: u8,
    pub combined_columns: Vec<String>,
    pub combined_kinds: Vec<FieldKind>,
}

pub fn resolve_schema(config: &ZinfYamlConfig) -> Result<ResolvedSchema, String> {
    if config.data_types.is_empty() {
        return Err("Invalid YAML: data_types is empty".into());
    }

    let mut name_counts: HashMap<&str, usize> = HashMap::new();
    for dt in &config.data_types {
        for f in &dt.fields {
            *name_counts.entry(f.name.as_str()).or_insert(0) += 1;
        }
    }

    let mut combined_columns = Vec::new();
    let mut combined_kinds = Vec::new();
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
        let mut field_kinds = Vec::with_capacity(dt.fields.len());
        let mut combined_offsets = Vec::with_capacity(dt.fields.len());

        for f in &dt.fields {
            wire_size += field_wire_size(&f.field_type)?;
            let kind = field_kind(&f.field_type)?;
            field_kinds.push(kind);
            let col_name = if name_counts.get(f.name.as_str()).copied().unwrap_or(0) > 1 {
                format!("{}.{}", dt.name, f.name)
            } else {
                f.name.clone()
            };
            combined_offsets.push(combined_columns.len());
            combined_columns.push(col_name);
            combined_kinds.push(kind);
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
                field_kinds,
                wire_size,
                combined_offsets,
            },
        );
    }

    Ok(ResolvedSchema {
        types_by_id,
        first_type_id,
        combined_columns,
        combined_kinds,
    })
}
