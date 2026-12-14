/// FFI bindings to the compiled ZINF C storage core.
use std::os::raw::c_char;
use std::sync::Mutex;

#[repr(C)]
pub struct ZinfCtx {
    _opaque: [u8; 0],
    _marker: std::marker::PhantomData<(*mut u8, std::marker::PhantomPinned)>,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct ScrubReport {
    pub checked: u32,
    pub healthy: u32,
    pub repaired: u32,
    pub unrecoverable: u32,
    pub repair_failed: u32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct ZinfTimestamp {
    pub time_base: u8,
    pub value: u64,
}

pub const STORAGE_OK: u8 = 0;
pub const ZINF_CKPT_FLAG_RING_MODE: u16 = 0x0002;
pub const ZINF_CKPT_FLAG_RING_WRAPPED: u16 = 0x0004;

/// Global lock serializing all calls into the single global `zinf_ctx` C instance.
pub static ZINF_LOCK: Mutex<()> = Mutex::new(());

#[allow(dead_code)]
extern "C" {
    pub static mut zinf_ctx: *mut ZinfCtx;

    pub fn linux_driver_set_path(path: *const c_char);
    pub fn zinf_core_use_linux_driver();
    pub fn zinf_core_fix_mirror_offset();
    pub fn zinf_core_apply_yaml_geometry(mirror_count: u8, metadata_sectors: u8);
    pub fn zinf_core_open_readonly() -> u8;
    pub fn zinf_core_close();

    pub fn zinf_core_format_version() -> u16;
    pub fn zinf_core_payload_size() -> usize;
    pub fn zinf_core_sector_size() -> u32;
    pub fn zinf_core_mirror_count() -> u8;
    pub fn zinf_core_metadata_sectors() -> u8;
    pub fn zinf_core_first_data_sector() -> u64;
    pub fn zinf_core_mirror_offset() -> u64;
    pub fn zinf_core_total_sectors() -> u64;
    pub fn zinf_core_ring_capacity() -> u64;
    pub fn zinf_core_committed_sectors(first_out: *mut u64) -> u64;
    pub fn zinf_core_next_logical_sector(lba: u64) -> u64;
    pub fn zinf_core_ckpt_flags() -> u16;
    pub fn zinf_core_ring_wraps() -> u32;
    pub fn zinf_core_tail_sector() -> u64;
    pub fn zinf_core_last_sector() -> u64;
    pub fn zinf_core_generation() -> u64;
    pub fn zinf_core_boot_session() -> u32;
    pub fn zinf_core_next_seq() -> u64;
    pub fn zinf_core_active_slot() -> u8;
    pub fn zinf_core_msg_write_pos() -> u16;
    pub fn zinf_core_msg_capacity() -> u16;
    pub fn zinf_core_scrub_volume(report: *mut ScrubReport) -> u8;

    pub fn setup_storage(ctx: *mut ZinfCtx) -> u8;
    pub fn zinf_format(ctx: *mut ZinfCtx) -> u8;
    pub fn zinf_format_ring(ctx: *mut ZinfCtx) -> u8;
    pub fn zinf_open(ctx: *mut ZinfCtx) -> u8;
    pub fn zinf_open_readonly(ctx: *mut ZinfCtx) -> u8;
    pub fn zinf_write_record(
        ctx: *mut ZinfCtx,
        type_id: u8,
        wire_data: *const u8,
        wire_len: u16,
        ts: *const ZinfTimestamp,
    ) -> u8;
    pub fn raid_read(ctx: *mut ZinfCtx, logical_sector: u64, payload: *mut u8) -> u8;
    pub fn raid_read_with_header(
        ctx: *mut ZinfCtx,
        sector: u64,
        payload: *mut u8,
        header: *mut u8,
    ) -> u8;
    pub fn get_last_sector(ctx: *mut ZinfCtx, last_sector: *mut u64) -> u8;
    pub fn zinf_scrub(
        ctx: *mut ZinfCtx,
        start: u64,
        end: u64,
        report: *mut ScrubReport,
    ) -> u8;
}
