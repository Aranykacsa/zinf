/// Thin Tauri command bridge delegating all decoding, scrubbing, and CSV/JSONL/Parquet
/// exporting to the shared `zinf-core` crate.
use std::fs;
use std::io::BufRead;
use std::process::Command;
use tauri::{AppHandle, Emitter};
pub use zinf_core::{
    parse_zinf_config, scan_zinf_devices, scrub_device, serialize_zinf_config, DeviceInfo,
    ExportFormat, ExportLayout, Extraction, ScrubResult, SectorRow, VolumeInfo, ZinfYamlConfig,
};

#[tauri::command]
pub fn get_config(yaml_text: String) -> Result<ZinfYamlConfig, String> {
    parse_zinf_config(&yaml_text)
}

#[tauri::command]
pub fn serialize_config(config: ZinfYamlConfig) -> Result<String, String> {
    serialize_zinf_config(&config)
}

#[tauri::command]
pub fn scan_devices() -> Vec<DeviceInfo> {
    scan_zinf_devices()
}

#[tauri::command]
pub fn inspect_volume(device_path: String) -> Result<VolumeInfo, String> {
    zinf_core::inspect_volume(&device_path)
}

#[tauri::command]
pub fn verify_integrity(device_path: String) -> Result<ScrubResult, String> {
    scrub_device(&device_path)
}

#[tauri::command]
pub async fn extract_data(
    app: AppHandle,
    device_path: String,
    output_csv: String,
    yaml_text: String,
    layout: Option<String>,
    format: Option<String>,
) -> Result<Extraction, String> {
    let parsed_layout = ExportLayout::parse(layout.as_deref())?;
    let parsed_format = ExportFormat::parse(format.as_deref())?;
    zinf_core::export_measurements(
        &device_path,
        &output_csv,
        &yaml_text,
        parsed_format,
        parsed_layout,
        5000,
        |progress| {
            let _ = app.emit("extract-progress", progress);
        },
    )
}

