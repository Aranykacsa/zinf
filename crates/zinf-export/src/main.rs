use std::env;
use std::fs;
use std::process;
use zinf_core::{
    export_measurements, inspect_volume, scan_zinf_devices, scrub_device, ExportFormat,
    ExportLayout,
};

fn print_usage() {
    eprintln!(
        "zinf-export — headless inspector, scrubber, and exporter for ZINF volumes\n\
         \n\
         Usage:\n\
           zinf-export scan [--json]\n\
           zinf-export info <device_or_image> [--json]\n\
           zinf-export scrub <device_or_image> [--json]\n\
           zinf-export export <device_or_image> --schema <zinf.yaml> --out <path>\n\
                              [--format csv|jsonl|parquet] [--layout combined|per_type]\n"
    );
}

fn cmd_scan(args: &[String]) -> i32 {
    let as_json = args.iter().any(|a| a == "--json");
    let devices = scan_zinf_devices();
    if as_json {
        println!("{}", serde_json::to_string_pretty(&devices).unwrap());
    } else if devices.is_empty() {
        println!("No ZINF block devices found.");
    } else {
        for d in devices {
            let mode = if d.ring_mode { "ring" } else { "linear" };
            println!("{}  v{}  ({})", d.path, d.version, mode);
        }
    }
    0
}

fn cmd_info(args: &[String]) -> i32 {
    let mut path: Option<&str> = None;
    let mut as_json = false;
    for a in args {
        if a == "--json" {
            as_json = true;
        } else if !a.starts_with('-') && path.is_none() {
            path = Some(a.as_str());
        }
    }
    let Some(dev) = path else {
        eprintln!("error: missing <device_or_image>");
        print_usage();
        return 2;
    };

    match inspect_volume(dev) {
        Ok(info) => {
            if as_json {
                println!("{}", serde_json::to_string_pretty(&info).unwrap());
            } else {
                let mode = if info.ring_mode {
                    if info.ring_wrapped {
                        format!("ring (WRAPPED, wraps={}, tail={})", info.ring_wraps, info.tail_sector)
                    } else {
                        "ring (not yet wrapped)".into()
                    }
                } else {
                    "linear".into()
                };
                let pct = if info.usable_sectors > 0 {
                    100.0 * (info.committed_sectors as f64) / (info.usable_sectors as f64)
                } else {
                    0.0
                };
                println!("Device         : {dev}");
                println!("Format version : v{}", info.format_version);
                println!("Write mode     : {mode}");
                if info.format_version >= 5 {
                    let slot = if info.active_slot == 0 { 'A' } else { 'B' };
                    println!("Checkpoint     : Slot {slot} (generation={})", info.generation);
                    println!("Boot session   : {}", info.boot_session);
                    println!("Next sequence  : {}", info.next_seq);
                }
                println!("Geometry       : sector={}B meta={} mirrors={} offset={}",
                         info.sector_size, info.metadata_sectors, info.mirror_count, info.mirror_offset);
                println!("Committed      : {} / {} sectors ({pct:.1}%, first={}, last={})",
                         info.committed_sectors, info.usable_sectors,
                         info.first_committed_sector, info.last_sector);
                println!("Message log    : {} / {} bytes", info.msg_write_pos, info.msg_capacity);
            }
            0
        }
        Err(e) => {
            eprintln!("error: {e}");
            1
        }
    }
}

fn cmd_scrub(args: &[String]) -> i32 {
    let mut path: Option<&str> = None;
    let mut as_json = false;
    for a in args {
        if a == "--json" {
            as_json = true;
        } else if !a.starts_with('-') && path.is_none() {
            path = Some(a.as_str());
        }
    }
    let Some(dev) = path else {
        eprintln!("error: missing <device_or_image>");
        print_usage();
        return 2;
    };

    match scrub_device(dev) {
        Ok(r) => {
            if as_json {
                println!("{}", serde_json::to_string_pretty(&r).unwrap());
            } else {
                println!("Scrub report for {dev}:");
                println!("  Checked       : {}", r.checked);
                println!("  Healthy       : {}", r.healthy);
                println!("  Repaired      : {}", r.repaired);
                println!("  Unrecoverable : {}", r.unrecoverable);
                println!("  Repair failed : {}", r.repair_failed);
            }
            if r.unrecoverable > 0 || r.repair_failed > 0 { 2 } else { 0 }
        }
        Err(e) => {
            eprintln!("error: {e}");
            1
        }
    }
}

fn cmd_export(args: &[String]) -> i32 {
    let mut dev: Option<String> = None;
    let mut schema_path: Option<String> = None;
    let mut out_path: Option<String> = None;
    let mut format_str: Option<String> = None;
    let mut layout_str: Option<String> = None;

    let mut i = 0usize;
    while i < args.len() {
        match args[i].as_str() {
            "--schema" | "-s" if i + 1 < args.len() => {
                schema_path = Some(args[i + 1].clone());
                i += 2;
            }
            "--out" | "-o" if i + 1 < args.len() => {
                out_path = Some(args[i + 1].clone());
                i += 2;
            }
            "--format" | "-f" if i + 1 < args.len() => {
                format_str = Some(args[i + 1].clone());
                i += 2;
            }
            "--layout" | "-l" if i + 1 < args.len() => {
                layout_str = Some(args[i + 1].clone());
                i += 2;
            }
            a if !a.starts_with('-') && dev.is_none() => {
                dev = Some(a.to_owned());
                i += 1;
            }
            other => {
                eprintln!("error: unknown argument '{other}'");
                print_usage();
                return 2;
            }
        }
    }

    let (Some(dev), Some(schema_path), Some(out_path)) = (dev, schema_path, out_path) else {
        eprintln!("error: export requires <device_or_image>, --schema <zinf.yaml>, and --out <path>");
        print_usage();
        return 2;
    };

    let format = match ExportFormat::parse(format_str.as_deref()) {
        Ok(f) => f,
        Err(e) => {
            eprintln!("error: {e}");
            return 2;
        }
    };
    let layout = match ExportLayout::parse(layout_str.as_deref()) {
        Ok(l) => l,
        Err(e) => {
            eprintln!("error: {e}");
            return 2;
        }
    };

    let yaml_text = match fs::read_to_string(&schema_path) {
        Ok(s) => s,
        Err(e) => {
            eprintln!("error: cannot read schema '{schema_path}': {e}");
            return 1;
        }
    };

    match export_measurements(&dev, &out_path, &yaml_text, format, layout, 0, |_| {}) {
        Ok(ex) => {
            println!(
                "Exported {} records (v{}, {}) -> {}",
                ex.total_records,
                ex.format_version,
                format.extension(),
                ex.output_files.join(", ")
            );
            if !ex.gaps.is_empty() {
                eprintln!("warning: {} unreadable sector gap(s): {:?}", ex.gaps.len(), ex.gaps);
            }
            if ex.legacy {
                eprintln!("note: volume contains legacy Format v4 / 0x01 sectors");
            }
            0
        }
        Err(e) => {
            eprintln!("error: {e}");
            1
        }
    }
}

fn main() {
    let args: Vec<String> = env::args().skip(1).collect();
    if args.is_empty() || args[0] == "-h" || args[0] == "--help" || args[0] == "help" {
        print_usage();
        return;
    }

    let code = match args[0].as_str() {
        "scan" => cmd_scan(&args[1..]),
        "info" => cmd_info(&args[1..]),
        "scrub" => cmd_scrub(&args[1..]),
        "export" => cmd_export(&args[1..]),
        other => {
            eprintln!("error: unknown command '{other}'");
            print_usage();
            2
        }
    };
    process::exit(code);
}
