/// Exporters for Combined / Per-Type CSV, JSONL, and Apache Parquet.
use crate::decoder::DecodedRecord;
use crate::schema::{FieldKind, FieldValue, ResolvedSchema};
use arrow_array::{
    ArrayRef, Float32Array, Float64Array, Int64Array, RecordBatch, StringArray, UInt32Array,
    UInt64Array,
};
use arrow_schema::{DataType, Field, Schema};
use parquet::arrow::ArrowWriter;
use parquet::basic::Compression;
use parquet::file::properties::WriterProperties;
use std::collections::BTreeMap;
use std::fs::{self, File};
use std::io::Write as IoWrite;
use std::path::Path;
use std::sync::Arc;

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum ExportFormat {
    Csv,
    Jsonl,
    Parquet,
}

impl ExportFormat {
    pub fn parse(s: Option<&str>) -> Result<Self, String> {
        match s.unwrap_or("csv").to_ascii_lowercase().as_str() {
            "csv" => Ok(Self::Csv),
            "jsonl" | "ndjson" | "json" => Ok(Self::Jsonl),
            "parquet" | "pq" => Ok(Self::Parquet),
            other => Err(format!(
                "Unknown export format '{other}' (expected 'csv', 'jsonl', or 'parquet')"
            )),
        }
    }

    pub fn extension(self) -> &'static str {
        match self {
            Self::Csv => "csv",
            Self::Jsonl => "jsonl",
            Self::Parquet => "parquet",
        }
    }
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

pub fn per_type_output_path(base_output: &str, type_name: &str, ext: &str) -> String {
    let p = Path::new(base_output);
    let parent = p.parent().unwrap_or_else(|| Path::new(""));
    let stem = p
        .file_stem()
        .and_then(|s| s.to_str())
        .filter(|s| !s.is_empty())
        .unwrap_or("zinf_data");
    let filename = format!("{stem}_{type_name}.{ext}");
    if parent.as_os_str().is_empty() {
        filename
    } else {
        parent.join(filename).to_string_lossy().into_owned()
    }
}

fn ensure_parent_dir(path: &str) -> Result<(), String> {
    if let Some(parent) = Path::new(path).parent() {
        if !parent.as_os_str().is_empty() {
            fs::create_dir_all(parent)
                .map_err(|e| format!("Cannot create directory '{}': {e}", parent.display()))?;
        }
    }
    Ok(())
}

// ---------------------------------------------------------------------------
// CSV writers (Combined & Per-Type)
// ---------------------------------------------------------------------------

pub fn write_csv(
    output_path: &str,
    layout: ExportLayout,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    match layout {
        ExportLayout::Combined => write_csv_combined(output_path, schema, records),
        ExportLayout::PerType => write_csv_per_type(output_path, schema, records),
    }
}

fn write_csv_combined(
    output_path: &str,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    ensure_parent_dir(output_path)?;
    let mut f = File::create(output_path).map_err(|e| format!("Cannot create CSV: {e}"))?;
    let mut header = String::from("seq,sector,index,boot_session,record_type,time_base,timestamp");
    for col in &schema.combined_columns {
        header.push(',');
        header.push_str(col);
    }
    header.push('\n');
    f.write_all(header.as_bytes()).map_err(|e| e.to_string())?;

    let mut line = String::with_capacity(256);
    for rec in records {
        let Some(rt) = schema.types_by_id.get(&rec.type_id) else {
            continue;
        };
        let mut combined_vals = vec![String::new(); schema.combined_columns.len()];
        for (i, v) in rec.values.iter().enumerate() {
            if let Some(&col_idx) = rt.combined_offsets.get(i) {
                combined_vals[col_idx] = v.map(|fv| fv.format_csv()).unwrap_or_default();
            }
        }
        line.clear();
        let sess_str = rec.boot_session.map(|s| s.to_string()).unwrap_or_default();
        line.push_str(&format!(
            "{},{},{},{},{},{},{}",
            rec.seq,
            rec.sector,
            rec.index,
            sess_str,
            rt.name,
            rec.time_base,
            rec.timestamp
        ));
        for v in &combined_vals {
            line.push(',');
            line.push_str(v);
        }
        line.push('\n');
        f.write_all(line.as_bytes()).map_err(|e| e.to_string())?;
    }
    Ok(vec![output_path.to_owned()])
}

