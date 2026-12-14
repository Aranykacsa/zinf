pub mod decoder;
pub mod exporters;
pub mod ffi;
pub mod hardware;
pub mod schema;

pub use decoder::{
    export_measurements, inspect_volume, scrub_device, ExtractProgress, Extraction, ScrubResult,
    SectorRow, VolumeInfo,
};
pub use exporters::{per_type_output_path, ExportFormat, ExportLayout};
pub use hardware::{loop_backing_file, openable_path, scan_zinf_devices, DeviceInfo};
pub use schema::{
    parse_zinf_config, resolve_schema, serialize_zinf_config, YamlDataType, YamlField,
    ZinfYamlConfig, ZinfYamlRoot,
};

#[cfg(test)]
mod tests {
    use super::*;
    use parquet::arrow::arrow_reader::ParquetRecordBatchReaderBuilder;
    use std::ffi::CString;
    use std::fs::{self, File};
    use std::path::PathBuf;
    use std::time::{SystemTime, UNIX_EPOCH};

    fn unique_tmp_dir(tag: &str) -> PathBuf {
        let nanos = SystemTime::now()
            .duration_since(UNIX_EPOCH)
            .unwrap()
            .as_nanos();
        let dir = std::env::temp_dir().join(format!("zinf_core_{tag}_{nanos}"));
        fs::create_dir_all(&dir).unwrap();
        dir
    }

