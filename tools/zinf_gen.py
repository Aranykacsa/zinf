#!/usr/bin/env python3
"""
zinf_gen.py — Generate src/config/config.h and src/config/config.c from zinf.yaml

Usage:
    python3 tools/zinf_gen.py zinf.yaml src/config/

Requires: PyYAML  (pip install pyyaml)
"""

import sys
import os
import textwrap

try:
    import yaml
except ImportError:
    sys.exit("error: PyYAML is required — run: pip install pyyaml")


# ---------------------------------------------------------------------------
# Validation
# ---------------------------------------------------------------------------

FLOAT_TYPES  = {"float", "double"}
INT_TYPES    = {"uint8_t", "uint16_t", "uint32_t", "uint64_t",
                "int8_t",  "int16_t",  "int32_t",  "int64_t",
                "int", "unsigned int", "char"}
KNOWN_TYPES  = FLOAT_TYPES | INT_TYPES

WIRE_SIZES = {
    "float":        4,
    "double":       8,
    "uint8_t":      1, "int8_t":  1, "char":     1,
    "uint16_t":     2, "int16_t": 2,
    "uint32_t":     4, "int32_t": 4, "int":      4, "unsigned int": 4,
    "uint64_t":     8, "int64_t": 8,
}


def validate(cfg: dict) -> dict:
    z = cfg.get("zinf")
    if not z:
        sys.exit("error: top-level 'zinf:' key missing")

    sector_size      = int(z.get("sector_size",      512))
    mirror_count     = int(z.get("mirror_count",     2))
    header_size      = int(z.get("header_size",      1))
    metadata_sectors = int(z.get("metadata_sectors", 2))
    max_bad_sectors  = int(z.get("max_bad_sectors",  16))

    if sector_size < 64 or sector_size > 65536:
        sys.exit(f"error: sector_size={sector_size} out of range [64, 65536]")
    if sector_size & (sector_size - 1):
        sys.exit(f"error: sector_size={sector_size} must be a power of two")
    if mirror_count < 1:
        sys.exit(f"error: mirror_count must be >= 1")
    if metadata_sectors < 2:
        sys.exit(f"error: metadata_sectors must be >= 2")
    if max_bad_sectors < 1 or max_bad_sectors > 255:
        sys.exit(f"error: max_bad_sectors={max_bad_sectors} out of range [1, 255]")
    if mirror_count > 1 and mirror_count % 2 == 0:
        print(f"warning: mirror_count={mirror_count} is even — majority voting disabled; "
              "consider an odd value", file=sys.stderr)

    data_types = z.get("data_types", [])
    parsed_types = []
    used_ids = set()
    payload_size = sector_size - header_size - 4
    typed_overhead = 16 + 4 + 8  # sector hdr(16) + record hdr(4) + optional ts(8)
    for idx, dt in enumerate(data_types):
        name   = dt.get("name")
        fields = dt.get("fields", [])
        if not name:
            sys.exit("error: data_type entry missing 'name'")
        raw_id = dt.get("id", idx + 1)
        type_id = int(raw_id)
        if type_id < 1 or type_id > 255:
            sys.exit(f"error: {name} id={type_id} out of range [1, 255]")
        if type_id in used_ids:
            sys.exit(f"error: duplicate data_type id={type_id} for {name}")
        used_ids.add(type_id)
        parsed_fields = []
        wire_total = 0
        for f in fields:
            fname = f.get("name")
            ftype = f.get("type")
            if not fname or not ftype:
                sys.exit(f"error: field in {name} missing 'name' or 'type'")
            if ftype not in KNOWN_TYPES:
                sys.exit(f"error: unknown type '{ftype}' for field {name}.{fname}")
            wire_total += WIRE_SIZES[ftype]
            parsed_fields.append({"name": fname, "type": ftype})
        # Validate that the wire size fits within one typed record sector (with timestamp)
        if wire_total > payload_size - typed_overhead:
            sys.exit(f"error: {name} wire_size={wire_total} exceeds max typed record payload={payload_size - typed_overhead}")
        if wire_total == 0:
            sys.exit(f"error: {name} has no fields")
        parsed_types.append({"name": name, "id": type_id, "fields": parsed_fields,
                              "wire_size": wire_total})

    return {
        "sector_size":      sector_size,
        "mirror_count":     mirror_count,
        "header_size":      header_size,
        "metadata_sectors": metadata_sectors,
        "max_bad_sectors":  max_bad_sectors,
        "data_types":       parsed_types,
    }


