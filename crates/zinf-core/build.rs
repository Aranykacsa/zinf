use std::path::PathBuf;
use std::process::Command;

fn main() {
    // Paths relative to crates/zinf-core/
    let repo_root = PathBuf::from("../../");
    let src_root = repo_root.join("src");

    println!("cargo:rerun-if-changed=../../zinf.yaml");
    println!("cargo:rerun-if-changed=../../src/core/api/api.c");
    println!("cargo:rerun-if-changed=../../src/core/api/api.h");
    println!("cargo:rerun-if-changed=../../src/core/storage/storage.c");
    println!("cargo:rerun-if-changed=../../src/core/storage/storage.h");
    println!("cargo:rerun-if-changed=../../src/core/helper/helper.c");
    println!("cargo:rerun-if-changed=../../src/core/async/zinf_async.c");
    println!("cargo:rerun-if-changed=../../src/core/async/zinf_async.h");
    println!("cargo:rerun-if-changed=../../src/config/config.c");
    println!("cargo:rerun-if-changed=../../src/config/config.h");
    println!("cargo:rerun-if-changed=../../src/drivers/linux/linux_driver.c");
    println!("cargo:rerun-if-changed=../../src/platform/platform_linux.c");
    println!("cargo:rerun-if-changed=zinf_core_helpers.c");

    // Ensure generated config.h / config.c match zinf.yaml if Python + PyYAML are available
    let gen_status = Command::new("python3")
        .args([
            repo_root.join("tools/zinf_gen.py").to_str().unwrap(),
            repo_root.join("zinf.yaml").to_str().unwrap(),
            src_root.join("config/").to_str().unwrap(),
        ])
        .status();

    if let Ok(s) = gen_status {
        if !s.success() {
            eprintln!("warning: zinf_gen.py exited with {s}");
        }
    }

    cc::Build::new()
        .std("c11")
        .flag("-O2")
        .flag("-Wall")
        .flag("-Wno-unused-parameter")
        .file(src_root.join("core/api/api.c"))
        .file(src_root.join("core/storage/storage.c"))
        .file(src_root.join("core/helper/helper.c"))
        .file(src_root.join("core/async/zinf_async.c"))
        .file(src_root.join("config/config.c"))
        .file(src_root.join("drivers/linux/linux_driver.c"))
        .file(src_root.join("platform/platform_linux.c"))
        .file("zinf_core_helpers.c")
        .include(src_root.join("include"))
        .include(src_root.join("core/api"))
        .include(src_root.join("core/storage"))
        .include(src_root.join("core/helper"))
        .include(src_root.join("core/async"))
        .include(src_root.join("config"))
        .include(src_root.join("drivers/linux"))
        .include(src_root.join("platform"))
        .compile("zinf_core_c");
}
