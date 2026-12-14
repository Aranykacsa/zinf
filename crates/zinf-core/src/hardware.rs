/// Block device enumeration and loop-device backing file lookup.
use serde::{Deserialize, Serialize};
use std::collections::HashSet;
use std::fs::{self, File};
use std::io::{Read, Seek, SeekFrom};

const ZINF_MAGIC: [u8; 4] = [0x5A, 0x49, 0x4E, 0x46]; // "ZINF"

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DeviceInfo {
    /// Device path (/dev/loopX, /dev/sdX, /dev/mmcblkX, /dev/nvmeXnY, …)
    pub path: String,
    /// Detected ZINF format version (4 or 5)
    pub version: u16,
    /// True if Format v5 checkpoint indicates ring (circular overwrite) mode
    #[serde(default)]
    pub ring_mode: bool,
}

/// Walk `/sys/block/` and return every block device carrying a valid ZINF magic
/// in sector 0 (Slot A / v4) or sector 1 (Format v5 Slot B fallback).
pub fn scan_zinf_devices() -> Vec<DeviceInfo> {
    let mut devices: Vec<DeviceInfo> = Vec::new();
    let mut seen: HashSet<String> = HashSet::new();

    let block_dir = match fs::read_dir("/sys/block") {
        Ok(d) => d,
        Err(_) => return devices,
    };

    for entry in block_dir.flatten() {
        let name = entry.file_name();
        let name_str = name.to_string_lossy().into_owned();
        let sysfs_path = entry.path();
        let dev_path = format!("/dev/{name_str}");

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
            if read_first_sectors(&backing, &mut buf).is_err()
                && read_first_sectors(&dev_path, &mut buf).is_err()
            {
                continue;
            }
        } else if read_first_sectors(&dev_path, &mut buf).is_err() {
            continue;
        }

        let (version, flags) = if buf[0..4] == ZINF_MAGIC {
            let v = u16::from_le_bytes([buf[4], buf[5]]);
            let f = u16::from_le_bytes([buf[6], buf[7]]);
            (v, f)
        } else if buf[512..516] == ZINF_MAGIC {
            let v = u16::from_le_bytes([buf[516], buf[517]]);
            let f = u16::from_le_bytes([buf[518], buf[519]]);
            if v >= 5 {
                (v, f)
            } else {
                continue;
            }
        } else {
            continue;
        };

        seen.insert(dev_path.clone());
        devices.push(DeviceInfo {
            path: dev_path,
            version,
            ring_mode: version >= 5 && (flags & crate::ffi::ZINF_CKPT_FLAG_RING_MODE) != 0,
        });
    }

    devices
}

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
pub fn loop_backing_file(dev_path: &str) -> Option<String> {
    let name = dev_path.trim_start_matches("/dev/");
    let bf = format!("/sys/block/{name}/loop/backing_file");
    let s = fs::read_to_string(&bf).ok()?;
    let trimmed = s.trim().to_owned();
    if trimmed.is_empty() {
        None
    } else {
        Some(trimmed)
    }
}

pub fn openable_path(device_path: &str) -> String {
    if device_path.contains("loop") {
        loop_backing_file(device_path).unwrap_or_else(|| device_path.to_owned())
    } else {
        device_path.to_owned()
    }
}
