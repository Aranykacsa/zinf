#!/usr/bin/env python3
"""
End-to-end Renode + Studio acceptance and power-loss verification runner for ZINF.

Executes all required Renode scenarios on emulated STM32F4 hardware with a shared
SPI1 bus (PA4 -> SDCard, PC4 -> companion SPI sensor):
  1. Non-destructive open on a pre-populated non-ZINF image (SHA256 unchanged).
  2. Non-destructive open on a damaged ZINF v5 image (SHA256 unchanged).
  3. Bare-metal format + mixed types + timestamps + IRQ submit + shared SPI +
     flush isolation -> persistent SD handoff -> multi-threaded Zephyr RTOS
     append -> Studio Rust export (both Combined and Per-Type CSV layouts) and
     exact value/order/timestamp/boot-session verification.
  4. Power-loss interruption in Renode during (a) data mirror writes,
     (b) data sync barrier, and (c) torn checkpoint publication -> reboot,
     recover, append Batch 3, and verify via Studio export.
"""

import csv
import hashlib
import os
import shutil
import subprocess
import sys
import tempfile

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
REPL_PATH = "/work/tests/renode/stm32f4_zinf.repl"
BM_ELF = "/work/tests/renode/baremetal_fw/build/zinf_baremetal.elf"
ZEPHYR_ELF = "/work/tests/renode/zephyr_build/zephyr/zephyr.elf"
SCHEMA_YAML = "/work/examples/mixed_schema.yaml"
SD_SECTORS = 2048
SD_BYTES = SD_SECTORS * 512