fn write_csv_per_type(
    base_output: &str,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    let mut writers: BTreeMap<u8, (String, File)> = BTreeMap::new();
    for (&tid, rt) in &schema.types_by_id {
        let path = per_type_output_path(base_output, &rt.name, "csv");
        ensure_parent_dir(&path)?;
        let mut f = File::create(&path).map_err(|e| format!("Cannot create '{path}': {e}"))?;
        let mut header = String::from("seq,sector,index,boot_session,time_base,timestamp");
        for field in &rt.fields {
            header.push(',');
            header.push_str(&field.name);
        }
        header.push('\n');
        f.write_all(header.as_bytes()).map_err(|e| e.to_string())?;
        writers.insert(tid, (path, f));
    }

    let mut line = String::with_capacity(256);
    for rec in records {
        let Some((_, f)) = writers.get_mut(&rec.type_id) else {
            continue;
        };
        line.clear();
        let sess_str = rec.boot_session.map(|s| s.to_string()).unwrap_or_default();
        line.push_str(&format!(
            "{},{},{},{},{},{}",
            rec.seq, rec.sector, rec.index, sess_str, rec.time_base, rec.timestamp
        ));
        for v in &rec.values {
            line.push(',');
            if let Some(fv) = v {
                line.push_str(&fv.format_csv());
            }
        }
        line.push('\n');
        f.write_all(line.as_bytes()).map_err(|e| e.to_string())?;
    }

    Ok(writers.into_values().map(|(p, _)| p).collect())
}

// ---------------------------------------------------------------------------
// JSONL writers (Combined & Per-Type)
// ---------------------------------------------------------------------------

pub fn write_jsonl(
    output_path: &str,
    layout: ExportLayout,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    match layout {
        ExportLayout::Combined => write_jsonl_combined(output_path, schema, records),
        ExportLayout::PerType => write_jsonl_per_type(output_path, schema, records),
    }
}

fn record_to_json_line(
    rec: &DecodedRecord,
    rt: &crate::schema::ResolvedType,
) -> Result<String, String> {
    let mut fields = serde_json::Map::with_capacity(rt.fields.len());
    for (i, field) in rt.fields.iter().enumerate() {
        let jv = rec
            .values
            .get(i)
            .and_then(|o| *o)
            .map(|fv| fv.to_json())
            .unwrap_or(serde_json::Value::Null);
        fields.insert(field.name.clone(), jv);
    }

    let mut obj = serde_json::Map::with_capacity(8);
    obj.insert("seq".into(), serde_json::Value::from(rec.seq));
    obj.insert("sector".into(), serde_json::Value::from(rec.sector));
    obj.insert("index".into(), serde_json::Value::from(rec.index as u64));
    obj.insert(
        "boot_session".into(),
        match rec.boot_session {
            Some(s) => serde_json::Value::from(s),
            None => serde_json::Value::Null,
        },
    );
    obj.insert("record_type".into(), serde_json::Value::from(rt.name.as_str()));
    obj.insert(
        "time_base".into(),
        if rec.time_base.is_empty() {
            serde_json::Value::Null
        } else {
            serde_json::Value::from(rec.time_base)
        },
    );
    obj.insert(
        "timestamp".into(),
        if rec.timestamp.is_empty() {
            serde_json::Value::Null
        } else {
            serde_json::Value::from(rec.timestamp.as_str())
        },
    );
    obj.insert("fields".into(), serde_json::Value::Object(fields));

    serde_json::to_string(&serde_json::Value::Object(obj)).map_err(|e| e.to_string())
}

fn write_jsonl_combined(
    output_path: &str,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    ensure_parent_dir(output_path)?;
    let mut f = File::create(output_path).map_err(|e| format!("Cannot create JSONL: {e}"))?;
    for rec in records {
        let Some(rt) = schema.types_by_id.get(&rec.type_id) else {
            continue;
        };
        let mut line = record_to_json_line(rec, rt)?;
        line.push('\n');
        f.write_all(line.as_bytes()).map_err(|e| e.to_string())?;
    }
    Ok(vec![output_path.to_owned()])
}

fn write_jsonl_per_type(
    base_output: &str,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    let mut writers: BTreeMap<u8, (String, File)> = BTreeMap::new();
    for (&tid, rt) in &schema.types_by_id {
        let path = per_type_output_path(base_output, &rt.name, "jsonl");
        ensure_parent_dir(&path)?;
        let f = File::create(&path).map_err(|e| format!("Cannot create '{path}': {e}"))?;
        writers.insert(tid, (path, f));
    }

    for rec in records {
        let (Some(rt), Some((_, f))) = (
            schema.types_by_id.get(&rec.type_id),
            writers.get_mut(&rec.type_id),
        ) else {
            continue;
        };
        let mut line = record_to_json_line(rec, rt)?;
        line.push('\n');
        f.write_all(line.as_bytes()).map_err(|e| e.to_string())?;
    }

    Ok(writers.into_values().map(|(p, _)| p).collect())
}