# ---------------------------------------------------------------------------
# Code generation
# ---------------------------------------------------------------------------

FLOAT_PACK_TEMPLATE = """\
static inline void pack_{name}_{field}_le(uint8_t out[4], float v) {{
    uint32_t u; memcpy(&u, &v, 4);
    out[0]=(uint8_t)(u&0xFF); out[1]=(uint8_t)(u>>8&0xFF);
    out[2]=(uint8_t)(u>>16&0xFF); out[3]=(uint8_t)(u>>24&0xFF);
}}
"""

def gen_config_h(cfg: dict, out_path: str) -> None:
    sector_size      = cfg["sector_size"]
    mirror_count     = cfg["mirror_count"]
    header_size      = cfg["header_size"]
    metadata_sectors = cfg["metadata_sectors"]
    max_bad_sectors  = cfg["max_bad_sectors"]

    # Derived metadata constants
    meta_format_ver_v4  = 4
    meta_format_ver     = 5
    meta_magic_size     = 8   # 4 magic + 2 version + 2 reserved/flags
    meta_copy_slot_base = meta_magic_size                                    # = 8
    meta_copy_stride    = 10  # 8 bytes LBA + 2 bytes version (legacy v4)
    meta_copies         = 3
    meta_write_pos_off  = meta_copy_slot_base + meta_copies * meta_copy_stride   # 38
    meta_flags_off      = meta_write_pos_off + 2                                  # 40
    meta_hdr_size       = meta_flags_off + 1                                      # 41
    msg_log_cap_s0      = sector_size - meta_hdr_size
    msg_log_cap_s1      = sector_size
    msg_log_total_cap   = msg_log_cap_s0 + msg_log_cap_s1

    lines = [
        "#pragma once",
        "#include <stdint.h>",
        "#include <stddef.h>",
        "#include <stdbool.h>",
        "",
        "/* =========================",
        "   Sector geometry",
        "   ========================= */",
        f"#ifndef SECTOR_SIZE",
        f"#define SECTOR_SIZE {sector_size}u",
        "#endif",
        "",
        f"#ifndef HEADER_SIZE",
        f"#define HEADER_SIZE {header_size}u",
        "#endif",
        "",
        "/* CRC is stored in last 4 bytes of sector */",
        "#ifndef PAYLOAD_SIZE",
        f"#define PAYLOAD_SIZE (SECTOR_SIZE - HEADER_SIZE - 4u)",
        "#endif",
        "",
        "/* Default mirror count (used as fallback; overridden at runtime via zinf_ctx) */",
        "#ifndef RAID_MIRRORS",
        f"#define RAID_MIRRORS {mirror_count}u",
        "#endif",
        "",
        "/* Default reserved metadata sectors (from zinf.yaml) */",
        "#ifndef ZINF_METADATA_SECTORS",
        f"#define ZINF_METADATA_SECTORS {metadata_sectors}u",
        "#endif",
        "",
        "/* Maximum supported mirror count — raid_read() candidates[] is sized for this */",
        "#define MAX_MIRRORS 5u",
        "",
        "/* Bad-sector blacklist capacity in zinf_ctx_t (from zinf.yaml max_bad_sectors) */",
        f"#define MAX_BAD_SECTORS {max_bad_sectors}u",
        "",
        "/* =========================",
        "   Metadata sector layout",
        "   ---------------------------------",
        "   Format v5 uses two alternating physical checkpoint sectors at",
        "   log_sector+0 (Slot A) and log_sector+1 (Slot B), each CRC32-protected:",
        "     [0..3]    Magic bytes: 'Z' 'I' 'N' 'F'  (0x5A 0x49 0x4E 0x46)",
        "     [4..5]    Format version: 5 (uint16 LE)",
        "     [6..7]    Flags (uint16 LE; bit 0 = inline msg, bit 1 = ring mode, bit 2 = ring wrapped)",
        "     [8..15]   generation       (uint64 LE, monotonic, >= 1)",
        "     [16..23]  last_sector      (uint64 LE, last committed logical LBA)",
        "     [24..27]  boot_session     (uint32 LE, incremented on write session)",
        "     [28..31]  sector_size      (uint32 LE)",
        "     [32..39]  mirror_offset    (uint64 LE)",
        "     [40..47]  next_seq         (uint64 LE, next global record sequence)",
        "     [48]      mirror_count     (uint8)",
        "     [49]      metadata_sectors (uint8, >= 2)",
        "     [50..51]  msg_write_pos    (uint16 LE)",
        "     [52..55]  ring_wraps       (uint32 LE, 0 in linear mode)",
        "     [56..63]  tail_sector      (uint64 LE, oldest valid logical LBA when wrapped, else 0)",
        "     [64..S-5] inline message log (when metadata_sectors == 2)",
        "     [S-4..S-1] CRC32 over [0..S-5] (uint32 LE)",
        "   When metadata_sectors > 2, sectors [log_sector+2 .. log_sector+metadata_sectors-1]",
        "   store the dedicated message log.",
        "   Legacy Format v4 constants are retained for backwards-compatible reading.",
        "   ========================= */",
        f"#define META_MAGIC_B0             0x5Au  /* 'Z' */",
        f"#define META_MAGIC_B1             0x49u  /* 'I' */",
        f"#define META_MAGIC_B2             0x4Eu  /* 'N' */",
        f"#define META_MAGIC_B3             0x46u  /* 'F' */",
        f"#define META_FORMAT_VER_V4        {meta_format_ver_v4}u",
        f"#define META_FORMAT_VER           {meta_format_ver}u",
        f"#define META_MAGIC_SIZE           {meta_magic_size}u     /* 4 magic + 2 version + 2 reserved/flags */",
        "",
        "/* Format v5 checkpoint field offsets */",
        "#define ZINF_CKPT_SLOTS            2u",
        "#define ZINF_CKPT_HDR_SIZE         64u",
        "#define ZINF_CKPT_INLINE_MSG_CAP   (SECTOR_SIZE - ZINF_CKPT_HDR_SIZE - 4u)",
        "#define ZINF_CKPT_FLAG_MSG_INLINE  0x0001u",
        "#define ZINF_CKPT_FLAG_RING_MODE   0x0002u",
        "#define ZINF_CKPT_FLAG_RING_WRAPPED 0x0004u",
        "#define ZINF_FMT_LINEAR            0x0000u",
        "#define ZINF_FMT_RING              ZINF_CKPT_FLAG_RING_MODE",
        "#define ZINF_CKPT_OFF_MAGIC        0u",
        "#define ZINF_CKPT_OFF_VERSION      4u",
        "#define ZINF_CKPT_OFF_FLAGS        6u",
        "#define ZINF_CKPT_OFF_GENERATION   8u",
        "#define ZINF_CKPT_OFF_LAST_SECT    16u",
        "#define ZINF_CKPT_OFF_BOOT_SESS    24u",
        "#define ZINF_CKPT_OFF_SECTOR_SZ    28u",
        "#define ZINF_CKPT_OFF_MIRROR_OFF   32u",
        "#define ZINF_CKPT_OFF_NEXT_SEQ     40u",
        "#define ZINF_CKPT_OFF_MIRROR_CNT   48u",
        "#define ZINF_CKPT_OFF_META_SECTS   49u",
        "#define ZINF_CKPT_OFF_MSG_POS      50u",
        "#define ZINF_CKPT_OFF_RING_WRAPS   52u",
        "#define ZINF_CKPT_OFF_TAIL_SECT    56u",
        "#define ZINF_CKPT_OFF_MSG_INLINE   64u",
        "",
        "/* Data sector header bytes */",
        "#define ZINF_HDR_LEGACY_SENSOR    0x01u",
        "#define ZINF_HDR_COUNTED_SENSOR   0x81u",
        "#define ZINF_HDR_TYPED_RECORDS    0x82u",
        "",
        "/* Typed framed record stream sector (0x82) constants */",
        "#define ZINF_TYPED_SECT_HDR_SIZE  16u",
        "#define ZINF_TYPED_REC_HDR_SIZE   4u",
        "#define ZINF_TYPED_TS_SIZE        8u",
        "#define ZINF_TYPED_MAX_WIRE_SIZE  (PAYLOAD_SIZE - ZINF_TYPED_SECT_HDR_SIZE - ZINF_TYPED_REC_HDR_SIZE - ZINF_TYPED_TS_SIZE)",
        "",
        "/* Optional sample timestamp time bases (stored in record flags bits [2:0]) */",
        "#define ZINF_TIME_NONE            0u  /* No timestamp present (0 bytes) */",
        "#define ZINF_TIME_UTC_MS          1u  /* UTC milliseconds since Unix epoch (uint64 LE) */",
        "#define ZINF_TIME_BOOT_MS         2u  /* Elapsed milliseconds since boot (uint64 LE) */",
        "#define ZINF_TIME_UTC_US          3u  /* UTC microseconds since Unix epoch (uint64 LE) */",
        "#define ZINF_TIME_BOOT_US         4u  /* Elapsed microseconds since boot (uint64 LE) */",
        "#define ZINF_TIME_MASK            0x07u",
        "",
        "/* Legacy Format v4 header offsets & message log constants */",
        f"#define META_COPY_SLOT_BASE       META_MAGIC_SIZE                            /* = {meta_copy_slot_base}  */",
        f"#define META_COPY_STRIDE          {meta_copy_stride}u                                        /* bytes per copy slot */",
        f"#define META_COPIES               {meta_copies}u                                        /* redundant copies    */",
        f"#define META_WRITE_POS_OFF        (META_COPY_SLOT_BASE + META_COPIES * META_COPY_STRIDE) /* = {meta_write_pos_off} */",
        f"#define META_FLAGS_OFF            (META_WRITE_POS_OFF + 2u)                              /* = {meta_flags_off} */",
        f"#define META_HDR_SIZE             (META_FLAGS_OFF + 1u)                                  /* = {meta_hdr_size} */",
        "",
        "/* Legacy v4 message log capacity */",
        f"#define MSG_LOG_CAP_S0            (SECTOR_SIZE - META_HDR_SIZE)           /* {msg_log_cap_s0} bytes  */",
        f"#define MSG_LOG_CAP_S1            SECTOR_SIZE                              /* {msg_log_cap_s1} bytes  */",
        f"#define MSG_LOG_TOTAL_CAP         (MSG_LOG_CAP_S0 + MSG_LOG_CAP_S1)       /* {msg_log_total_cap} bytes  */",
        "",
        "/* =========================",
        "   Storage return codes",
        "   ========================= */",
        "#define STORAGE_OK                 0u",
        "#define STORAGE_ERR_PARAM          1u",
        "#define STORAGE_ERR_DRIVER         2u",
        "#define STORAGE_ERR_LOG_FULL       3u",
        "#define STORAGE_ERR_UNRECOVERABLE  4u",
        "/* Non-fatal: write committed to >=1 mirror but fewer than mirror_count */",
        "#define STORAGE_WARN_DEGRADED      5u",
        "/* Fatal: write would exceed device capacity or cross the mirror boundary */",
        "#define STORAGE_ERR_FULL           6u",
        "/* Volume does not contain a recognizable ZINF header */",
        "#define STORAGE_ERR_INVALID_FORMAT 7u",
        "/* Recognizable ZINF volume but checkpoints/metadata are damaged */",
        "#define STORAGE_ERR_CORRUPT        8u",
        "/* Async workspace queue is full; caller retains ownership of data */",
        "#define STORAGE_ERR_QUEUE_FULL     9u",
        "/* Async logger has been closed */",
        "#define STORAGE_ERR_CLOSED        10u",
        "/* Storage context has not been opened or formatted */",
        "#define STORAGE_ERR_NOT_OPEN      11u",
        "/* Recognizable ZINF header with unsupported/legacy version for embedded open */",
        "#define STORAGE_ERR_UNSUPPORTED_VERSION 12u",
        "/* Embedded reader reached end of committed records */",
        "#define STORAGE_ERR_EOF           13u",
        "",
        "/* Driver return codes */",
        "#define DRIVER_OK        0",
        "#define DRIVER_ERR_IO    1",
        "#define DRIVER_ERR_INIT  2",
        "#define DRIVER_ERR_PARAM 3",
        "",
        "/* =========================",
        "   Data types",
        "   ========================= */",
    ]

    for dt in cfg["data_types"]:
        uname = dt["name"].upper()
        lines.append(f"#define ZINF_TYPE_{uname}_ID        {dt['id']}u")
        lines.append(f"#define ZINF_TYPE_{uname}_WIRE_SIZE {dt['wire_size']}u")
        lines.append(f"typedef struct {dt['name']} {{")
        for f in dt["fields"]:
            lines.append(f"    {f['type']} {f['name']};")
        lines.append(f"}} {dt['name']};")
        lines.append(f"size_t {dt['name']}_to_wire(uint8_t *out, const {dt['name']} *s);")
        lines.append(f"bool   {dt['name']}_from_wire(const uint8_t *in, size_t in_len, {dt['name']} *out);")
        lines.append("")

    lines += [
        "/* =========================",
        "   Runtime context",
        "   ========================= */",
        "struct driver_t;",
        "",
        "typedef struct zinf_ctx_t {",
        "    struct driver_t *driver;",
        "    uint32_t         sector_size;      /* bytes per sector (default SECTOR_SIZE) */",
        "    uint8_t          mirror_count;     /* number of RAID mirrors                 */",
        "    uint8_t          metadata_sectors; /* sectors reserved for metadata          */",
        "    uint64_t         mirror_offset;    /* sectors between mirror copies          */",
        "    uint64_t         log_sector;       /* LBA of metadata sector (default 0)     */",
        "    uint64_t         raid_offset;      /* runtime-computed mirror spacing        */",
        "    /* bad-sector blacklist — RAM only; rebuilt via zinf_scrub() at startup */",
        "    uint64_t         bad_sectors[MAX_BAD_SECTORS];",
        "    uint8_t          bad_sector_count;",
        "    /* Format v5 runtime checkpoint state */",
        "    uint16_t         format_version;   /* 5 for v5, 4 for legacy v4, 0 = unset   */",
        "    uint8_t          active_ckpt_slot; /* 0 or 1 for v5 alternating checkpoints  */",
        "    uint8_t          is_open;          /* 1 after zinf_open or zinf_format       */",
        "    uint64_t         generation;       /* monotonic v5 checkpoint generation     */",
        "    uint64_t         last_sector;      /* cached last committed logical sector   */",
        "    uint64_t         next_seq;         /* next global record sequence number     */",
        "    uint32_t         boot_session;     /* current write boot session ID          */",
        "    uint16_t         msg_write_pos;    /* cached message log write position      */",
        "    uint16_t         ckpt_flags;       /* active Format v5 checkpoint flags      */",
        "    uint32_t         ring_wraps;       /* circular overwrite wrap counter        */",
        "    uint64_t         tail_sector;      /* oldest valid LBA when ring wrapped     */",
        "} zinf_ctx_t;",
        "",
        "/* Default global instance (set by platform file) */",
        "extern zinf_ctx_t *zinf_ctx;",
        "",
        "/* Initialise *ctx from compile-time defaults.",
        "   Caller must set ctx->driver before calling this. */",
        "void zinf_ctx_init_defaults(zinf_ctx_t *ctx);",
        "",
        "/* Runtime message log capacity for the active format and metadata_sectors */",
        "static inline uint16_t zinf_msg_log_capacity(const zinf_ctx_t *ctx) {",
        "    if (!ctx) return 0u;",
        "    if (ctx->format_version == META_FORMAT_VER_V4) return (uint16_t)MSG_LOG_TOTAL_CAP;",
        "    if (ctx->metadata_sectors <= 2u) return (uint16_t)ZINF_CKPT_INLINE_MSG_CAP;",
        "    uint32_t cap = (uint32_t)(ctx->metadata_sectors - 2u) * ctx->sector_size;",
        "    return (cap > 65535u) ? 65535u : (uint16_t)cap;",
        "}",
        "",
        "/* =========================",
        "   Bad-sector blacklist helpers (static inline — available everywhere config.h is included)",
        "   ========================= */",
        "static inline bool zinf_is_bad_sector(const zinf_ctx_t *ctx, uint64_t lba) {",
        "    for (uint8_t _i = 0; _i < ctx->bad_sector_count; _i++)",
        "        if (ctx->bad_sectors[_i] == lba) return true;",
        "    return false;",
        "}",
        "",
        "static inline uint8_t zinf_mark_bad_sector(zinf_ctx_t *ctx, uint64_t lba) {",
        "    if (zinf_is_bad_sector(ctx, lba))             return STORAGE_OK;",
        "    if (ctx->bad_sector_count >= MAX_BAD_SECTORS) return STORAGE_ERR_PARAM;",
        "    ctx->bad_sectors[ctx->bad_sector_count++] = lba;",
        "    return STORAGE_OK;",
        "}",
        "",
        "static inline void zinf_clear_bad_sectors(zinf_ctx_t *ctx) {",
        "    ctx->bad_sector_count = 0u;",
        "}",
        "",
    ]

    os.makedirs(out_path, exist_ok=True)
    with open(os.path.join(out_path, "config.h"), "w") as fh:
        fh.write("\n".join(lines))

    print(f"  wrote {os.path.join(out_path, 'config.h')}")