/// Read first 2000 rows of a ZINF-exported CSV (supports legacy, v5 combined, and v5 per-type).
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

    let mut rows = Vec::with_capacity(2000);
    for (row_idx, line_res) in lines.take(2000).enumerate() {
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
    use std::ffi::CString;
    use std::os::unix::fs::FileExt;
    use zinf_core::ffi::{self, ZinfTimestamp, STORAGE_OK, ZINF_LOCK};

    extern "C" {
        fn raid_sensor_values(ctx: *mut ffi::ZinfCtx, samples: *const [f32; 2], len: usize) -> u8;
        fn log_raid_u8bit_values(
            ctx: *mut ffi::ZinfCtx,
            buf: *mut u8,
            len: usize,
            header: *mut u8,
        ) -> u8;
    }

    unsafe fn init_test_ctx(path: &CString) -> *mut ffi::ZinfCtx {
        ffi::linux_driver_set_path(path.as_ptr());
        ffi::zinf_core_use_linux_driver();
        let ctx = ffi::zinf_ctx;
        assert_eq!(ffi::setup_storage(ctx), STORAGE_OK);
        ffi::zinf_core_fix_mirror_offset();
        ctx
    }

    #[test]
    fn counted_batches_and_skipped_sectors() {
        let dir = std::env::temp_dir().join(format!("zinf-export-{}", std::process::id()));
        fs::create_dir_all(&dir).unwrap();
        let image = dir.join("measurements.img");
        let csv = dir.join("measurements.csv");
        let disk = fs::File::create(&image).unwrap();
        disk.set_len(512 * 304).unwrap();
        let mut expected = Vec::new();
        {
            let _guard = ZINF_LOCK.lock().unwrap();
            let path = CString::new(image.to_str().unwrap()).unwrap();
            unsafe {
                let ctx = init_test_ctx(&path);
                assert_eq!(ffi::zinf_format(ctx), STORAGE_OK);
                for len in [63, 64, 190, 1] {
                    let mut batch: Vec<_> = (0..len)
                        .map(|i| [i as f32, (expected.len() + i) as f32])
                        .collect();
                    batch[len - 1] = [0.0, 0.0];
                    assert_eq!(raid_sensor_values(ctx, batch.as_ptr(), len), STORAGE_OK);
                    expected.extend(batch);
                }
                ffi::zinf_core_close();
            }
        }

        let export = || {
            zinf_core::export_measurements(
                image.to_str().unwrap(),
                csv.to_str().unwrap(),
                include_str!("../../../zinf.yaml"),
                ExportFormat::Csv,
                ExportLayout::Combined,
                1000,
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

        // Corrupt all 3 mirrors of logical sector 5
        for mirror in 0..3 {
            disk.write_all_at(&[0; 512], (5 + 100 * mirror) * 512)
                .unwrap();
        }
        let partial = export();
        assert_eq!(partial.gaps, vec![(5, 5)]);
        assert_eq!(partial.rows.len(), expected.len() - 63);
        assert_eq!(partial.rows[63].sector, 6);

        // Append legacy 0x01 sector
        {
            let _guard = ZINF_LOCK.lock().unwrap();
            let path = CString::new(image.to_str().unwrap()).unwrap();
            unsafe {
                let ctx = init_test_ctx(&path);
                assert_eq!(ffi::zinf_open(ctx), STORAGE_OK);
                let mut legacy_buf = [0u8; 16];
                legacy_buf[..4].copy_from_slice(&12.5f32.to_le_bytes());
                assert_eq!(
                    log_raid_u8bit_values(ctx, legacy_buf.as_mut_ptr(), legacy_buf.len(), &mut 1),
                    STORAGE_OK
                );
                ffi::zinf_core_close();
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

        // Session 1
        {
            let _guard = ZINF_LOCK.lock().unwrap();
            let path = CString::new(image.to_str().unwrap()).unwrap();
            unsafe {
                let ctx = init_test_ctx(&path);
                assert_eq!(ffi::zinf_format(ctx), STORAGE_OK);
                assert_eq!(ffi::zinf_open(ctx), STORAGE_OK);

                let mut w = [0u8; 8];
                w[0..4].copy_from_slice(&22.5f32.to_le_bytes());
                w[4..8].copy_from_slice(&55.0f32.to_le_bytes());
                let ts = ZinfTimestamp {
                    time_base: 2,
                    value: 100,
                };
                assert_eq!(ffi::zinf_write_record(ctx, 1, w.as_ptr(), 8, &ts), STORAGE_OK);

                let mut iw = [0u8; 8];
                iw[0..2].copy_from_slice(&(-15i16).to_le_bytes());
                iw[2..4].copy_from_slice(&42i16.to_le_bytes());
                iw[4..6].copy_from_slice(&981i16.to_le_bytes());
                iw[6..8].copy_from_slice(&7u16.to_le_bytes());
                let ts2 = ZinfTimestamp {
                    time_base: 1,
                    value: 1797170400123,
                };
                assert_eq!(
                    ffi::zinf_write_record(ctx, 2, iw.as_ptr(), 8, &ts2),
                    STORAGE_OK
                );

                let zeros = [0u8; 8];
                assert_eq!(
                    ffi::zinf_write_record(ctx, 1, zeros.as_ptr(), 8, std::ptr::null()),
                    STORAGE_OK
                );
                ffi::zinf_core_close();
            }
        }

        // Session 2
        {
            let _guard = ZINF_LOCK.lock().unwrap();
            let path = CString::new(image.to_str().unwrap()).unwrap();
            unsafe {
                let ctx = init_test_ctx(&path);
                assert_eq!(ffi::zinf_open(ctx), STORAGE_OK);

                let mut iw = [0u8; 8];
                iw[0..2].copy_from_slice(&100i16.to_le_bytes());
                iw[2..4].copy_from_slice(&(-200i16).to_le_bytes());
                iw[4..6].copy_from_slice(&300i16.to_le_bytes());
                iw[6..8].copy_from_slice(&9u16.to_le_bytes());
                let ts = ZinfTimestamp {
                    time_base: 2,
                    value: 50,
                };
                assert_eq!(
                    ffi::zinf_write_record(ctx, 2, iw.as_ptr(), 8, &ts),
                    STORAGE_OK
                );

                let mut w = [0u8; 8];
                w[0..4].copy_from_slice(&25.75f32.to_le_bytes());
                w[4..8].copy_from_slice(&60.25f32.to_le_bytes());
                let ts_us = ZinfTimestamp {
                    time_base: 3,
                    value: 1797170500123456,
                };
                assert_eq!(
                    ffi::zinf_write_record(ctx, 1, w.as_ptr(), 8, &ts_us),
                    STORAGE_OK
                );

                let ts_bus = ZinfTimestamp {
                    time_base: 4,
                    value: 75500,
                };
                assert_eq!(
                    ffi::zinf_write_record(ctx, 2, iw.as_ptr(), 8, &ts_bus),
                    STORAGE_OK
                );
                ffi::zinf_core_close();
            }
        }

        let comb = zinf_core::export_measurements(
            image.to_str().unwrap(),
            combined_csv.to_str().unwrap(),
            schema_yaml,
            ExportFormat::Csv,
            ExportLayout::Combined,
            1000,
            |_| {},
        )
        .unwrap();
        assert_eq!(comb.rows.len(), 6);
        assert_eq!(
            comb.columns,
            vec!["temp", "humidity", "ax", "ay", "az", "status"]
        );
        let comb_text = fs::read_to_string(&combined_csv).unwrap();
        let comb_lines: Vec<&str> = comb_text.lines().collect();
        assert_eq!(
            comb_lines[0],
            "seq,sector,index,boot_session,record_type,time_base,timestamp,temp,humidity,ax,ay,az,status"
        );
        assert_eq!(comb_lines[1], "0,4,0,1,env_t,boot_ms,100,22.5000,55.0000,,,,");
        assert_eq!(
            comb_lines[2],
            "1,5,0,1,imu_t,utc_ms,2026-12-13T14:00:00.123Z,,,-15,42,981,7"
        );
        assert_eq!(comb_lines[3], "2,6,0,1,env_t,,,0.0000,0.0000,,,,");
        assert_eq!(comb_lines[4], "3,7,0,2,imu_t,boot_ms,50,,,100,-200,300,9");
        assert_eq!(
            comb_lines[5],
            "4,8,0,2,env_t,utc_us,2026-12-13T14:01:40.123456Z,25.7500,60.2500,,,,"
        );
        assert_eq!(comb_lines[6], "5,9,0,2,imu_t,boot_us,75500,,,100,-200,300,9");

        let split = zinf_core::export_measurements(
            image.to_str().unwrap(),
            per_type_base.to_str().unwrap(),
            schema_yaml,
            ExportFormat::Csv,
            ExportLayout::PerType,
            1000,
            |_| {},
        )
        .unwrap();
        assert_eq!(split.output_files.len(), 2);
        let env_csv = fs::read_to_string(dir.join("split_env_t.csv")).unwrap();
        let imu_csv = fs::read_to_string(dir.join("split_imu_t.csv")).unwrap();
        assert_eq!(
            env_csv.lines().nth(1).unwrap(),
            "0,4,0,1,boot_ms,100,22.5000,55.0000"
        );
        assert_eq!(
            imu_csv.lines().nth(1).unwrap(),
            "1,5,0,1,utc_ms,2026-12-13T14:00:00.123Z,-15,42,981,7"
        );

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

        let c_res = zinf_core::export_measurements(
            &img,
            &comb_path,
            &yaml_text,
            ExportFormat::Csv,
            ExportLayout::Combined,
            5000,
            |_| {},
        )
        .expect("combined export");
        let s_res = zinf_core::export_measurements(
            &img,
            &split_path,
            &yaml_text,
            ExportFormat::Csv,
            ExportLayout::PerType,
            5000,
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