// ---------------------------------------------------------------------------
// Apache Parquet writers (Combined & Per-Type, typed Arrow columns + Snappy)
// ---------------------------------------------------------------------------

fn arrow_data_type(kind: FieldKind) -> DataType {
    match kind {
        FieldKind::F32 => DataType::Float32,
        FieldKind::F64 => DataType::Float64,
        FieldKind::I64 => DataType::Int64,
        FieldKind::U64 => DataType::UInt64,
    }
}

fn build_typed_column(kind: FieldKind, vals: &[Option<FieldValue>]) -> ArrayRef {
    match kind {
        FieldKind::F32 => {
            let v: Vec<Option<f32>> = vals
                .iter()
                .map(|o| match o {
                    Some(FieldValue::F32(x)) => Some(*x),
                    _ => None,
                })
                .collect();
            Arc::new(Float32Array::from(v))
        }
        FieldKind::F64 => {
            let v: Vec<Option<f64>> = vals
                .iter()
                .map(|o| match o {
                    Some(FieldValue::F64(x)) => Some(*x),
                    _ => None,
                })
                .collect();
            Arc::new(Float64Array::from(v))
        }
        FieldKind::I64 => {
            let v: Vec<Option<i64>> = vals
                .iter()
                .map(|o| match o {
                    Some(FieldValue::I64(x)) => Some(*x),
                    _ => None,
                })
                .collect();
            Arc::new(Int64Array::from(v))
        }
        FieldKind::U64 => {
            let v: Vec<Option<u64>> = vals
                .iter()
                .map(|o| match o {
                    Some(FieldValue::U64(x)) => Some(*x),
                    _ => None,
                })
                .collect();
            Arc::new(UInt64Array::from(v))
        }
    }
}

fn write_parquet_batch(path: &str, batch: &RecordBatch) -> Result<(), String> {
    ensure_parent_dir(path)?;
    let file = File::create(path).map_err(|e| format!("Cannot create Parquet '{path}': {e}"))?;
    let props = WriterProperties::builder()
        .set_compression(Compression::SNAPPY)
        .build();
    let mut writer = ArrowWriter::try_new(file, batch.schema(), Some(props))
        .map_err(|e| format!("Parquet writer init error: {e}"))?;
    writer
        .write(batch)
        .map_err(|e| format!("Parquet write error: {e}"))?;
    writer
        .close()
        .map_err(|e| format!("Parquet close error: {e}"))?;
    Ok(())
}

pub fn write_parquet(
    output_path: &str,
    layout: ExportLayout,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    match layout {
        ExportLayout::Combined => write_parquet_combined(output_path, schema, records),
        ExportLayout::PerType => write_parquet_per_type(output_path, schema, records),
    }
}

fn write_parquet_combined(
    output_path: &str,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    let mut fields = vec![
        Field::new("seq", DataType::UInt64, false),
        Field::new("sector", DataType::UInt64, false),
        Field::new("index", DataType::UInt32, false),
        Field::new("boot_session", DataType::UInt32, true),
        Field::new("record_type", DataType::Utf8, false),
        Field::new("time_base", DataType::Utf8, true),
        Field::new("timestamp", DataType::Utf8, true),
    ];
    for (col_name, &kind) in schema
        .combined_columns
        .iter()
        .zip(schema.combined_kinds.iter())
    {
        fields.push(Field::new(col_name, arrow_data_type(kind), true));
    }

    let n = records.len();
    let mut seqs = Vec::with_capacity(n);
    let mut sectors = Vec::with_capacity(n);
    let mut indices = Vec::with_capacity(n);
    let mut sessions = Vec::with_capacity(n);
    let mut rec_types = Vec::with_capacity(n);
    let mut time_bases: Vec<Option<String>> = Vec::with_capacity(n);
    let mut timestamps: Vec<Option<String>> = Vec::with_capacity(n);
    let mut dyn_cols: Vec<Vec<Option<FieldValue>>> =
        vec![Vec::with_capacity(n); schema.combined_columns.len()];

    for rec in records {
        let Some(rt) = schema.types_by_id.get(&rec.type_id) else {
            continue;
        };
        seqs.push(rec.seq);
        sectors.push(rec.sector);
        indices.push(rec.index as u32);
        sessions.push(rec.boot_session);
        rec_types.push(rt.name.clone());
        time_bases.push(if rec.time_base.is_empty() {
            None
        } else {
            Some(rec.time_base.to_owned())
        });
        timestamps.push(if rec.timestamp.is_empty() {
            None
        } else {
            Some(rec.timestamp.clone())
        });

        let mut row_vals = vec![None; schema.combined_columns.len()];
        for (i, &fv) in rec.values.iter().enumerate() {
            if let Some(&col_idx) = rt.combined_offsets.get(i) {
                row_vals[col_idx] = fv;
            }
        }
        for (col_idx, v) in row_vals.into_iter().enumerate() {
            dyn_cols[col_idx].push(v);
        }
    }

    let mut arrays: Vec<ArrayRef> = vec![
        Arc::new(UInt64Array::from(seqs)),
        Arc::new(UInt64Array::from(sectors)),
        Arc::new(UInt32Array::from(indices)),
        Arc::new(UInt32Array::from(sessions)),
        Arc::new(StringArray::from(rec_types)),
        Arc::new(StringArray::from(time_bases)),
        Arc::new(StringArray::from(timestamps)),
    ];
    for (vals, &kind) in dyn_cols.iter().zip(schema.combined_kinds.iter()) {
        arrays.push(build_typed_column(kind, vals));
    }

    let arrow_schema = Arc::new(Schema::new(fields));
    let batch = RecordBatch::try_new(arrow_schema, arrays)
        .map_err(|e| format!("Arrow RecordBatch error: {e}"))?;
    write_parquet_batch(output_path, &batch)?;
    Ok(vec![output_path.to_owned()])
}