def _emit_to_wire(dt: dict) -> list:
    """Generate a <name>_to_wire(uint8_t *out, const <name> *s) function."""
    name   = dt["name"]
    lines  = [
        f"/* Pack {name} into wire format (little-endian). */",
        f"size_t {name}_to_wire(uint8_t *out, const {name} *s) {{",
    ]
    offset = 0
    for f in dt["fields"]:
        sz    = WIRE_SIZES[f["type"]]
        fname = f["name"]
        ftype = f["type"]
        if ftype in FLOAT_TYPES:
            uint_t = f"uint{sz*8}_t"
            lines.append(f"    {{ {uint_t} _u; memcpy(&_u, &s->{fname}, {sz}); "
                         + "".join(
                             f"out[{offset+b}]=(uint8_t)((_u>>{b*8})&0xFFu); "
                             for b in range(sz)
                         ) + "}")
        else:
            lines.append(f"    {{ uint64_t _u = (uint64_t)s->{fname}; "
                         + "".join(
                             f"out[{offset+b}]=(uint8_t)((_u>>{b*8})&0xFFu); "
                             for b in range(sz)
                         ) + "}")
        offset += sz
    lines += [
        f"    return {offset}u;",
        "}",
        "",
    ]
    return lines


def _emit_from_wire(dt: dict) -> list:
    """Generate a UB-free <name>_from_wire(const uint8_t *in, size_t in_len, <name> *out) function."""
    name  = dt["name"]
    total = dt["wire_size"]
    lines = [
        f"/* Unpack {name} from little-endian wire format (strict-aliasing safe). */",
        f"bool {name}_from_wire(const uint8_t *in, size_t in_len, {name} *out) {{",
        f"    if (!in || !out || in_len < {total}u) return false;",
    ]
    offset = 0
    for f in dt["fields"]:
        sz    = WIRE_SIZES[f["type"]]
        fname = f["name"]
        uint_t = f"uint{sz*8}_t"
        expr = " | ".join(
            f"(({uint_t})in[{offset+b}] << {b*8})" if b > 0 else f"({uint_t})in[{offset}]"
            for b in range(sz)
        )
        lines.append(f"    {{ {uint_t} _u = ({uint_t})({expr}); memcpy(&out->{fname}, &_u, {sz}); }}")
        offset += sz
    lines += [
        "    return true;",
        "}",
        "",
    ]
    return lines


