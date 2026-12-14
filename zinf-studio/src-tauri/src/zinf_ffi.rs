/// Hand-written FFI bindings to the ZINF C library.
/// Matches api.h, config.h, and linux_driver.h.
use std::os::raw::c_char;

/// Opaque handle — Rust never reads zinf_ctx_t fields; C owns the storage.
#[repr(C)]
pub struct ZinfCtx {
    _opaque: [u8; 0],
    _marker: std::marker::PhantomData<(*mut u8, std::marker::PhantomPinned)>,
}

/// Matches zinf_scrub_report_t in api.h
#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct ScrubReport {
    pub checked: u32,
    pub healthy: u32,
    pub repaired: u32,
    pub unrecoverable: u32,
    pub repair_failed: u32,
}

/// Return code constants (from config.h)
pub const STORAGE_OK: u8 = 0;

#[allow(dead_code)]
extern "C" {
    pub static mut zinf_ctx: *mut ZinfCtx;

    pub fn linux_driver_set_path(path: *const c_char);
    pub fn zinf_studio_use_linux_driver();
    pub fn zinf_studio_fix_mirror_offset();
    pub fn zinf_studio_apply_yaml_geometry(mirror_count: u8, metadata_sectors: u8);
    pub fn zinf_studio_open_readonly() -> u8;
    pub fn zinf_studio_format_version() -> u16;
    pub fn zinf_studio_payload_size() -> usize;
    pub fn zinf_studio_first_data_sector() -> u64;
    pub fn zinf_studio_mirror_offset() -> u64;

    pub fn setup_storage(ctx: *mut ZinfCtx) -> u8;
    pub fn init_log_sector(ctx: *mut ZinfCtx) -> u8;
    pub fn zinf_format(ctx: *mut ZinfCtx) -> u8;
    pub fn zinf_open(ctx: *mut ZinfCtx) -> u8;
    pub fn zinf_open_readonly(ctx: *mut ZinfCtx) -> u8;

    pub fn raid_read(ctx: *mut ZinfCtx, logical_sector: u64, payload: *mut u8) -> u8;
    pub fn raid_read_with_header(ctx: *mut ZinfCtx, sector: u64, payload: *mut u8, header: *mut u8) -> u8;
    pub fn get_last_sector(ctx: *mut ZinfCtx, last_sector: *mut u64) -> u8;

    pub fn zinf_scrub(
        ctx: *mut ZinfCtx,
        start: u64,
        end: u64,
        report: *mut ScrubReport,
    ) -> u8;
}
