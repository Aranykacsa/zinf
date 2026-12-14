/// Block device enumeration and raw sector I/O.
use serde::Serialize;
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};

/// ZINF metadata magic bytes (META_MAGIC_B0..B3 in config.h)
const ZINF_MAGIC: [u8; 4] = [0x5A, 0x49, 0x4E, 0x46]; // "ZINF"

#[derive(Debug, Clone, Serialize)]
pub struct DeviceInfo {
    /// Path used to open the device (always /dev/loopX or /dev/sdX …)
    pub path: String,
    /// Detected ZINF format version (bytes [4..6] of sector 0, LE)
    pub version: u16,
}

/// Walk /sys/block/ and return every block device whose sector 0 carries
/// the ZINF magic.
///
/// For loop devices the backing file (readable without root) is tried first;
/// the /dev/loopX node is used as the reported path so that C-library FFI
/// calls (which go through linux_driver) still work.
pub fn scan_zinf_devices() -> Vec<DeviceInfo> {
    let mut devices: Vec<DeviceInfo> = Vec::new();
    let mut seen: std::collections::HashSet<String> = std::collections::HashSet::new();

    let block_dir = match fs::read_dir("/sys/block") {
        Ok(d) => d,
        Err(_) => return devices,
    };

    for entry in block_dir.flatten() {
        let name = entry.file_name();
        let name_str = name.to_string_lossy().into_owned();
        let sysfs_path = entry.path(); // /sys/block/<name>
        let dev_path   = format!("/dev/{name_str}");

        if seen.contains(&dev_path) {
            continue;
        }

        let mut buf = [0u8; 1024];

        if name_str.starts_with("loop") {
            let bf_path = sysfs_path.join("loop/backing_file");
            let backing = match fs::read_to_string(&bf_path) {
                Ok(s) => s.trim().to_owned(),
                Err(_) => continue,
            };
            if backing.is_empty() {
                continue;
            }

            if read_first_sectors(&backing, &mut buf).is_err() {
                if read_first_sectors(&dev_path, &mut buf).is_err() {
                    continue;
                }
            }
        } else {
            if read_first_sectors(&dev_path, &mut buf).is_err() {
                continue;
            }
        }

        let version = if buf[0..4] == ZINF_MAGIC {
            u16::from_le_bytes([buf[4], buf[5]])
        } else if buf[512..516] == ZINF_MAGIC {
            let v = u16::from_le_bytes([buf[516], buf[517]]);
            if v >= 5 { v } else { continue; }
        } else {
            continue;
        };

        seen.insert(dev_path.clone());
        devices.push(DeviceInfo { path: dev_path, version });
    }

    devices
}

/// Read the first `buf.len()` bytes (sectors 0 and 1) from `path` starting at offset 0.
fn read_first_sectors(path: &str, buf: &mut [u8]) -> Result<(), String> {
    let mut file = File::open(path).map_err(|e| e.to_string())?;
    file.seek(SeekFrom::Start(0)).map_err(|e| e.to_string())?;
    let n = file.read(buf).map_err(|e| e.to_string())?;
    if n < 512 {
        return Err(format!("short read: {n} bytes"));
    }
    Ok(())
}

/// Return the backing file path for a loop device, or None.
/// Used by commands.rs so that `extract_data` can also open the image
/// file directly when the /dev/loopX node isn't readable.
pub fn loop_backing_file(dev_path: &str) -> Option<String> {
    // dev_path is e.g. /dev/loop0 → name is loop0
    let name = dev_path.trim_start_matches("/dev/");
    let bf = format!("/sys/block/{name}/loop/backing_file");
    let s = fs::read_to_string(&bf).ok()?;
    let trimmed = s.trim().to_owned();
    if trimmed.is_empty() { None } else { Some(trimmed) }
}