def gen_config_c(cfg: dict, out_path: str) -> None:
    metadata_sectors = cfg["metadata_sectors"]
    data_types       = cfg["data_types"]

    lines = [
        '#include "config.h"',
        '#include <string.h>',
        "",
        "/* zinf_ctx is defined in the platform file.",
        "   This translation unit only provides the initialiser helper. */",
        "",
        "void zinf_ctx_init_defaults(zinf_ctx_t *ctx) {",
        "    ctx->sector_size      = SECTOR_SIZE;",
        "    ctx->mirror_count     = (uint8_t)RAID_MIRRORS;",
        "    if (ctx->mirror_count > MAX_MIRRORS) ctx->mirror_count = (uint8_t)MAX_MIRRORS;",
        f"    ctx->metadata_sectors = {metadata_sectors}u;",
        "    ctx->log_sector       = 0u;",
        "    if (ctx->raid_offset == 0u) ctx->raid_offset = 30u;",
        "    ctx->mirror_offset    = ctx->raid_offset;",
        "    ctx->bad_sector_count = 0u;",
        "    ctx->format_version   = 0u;",
        "    ctx->active_ckpt_slot = 0u;",
        "    ctx->is_open          = 0u;",
        "    ctx->generation       = 0u;",
        "    ctx->last_sector      = 0u;",
        "    ctx->next_seq         = 0u;",
        "    ctx->boot_session     = 0u;",
        "    ctx->msg_write_pos    = 0u;",
        "    ctx->ckpt_flags       = 0u;",
        "    ctx->ring_wraps       = 0u;",
        "    ctx->tail_sector      = 0u;",
        "}",
        "",
    ]

    # Generate serialization and deserialization helpers for each data_type
    for dt in data_types:
        lines += _emit_to_wire(dt)
        lines += _emit_from_wire(dt)

    os.makedirs(out_path, exist_ok=True)
    with open(os.path.join(out_path, "config.c"), "w") as fh:
        fh.write("\n".join(lines))

    print(f"  wrote {os.path.join(out_path, 'config.c')}")


# ---------------------------------------------------------------------------
# Entry point
# ---------------------------------------------------------------------------

def main() -> None:
    if len(sys.argv) < 3:
        sys.exit(f"usage: {sys.argv[0]} <zinf.yaml> <out_dir/>")

    yaml_path = sys.argv[1]
    out_dir   = sys.argv[2]

    with open(yaml_path) as fh:
        raw = yaml.safe_load(fh)

    cfg = validate(raw)

    print(f"zinf_gen: generating from {yaml_path}")
    gen_config_h(cfg, out_dir)
    gen_config_c(cfg, out_dir)
    print("zinf_gen: done")


if __name__ == "__main__":
    main()