fn write_parquet_per_type(
    base_output: &str,
    schema: &ResolvedSchema,
    records: &[DecodedRecord],
) -> Result<Vec<String>, String> {
    let mut outputs = Vec::new();
    for (&tid, rt) in &schema.types_by_id {
        let path = per_type_output_path(base_output, &rt.name, "parquet");
        let type_recs: Vec<&DecodedRecord> =
            records.iter().filter(|r| r.type_id == tid).collect();

        let mut fields = vec![
            Field::new("seq", DataType::UInt64, false),
            Field::new("sector", DataType::UInt64, false),
            Field::new("index", DataType::UInt32, false),
            Field::new("boot_session", DataType::UInt32, true),
            Field::new("time_base", DataType::Utf8, true),
            Field::new("timestamp", DataType::Utf8, true),
        ];
        for (f, &kind) in rt.fields.iter().zip(rt.field_kinds.iter()) {
            fields.push(Field::new(&f.name, arrow_data_type(kind), true));
        }

        let n = type_recs.len();
        let mut seqs = Vec::with_capacity(n);
        let mut sectors = Vec::with_capacity(n);
        let mut indices = Vec::with_capacity(n);
        let mut sessions = Vec::with_capacity(n);
        let mut time_bases: Vec<Option<String>> = Vec::with_capacity(n);
        let mut timestamps: Vec<Option<String>> = Vec::with_capacity(n);
        let mut dyn_cols: Vec<Vec<Option<FieldValue>>> =
            vec![Vec::with_capacity(n); rt.fields.len()];

        for rec in &type_recs {
            seqs.push(rec.seq);
            sectors.push(rec.sector);
            indices.push(rec.index as u32);
            sessions.push(rec.boot_session);
            time_bases.push(if rec.time_base.is_empty() {
                None
            } else {
                Some(rec.time_base.to_owned())
            });
            timestamps.push(if rec.timestamp.is_empty() {
                None
            } else {
                Some(rec.timestamp.clone())
            });
            for (i, col) in dyn_cols.iter_mut().enumerate() {
                col.push(rec.values.get(i).copied().flatten());
            }
        }

        let mut arrays: Vec<ArrayRef> = vec![
            Arc::new(UInt64Array::from(seqs)),
            Arc::new(UInt64Array::from(sectors)),
            Arc::new(UInt32Array::from(indices)),
            Arc::new(UInt32Array::from(sessions)),
            Arc::new(StringArray::from(time_bases)),
            Arc::new(StringArray::from(timestamps)),
        ];
        for (vals, &kind) in dyn_cols.iter().zip(rt.field_kinds.iter()) {
            arrays.push(build_typed_column(kind, vals));
        }

        let arrow_schema = Arc::new(Schema::new(fields));
        let batch = RecordBatch::try_new(arrow_schema, arrays)
            .map_err(|e| format!("Arrow RecordBatch error: {e}"))?;
        write_parquet_batch(&path, &batch)?;
        outputs.push(path);
    }
    Ok(outputs)
}