def sha256_file(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def run_renode_robot(work_tmp: str, robot_name: str, robot_content: str) -> None:
    robot_host = os.path.join(work_tmp, robot_name)
    results_dir = os.path.join(work_tmp, f"res_{robot_name}")
    os.makedirs(results_dir, exist_ok=True)
    with open(robot_host, "w") as f:
        f.write(robot_content)

    cmd = [
        "docker", "run", "--rm",
        "-v", f"{REPO_ROOT}:/work",
        "-v", f"{work_tmp}:/tmp/zinf_renode",
        "antmicro/renode:latest",
        "renode-test", "-r", f"/tmp/zinf_renode/res_{robot_name}",
        f"/tmp/zinf_renode/{robot_name}",
    ]
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.returncode != 0:
        print(proc.stdout)
        print(proc.stderr, file=sys.stderr)
        raise RuntimeError(f"Renode suite {robot_name} failed (rc={proc.returncode})")
    print(f"[PASS] Renode suite {robot_name}")


def run_studio_export(work_tmp: str, img_name: str, out_subdir: str) -> str:
    out_host = os.path.join(work_tmp, out_subdir)
    os.makedirs(out_host, exist_ok=True)
    cmd = [
        "docker", "run", "--rm",
        "-v", f"{REPO_ROOT}:/work",
        "-v", f"{work_tmp}:/tmp/zinf_renode",
        "-v", "zinf-cargo-cache:/usr/local/cargo/registry",
        "-w", "/work/zinf-studio/src-tauri",
        "-e", f"ZINF_EXPORT_IMG=/tmp/zinf_renode/{img_name}",
        "-e", f"ZINF_EXPORT_YAML={SCHEMA_YAML}",
        "-e", f"ZINF_EXPORT_OUT_DIR=/tmp/zinf_renode/{out_subdir}",
        "zinf-rust-test",
        "cargo", "test", "--lib", "studio_export_from_env", "--", "--ignored", "--nocapture",
    ]
    proc = subprocess.run(cmd, text=True, capture_output=True)
    if proc.returncode != 0:
        print(proc.stdout)
        print(proc.stderr, file=sys.stderr)
        raise RuntimeError(f"Studio export failed for {img_name}")
    for line in proc.stdout.splitlines():
        if "STUDIO_EXPORT_OK" in line:
            print(f"[PASS] {line.strip()}")
    return out_host


def verify_handoff_exports(export_dir: str) -> None:
    comb_path = os.path.join(export_dir, "combined.csv")
    env_path = os.path.join(export_dir, "per_type_env_t.csv")
    imu_path = os.path.join(export_dir, "per_type_imu_t.csv")

    with open(comb_path, newline="") as f:
        comb_rows = list(csv.reader(f))
    with open(env_path, newline="") as f:
        env_rows = list(csv.reader(f))
    with open(imu_path, newline="") as f:
        imu_rows = list(csv.reader(f))

    assert comb_rows[0] == [
        "seq", "sector", "index", "boot_session", "record_type",
        "time_base", "timestamp", "temp", "humidity", "ax", "ay", "az", "status",
    ], f"Unexpected combined header: {comb_rows[0]}"
    assert env_rows[0] == [
        "seq", "sector", "index", "boot_session", "time_base", "timestamp", "temp", "humidity",
    ], f"Unexpected env_t header: {env_rows[0]}"
    assert imu_rows[0] == [
        "seq", "sector", "index", "boot_session", "time_base", "timestamp", "ax", "ay", "az", "status",
    ], f"Unexpected imu_t header: {imu_rows[0]}"

    data = comb_rows[1:]
    assert len(data) == 15, f"Expected 15 total records (7 BM + 8 Zephyr), got {len(data)}"

    # Verify global sequence numbers 0..14 strictly monotonic
    seqs = [int(r[0]) for r in data]
    assert seqs == list(range(15)), f"Sequence gap/mismatch: {seqs}"

    # Verify exact bare-metal Session 1 records (seq 0..6)
    expected_bm = [
        ("0", "1", "env_t", "boot_ms", "10",                         "21.5000", "45.0000", "",    "",   "",    ""),
        ("1", "1", "imu_t", "utc_ms",  "2026-12-13T14:00:00.123Z",   "",        "",        "-12", "34", "981", "1"),
        ("2", "1", "env_t", "",        "",                           "0.0000",  "0.0000",  "",    "",   "",    ""),
        ("3", "1", "imu_t", "boot_us", "25500",                      "",        "",        "5",   "-6", "982", "2"),
        ("4", "1", "env_t", "utc_us",  "2026-12-13T14:00:00.500250Z","22.2500", "46.5000", "",    "",   "",    ""),
        ("5", "1", "imu_t", "boot_ms", "50",                         "",        "",        "11",  "22", "983", "3"),
        ("6", "1", "env_t", "boot_ms", "90",                         "23.0000", "47.0000", "",    "",   "",    ""),
    ]
    for i, exp in enumerate(expected_bm):
        row = data[i]
        got = (row[0], row[3], row[4], row[5], row[6], row[7], row[8], row[9], row[10], row[11], row[12])
        assert got == exp, f"BM row {i} mismatch:\n  got: {got}\n  exp: {exp}"

    # Verify Zephyr Session 2 records (seq 7..14) — two concurrent threads!
    zephyr_rows = data[7:]
    assert all(r[3] == "2" for r in zephyr_rows), f"All Zephyr rows must have boot_session=2: {zephyr_rows}"

    z_env = [
        (r[5], r[6], r[7], r[8])
        for r in zephyr_rows if r[4] == "env_t"
    ]
    z_imu = [
        (r[5], r[6], r[9], r[10], r[11], r[12])
        for r in zephyr_rows if r[4] == "imu_t"
    ]
    # Inapplicable fields MUST be empty in combined CSV for all Zephyr rows
    for r in zephyr_rows:
        if r[4] == "env_t":
            assert r[9:13] == ["", "", "", ""], f"Non-empty IMU fields in env_t row: {r}"
        elif r[4] == "imu_t":
            assert r[7:9] == ["", ""], f"Non-empty env fields in imu_t row: {r}"
        else:
            raise AssertionError(f"Unknown record type: {r[4]}")

    expected_z_env = [
        ("boot_ms", "50",                         "30.0000", "50.0000"),
        ("utc_ms",  "2026-12-13T14:01:40.000Z",   "30.5000", "51.2500"),
        ("boot_us", "125500",                     "31.0000", "52.5000"),
        ("",        "",                           "31.5000", "53.7500"),
    ]
    expected_z_imu = [
        ("boot_ms", "65",                         "100", "-50", "980", "32"),
        ("utc_us",  "2026-12-13T14:01:40.250750Z","110", "-55", "981", "33"),
        ("",        "",                           "120", "-60", "982", "34"),
        ("boot_ms", "180",                        "0",   "0",   "0",   "0"),
    ]
    assert z_env == expected_z_env, f"Zephyr env_t mismatch:\n  got: {z_env}\n  exp: {expected_z_env}"
    assert z_imu == expected_z_imu, f"Zephyr imu_t mismatch:\n  got: {z_imu}\n  exp: {expected_z_imu}"

    # Verify boot-session distinction: both session 1 and session 2 have boot_ms=50!
    boot50_sessions = sorted(r[3] for r in data if r[5] == "boot_ms" and r[6] == "50")
    assert boot50_sessions == ["1", "2"], f"Expected boot_ms=50 in sessions 1 and 2, got {boot50_sessions}"

    # Verify Per-Type CSVs match Combined CSV row-for-row with shared global seq!
    comb_env = [
        [r[0], r[1], r[2], r[3], r[5], r[6], r[7], r[8]]
        for r in data if r[4] == "env_t"
    ]
    comb_imu = [
        [r[0], r[1], r[2], r[3], r[5], r[6], r[9], r[10], r[11], r[12]]
        for r in data if r[4] == "imu_t"
    ]
    assert env_rows[1:] == comb_env, f"Per-type env_t mismatch:\n{env_rows[1:]}\nvs\n{comb_env}"
    assert imu_rows[1:] == comb_imu, f"Per-type imu_t mismatch:\n{imu_rows[1:]}\nvs\n{comb_imu}"
    print("[PASS] Studio Combined & Per-Type CSV exports verified across Bare-Metal (S1) + Zephyr (S2)!")


def verify_interruption_export(export_dir: str, stage_name: str) -> None:
    comb_path = os.path.join(export_dir, "combined.csv")
    with open(comb_path, newline="") as f:
        rows = list(csv.reader(f))[1:]
    assert len(rows) == 3, f"{stage_name}: expected 3 records (2 Batch1 + 1 Batch3), got {len(rows)}: {rows}"
    assert (rows[0][0], rows[0][3], rows[0][4], rows[0][7], rows[0][8]) == ("0", "1", "env_t", "10.0000", "40.0000")
    assert (rows[1][0], rows[1][3], rows[1][4], rows[1][7], rows[1][8]) == ("1", "1", "env_t", "11.0000", "41.0000")
    assert (rows[2][0], rows[2][3], rows[2][4], rows[2][9], rows[2][10], rows[2][11], rows[2][12]) == (
        "2", "2", "imu_t", "77", "-88", "999", "85"
    )
    print(f"[PASS] Interruption recovery ({stage_name}) verified via Studio export: 3 exact records, 0 corruption!")


def main() -> None:
    work_tmp = tempfile.mkdtemp(prefix="zinf_renode_accept_")
    try:
        # ------------------------------------------------------------------
        # Scenario 1 & 2: Non-destructive open on non-ZINF and damaged ZINF
        # ------------------------------------------------------------------
        non_zinf = os.path.join(work_tmp, "non_zinf.img")
        raw_non = bytearray((i * 37 + 0xA5) & 0xFF for i in range(SD_BYTES))
        raw_non[510] = 0x55
        raw_non[511] = 0xAA
        with open(non_zinf, "wb") as f:
            f.write(raw_non)
        sha_non_before = sha256_file(non_zinf)

        damaged = os.path.join(work_tmp, "damaged_zinf.img")
        raw_dmg = bytearray(SD_BYTES)
        raw_dmg[0:6] = b"ZINF\x05\x00"
        raw_dmg[16:32] = b"\xDE\xAD\xBE\xEF" * 4  # Bad CRC in Checkpoint A; Checkpoint B empty
        with open(damaged, "wb") as f:
            f.write(raw_dmg)
        sha_dmg_before = sha256_file(damaged)

        run_renode_robot(work_tmp, "01_open_nondestructive.robot", f"""\
*** Variables ***
${{UART}}    sysbus.usart2

*** Test Cases ***
Open Non-ZINF Image Fails Non-Destructively
    Execute Command          mach create "bm_nonzinf"
    Execute Command          machine LoadPlatformDescription @{REPL_PATH}
    Execute Command          machine SdCardFromFile "/tmp/zinf_renode/non_zinf.img" sysbus.spi1.spi_mux 0 {SD_BYTES} True "sd"
    Execute Command          sysbus LoadELF @{BM_ELF}
    Execute Command          sysbus WriteDoubleWord 0x2001FF00 1
    Create Terminal Tester   ${{UART}}    defaultPauseEmulation=true
    Start Emulation
    Wait For Line On Uart    [BM] SD_INIT_OK sectors={SD_SECTORS}
    Wait For Line On Uart    [BM] OPEN_ONLY rc=7
    Wait For Line On Uart    [BM] DONE

Open Damaged ZINF Image Fails Non-Destructively
    Execute Command          mach create "bm_damaged"
    Execute Command          machine LoadPlatformDescription @{REPL_PATH}
    Execute Command          machine SdCardFromFile "/tmp/zinf_renode/damaged_zinf.img" sysbus.spi1.spi_mux 0 {SD_BYTES} True "sd"
    Execute Command          sysbus LoadELF @{BM_ELF}
    Execute Command          sysbus WriteDoubleWord 0x2001FF00 1
    Create Terminal Tester   ${{UART}}    defaultPauseEmulation=true
    Start Emulation
    Wait For Line On Uart    [BM] SD_INIT_OK sectors={SD_SECTORS}
    Wait For Line On Uart    [BM] OPEN_ONLY rc=8
    Wait For Line On Uart    [BM] DONE
""")
        assert sha256_file(non_zinf) == sha_non_before, "non_zinf.img was modified by failed zinf_open!"
        assert sha256_file(damaged) == sha_dmg_before, "damaged_zinf.img was modified by failed zinf_open!"
        print("[PASS] Non-destructive open verified: SHA256 identical before & after for non-ZINF and damaged ZINF!")

        # ------------------------------------------------------------------
        # Scenario 3: Bare-Metal -> Zephyr RTOS handoff on same SD image -> Studio
        # ------------------------------------------------------------------
        handoff_img = os.path.join(work_tmp, "handoff_sd.img")
        with open(handoff_img, "wb") as f:
            f.write(b"\x00" * SD_BYTES)

        run_renode_robot(work_tmp, "02_bm_to_zephyr_handoff.robot", f"""\
*** Variables ***
${{UART}}    sysbus.usart2

*** Test Cases ***
Phase 1 Bare-Metal Format And Mixed Write
    Execute Command          mach create "bm_phase1"
    Execute Command          machine LoadPlatformDescription @{REPL_PATH}
    Execute Command          machine SdCardFromFile "/tmp/zinf_renode/handoff_sd.img" sysbus.spi1.spi_mux 0 {SD_BYTES} True "sd"
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x5A
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0xC3
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x5A
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0xC3
    Execute Command          sysbus LoadELF @{BM_ELF}
    Execute Command          sysbus WriteDoubleWord 0x2001FF00 2
    Create Terminal Tester   ${{UART}}    defaultPauseEmulation=true
    Start Emulation
    Wait For Line On Uart    [BM] SD_INIT_OK sectors={SD_SECTORS}
    Wait For Line On Uart    [BM] PHASE1_OK session=1 next_seq=7 last=5 cb=2 sensor=5AC3/5AC3
    Wait For Line On Uart    [BM] DONE

Phase 2 Zephyr Multi-Threaded Append On Same Persistent SD
    Execute Command          mach create "zephyr_phase2"
    Execute Command          machine LoadPlatformDescription @{REPL_PATH}
    Execute Command          machine SdCardFromFile "/tmp/zinf_renode/handoff_sd.img" sysbus.spi1.spi_mux 0 {SD_BYTES} True "sd"
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x11
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x22
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x33
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x44
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x55
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x66
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x77
    Execute Command          sysbus.spi1.spi_mux.sensor EnqueueValue 0x88
    Execute Command          sysbus LoadELF @{ZEPHYR_ELF}
    Create Terminal Tester   ${{UART}}    defaultPauseEmulation=true
    Start Emulation
    Wait For Line On Uart    [ZEPHYR] ZINF start
    Wait For Line On Uart    [ZEPHYR] OPEN OK session=2 last=5 next_seq=7 sectors={SD_SECTORS}
    Wait For Line On Uart    [ZEPHYR] DONE rc=0 session=2    timeout=60
""")
        out_handoff = run_studio_export(work_tmp, "handoff_sd.img", "export_handoff")
        verify_handoff_exports(out_handoff)

        # ------------------------------------------------------------------
        # Scenario 4: Power-loss interruption in Renode (3 stages) + recovery
        # ------------------------------------------------------------------
        for stage, tag in [(1, "DATA_WRITE"), (2, "SYNC_DATA"), (3, "CKPT_TORN")]:
            img_name = f"interrupt_{tag.lower()}.img"
            img_path = os.path.join(work_tmp, img_name)
            with open(img_path, "wb") as f:
                f.write(b"\x00" * SD_BYTES)

            run_renode_robot(work_tmp, f"03_interrupt_{tag.lower()}.robot", f"""\
*** Variables ***
${{UART}}    sysbus.usart2

*** Test Cases ***
Interrupt At {tag}
    Execute Command          mach create "bm_cut_{stage}"
    Execute Command          machine LoadPlatformDescription @{REPL_PATH}
    Execute Command          machine SdCardFromFile "/tmp/zinf_renode/{img_name}" sysbus.spi1.spi_mux 0 {SD_BYTES} True "sd"
    Execute Command          sysbus LoadELF @{BM_ELF}
    Execute Command          sysbus WriteDoubleWord 0x2001FF00 3
    Execute Command          sysbus WriteDoubleWord 0x2001FF04 {stage}
    Create Terminal Tester   ${{UART}}    defaultPauseEmulation=true
    Start Emulation
    Wait For Line On Uart    [BM] BATCH1_DURABLE next_seq=2
    Wait For Line On Uart    [BM] POWER_CUT {tag}

Reboot Recover And Append After {tag}
    Execute Command          mach create "bm_recover_{stage}"
    Execute Command          machine LoadPlatformDescription @{REPL_PATH}
    Execute Command          machine SdCardFromFile "/tmp/zinf_renode/{img_name}" sysbus.spi1.spi_mux 0 {SD_BYTES} True "sd"
    Execute Command          sysbus LoadELF @{BM_ELF}
    Execute Command          sysbus WriteDoubleWord 0x2001FF00 4
    Create Terminal Tester   ${{UART}}    defaultPauseEmulation=true
    Start Emulation
    Wait For Line On Uart    [BM] RECOVER_OK recovered_seq=2 final_seq=3 session=2
    Wait For Line On Uart    [BM] DONE
""")
            out_int = run_studio_export(work_tmp, img_name, f"export_{tag.lower()}")
            verify_interruption_export(out_int, tag)

        print("\n=== ALL RENODE + STUDIO ACCEPTANCE & POWER-LOSS TESTS PASSED! ===")
    finally:
        shutil.rmtree(work_tmp, ignore_errors=True)


if __name__ == "__main__":
    main()