    #[test]
    fn ring_wrapped_mixed_types_csv_jsonl_parquet_roundtrip() {
        let dir = unique_tmp_dir("ring_all_formats");
        let img = dir.join("ring.img");
        let f = File::create(&img).unwrap();
        // 4 metadata sectors + 3 mirrors * 6 logical sectors = 22 sectors (small ring!)
        f.set_len(22 * 512).unwrap();
        drop(f);

        let yaml = r#"
zinf:
  sector_size: 512
  mirror_count: 3
  metadata_sectors: 4
  header_size: 1
  max_bad_sectors: 64
  data_types:
    - name: env_t
      id: 1
      fields:
        - { name: temp, type: float }
        - { name: pressure, type: int32_t }
    - name: imu_t
      id: 2
      fields:
        - { name: ax, type: int16_t }
        - { name: ay, type: int16_t }
        - { name: flag, type: uint8_t }
"#;

        // Write 10 sectors into a 6-sector ring -> forces 4 overwrites + wrap!
        {
            let _guard = ffi::ZINF_LOCK.lock().unwrap();
            let c_path = CString::new(img.to_str().unwrap()).unwrap();
            unsafe {
                ffi::linux_driver_set_path(c_path.as_ptr());
                ffi::zinf_core_use_linux_driver();
                let ctx = ffi::zinf_ctx;
                assert_eq!(ffi::setup_storage(ctx), ffi::STORAGE_OK);
                ffi::zinf_core_apply_yaml_geometry(3, 4);
                assert_eq!(ffi::zinf_format_ring(ctx), ffi::STORAGE_OK);

                for i in 0u32..10u32 {
                    if i % 2 == 0 {
                        let mut wire = [0u8; 8];
                        wire[0..4].copy_from_slice(&(20.0f32 + i as f32).to_le_bytes());
                        wire[4..8].copy_from_slice(&(101_000i32 + i as i32).to_le_bytes());
                        let ts = ffi::ZinfTimestamp {
                            time_base: 1, // utc_ms
                            value: 1_700_000_000_000 + (i as u64) * 1000,
                        };
                        assert_eq!(
                            ffi::zinf_write_record(ctx, 1, wire.as_ptr(), 8, &ts),
                            ffi::STORAGE_OK
                        );
                    } else {
                        let mut wire = [0u8; 5];
                        wire[0..2].copy_from_slice(&(-(i as i16) * 10).to_le_bytes());
                        wire[2..4].copy_from_slice(&((i as i16) * 5).to_le_bytes());
                        wire[4] = i as u8;
                        let ts = ffi::ZinfTimestamp {
                            time_base: 4, // boot_us
                            value: (i as u64) * 250_000,
                        };
                        assert_eq!(
                            ffi::zinf_write_record(ctx, 2, wire.as_ptr(), 5, &ts),
                            ffi::STORAGE_OK
                        );
                    }
                }
                ffi::zinf_core_close();
            }
        }

        // Inspect volume metadata
        let vol = inspect_volume(img.to_str().unwrap()).unwrap();
        assert_eq!(vol.format_version, 5);
        assert!(vol.ring_mode);
        assert!(vol.ring_wrapped);
        assert_eq!(vol.ring_wraps, 1);
        assert_eq!(vol.committed_sectors, 6);
        assert_eq!(vol.usable_sectors, 6);

        // Scrub wrapped volume
        let scrub = scrub_device(img.to_str().unwrap()).unwrap();
        assert_eq!(scrub.checked, 6);
        assert_eq!(scrub.healthy, 6);
        assert_eq!(scrub.unrecoverable, 0);

        // 1. Export Combined CSV
        let csv_out = dir.join("combined.csv");
        let csv_res = export_measurements(
            img.to_str().unwrap(),
            csv_out.to_str().unwrap(),
            yaml,
            ExportFormat::Csv,
            ExportLayout::Combined,
            500,
            |_| {},
        )
        .unwrap();
        assert_eq!(csv_res.total_records, 6);
        assert!(csv_res.gaps.is_empty());
        // Chronological order after 10 writes into 6-slot ring must be seq 4..9!
        let seqs: Vec<u64> = csv_res.rows.iter().map(|r| r.seq).collect();
        assert_eq!(seqs, vec![4, 5, 6, 7, 8, 9]);

        // 2. Export Combined JSONL & parse back
        let jsonl_out = dir.join("combined.jsonl");
        let jsonl_res = export_measurements(
            img.to_str().unwrap(),
            jsonl_out.to_str().unwrap(),
            yaml,
            ExportFormat::Jsonl,
            ExportLayout::Combined,
            500,
            |_| {},
        )
        .unwrap();
        assert_eq!(jsonl_res.output_files.len(), 1);
        let jsonl_text = fs::read_to_string(&jsonl_out).unwrap();
        let parsed_lines: Vec<serde_json::Value> = jsonl_text
            .lines()
            .map(|l| serde_json::from_str(l).unwrap())
            .collect();
        assert_eq!(parsed_lines.len(), 6);
        assert_eq!(parsed_lines[0]["seq"], 4);
        assert_eq!(parsed_lines[0]["record_type"], "env_t");
        assert_eq!(parsed_lines[0]["fields"]["pressure"], 101_004);
        assert_eq!(parsed_lines[1]["seq"], 5);
        assert_eq!(parsed_lines[1]["record_type"], "imu_t");
        assert_eq!(parsed_lines[1]["fields"]["ax"], -50);

        // 3. Export Combined Parquet & read back via official Parquet Arrow reader
        let pq_out = dir.join("combined.parquet");
        let pq_res = export_measurements(
            img.to_str().unwrap(),
            pq_out.to_str().unwrap(),
            yaml,
            ExportFormat::Parquet,
            ExportLayout::Combined,
            500,
            |_| {},
        )
        .unwrap();
        assert_eq!(pq_res.output_files.len(), 1);

        let pq_file = File::open(&pq_out).unwrap();
        let builder = ParquetRecordBatchReaderBuilder::try_new(pq_file).unwrap();
        let mut reader = builder.build().unwrap();
        let batch = reader.next().unwrap().unwrap();
        assert_eq!(batch.num_rows(), 6);
        assert_eq!(batch.num_columns(), 7 + 5); // 7 meta + 2 env_t + 3 imu_t

        // 4. Export Per-Type Parquet & verify both type files
        let pq_pt = dir.join("split.parquet");
        let pq_pt_res = export_measurements(
            img.to_str().unwrap(),
            pq_pt.to_str().unwrap(),
            yaml,
            ExportFormat::Parquet,
            ExportLayout::PerType,
            500,
            |_| {},
        )
        .unwrap();
        assert_eq!(pq_pt_res.output_files.len(), 2);
        for path in &pq_pt_res.output_files {
            let pf = File::open(path).unwrap();
            let b = ParquetRecordBatchReaderBuilder::try_new(pf).unwrap();
            let mut r = b.build().unwrap();
            let batch = r.next().unwrap().unwrap();
            assert_eq!(batch.num_rows(), 3);
        }

        let _ = fs::remove_dir_all(&dir);
    }
}
