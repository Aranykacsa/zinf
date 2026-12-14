#define _POSIX_C_SOURCE 199309L

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <time.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <linux/fs.h>
#include <fcntl.h>

#include "api.h"
#include "storage.h"
#include "config.h"
#include "linux_driver.h"
#include "ram_driver.h"

/* Forward declaration — zinf_ctx is defined in platform_linux.c */
extern zinf_ctx_t *zinf_ctx;
extern driver_t    linux_driver;

/* Active device path — overridden by -d <device> */
static const char *g_device = "/dev/loop0";

#define CSV_IMG_SECTS 4096u

/* =========================================================
   Utilities
   ========================================================= */

static inline uint32_t xs32(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    *s = x; return x;
}
static inline float noise_f(uint32_t *s, float amp) {
    uint32_t r = xs32(s) & 0xFFFFu;
    return (((float)r / 32767.5f) - 1.0f) * amp;
}
static inline float tri01(uint32_t phase, uint32_t period) {
    if (!period) return 0.0f;
    uint32_t p = phase % period, half = period / 2u;
    if (!half) return 0.0f;
    return (p < half) ? (float)p / (float)half
                       : (float)(period - p) / (float)half;
}

static void sensor_generate(sensor_t *s, uint32_t tick) {
    float tw = tri01(tick, 2000u);
    float hw = tri01(tick, 2600u);
    uint32_t rng = 0xA5A5u ^ (tick * 2654435761u);
    float temp = 18.0f + 12.0f * tw + noise_f(&rng, 0.15f);
    float hum  = 65.0f - 30.0f * hw + noise_f(&rng, 0.40f);
    if (hum < 0.0f) hum = 0.0f;
    if (hum > 100.0f) hum = 100.0f;
    s->temp = temp; s->humidity = hum;
}

static uint64_t compute_raid_offset(const char *devpath) {
    uint64_t meta = zinf_ctx->metadata_sectors ? zinf_ctx->metadata_sectors : (uint64_t)ZINF_METADATA_SECTORS;
    if (zinf_ctx->driver == &ram_driver) return (CSV_IMG_SECTS - meta) / zinf_ctx->mirror_count;

    int fd = open(devpath, O_RDONLY);
    if (fd < 0) { perror("open"); return 30u; }

    uint64_t bytes = 0;
    if (ioctl(fd, BLKGETSIZE64, &bytes) < 0) {
        /* Fallback for regular files */
        off_t sz = lseek(fd, 0, SEEK_END);
        if (sz > 0) bytes = (uint64_t)sz;
    }
    close(fd);

    uint64_t total_sectors = bytes / SECTOR_SIZE;
    if (total_sectors <= meta + 8u) return 4u;

    uint64_t usable = total_sectors - meta;
    uint64_t offset = (zinf_ctx->mirror_count > 0)
                      ? (usable / zinf_ctx->mirror_count) : 30u;
    if (offset < 8u) offset = 8u;

    return offset;
}

static void wipe_loop_device(const char *dev) {
    (void)dev;
    if (zinf_ctx->driver == &ram_driver) {
        ram_driver_drop_buffer();
        return;
    }
    /* Re-initialize storage cleanly without invoking an external shell */
    if (zinf_ctx->is_open) {
        (void)zinf_close_ctx(zinf_ctx);
    }
}

static void reset_zinf(const char *dev) {
    wipe_loop_device(dev);

    zinf_ctx->raid_offset   = compute_raid_offset(dev);
    zinf_ctx->mirror_offset = zinf_ctx->raid_offset;

    if (setup_storage(zinf_ctx) != STORAGE_OK) {
        fprintf(stderr, "Storage setup failed\n"); exit(1);
    }
    if (zinf_format(zinf_ctx) != STORAGE_OK) {
        fprintf(stderr, "zinf_format failed\n"); exit(1);
    }
}

static const char *status_str(uint8_t rc) {
    switch (rc) {
    case STORAGE_OK:                      return "OK";
    case STORAGE_ERR_PARAM:               return "ERR_PARAM";
    case STORAGE_ERR_DRIVER:              return "ERR_DRIVER";
    case STORAGE_ERR_LOG_FULL:            return "ERR_LOG_FULL";
    case STORAGE_ERR_UNRECOVERABLE:       return "ERR_UNRECOVERABLE";
    case STORAGE_WARN_DEGRADED:           return "WARN_DEGRADED";
    case STORAGE_ERR_FULL:                return "ERR_FULL";
    case STORAGE_ERR_INVALID_FORMAT:      return "ERR_INVALID_FORMAT (not a ZINF volume)";
    case STORAGE_ERR_CORRUPT:             return "ERR_CORRUPT (damaged metadata)";
    case STORAGE_ERR_QUEUE_FULL:          return "ERR_QUEUE_FULL";
    case STORAGE_ERR_CLOSED:              return "ERR_CLOSED";
    case STORAGE_ERR_NOT_OPEN:            return "ERR_NOT_OPEN";
    case STORAGE_ERR_UNSUPPORTED_VERSION: return "ERR_UNSUPPORTED_VERSION";
    case STORAGE_ERR_EOF:                 return "ERR_EOF";
    default:                              return "ERR_UNKNOWN";
    }
}

static uint64_t get_time_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ULL + (uint64_t)ts.tv_nsec;
}

/* =========================================================
   CLI
   ========================================================= */

#define CLI_MAX_LINE   256
#define CLI_MAX_TOKENS  512
#define SENSOR_WIRE_SIZE 8u

static char   g_line[CLI_MAX_LINE];
static size_t g_len = 0;

static void cli_prompt(void) { printf("> "); }

static int parse_u32(const char *s, uint32_t *out) {
    if (!s || !*s || !out) return 0;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 0);
    if (end == s || *end != '\0') return 0;
    *out = (uint32_t)v;
    return 1;
}

static int parse_f32(const char *s, float *out) {
    if (!s || !*s || !out) return 0;
    char *end = NULL;
    float v = strtof(s, &end);
    if (end == s || *end != '\0') return 0;
    *out = v;
    return 1;
}

static int tokenize(char *line, char *argv[], int max_argv) {
    int argc = 0;
    char *p = line;
    while (*p && argc < max_argv) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        argv[argc++] = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (*p) *p++ = '\0';
    }
    return argc;
}

static void cli_help(void) {
    printf("Commands:\r\n"
           "  help\r\n"
           "  cfg show\r\n"
           "  info\r\n"
           "  scrub\r\n"
           "  storage init\r\n"
           "  log init [--ring]\r\n"
           "  msg save <0-255>\r\n"
           "  msg test\r\n"
           "  raid sensor <count> <temp> <humidity>\r\n"
           "  raid sensor <count> <v0> <v1> ...\r\n");
}

static void cli_cfg_show(void) {
    printf("SECTOR_SIZE      : %u\r\n", (unsigned)zinf_ctx->sector_size);
    printf("PAYLOAD_SIZE     : %u\r\n", (unsigned)PAYLOAD_SIZE);
    printf("RAID_MIRRORS     : %u\r\n", (unsigned)zinf_ctx->mirror_count);
    printf("RAID_OFFSET      : %u\r\n", (unsigned)zinf_ctx->raid_offset);
    printf("SENSOR_WIRE_SIZE : %u\r\n", (unsigned)SENSOR_WIRE_SIZE);
    printf("SENSOR/MAX       : %u\r\n", (unsigned)(PAYLOAD_SIZE / SENSOR_WIRE_SIZE));
}

static void cli_cmd_storage_init(void) {
    uint8_t rc = setup_storage(zinf_ctx);
    printf("setup_storage: %u\r\n", (unsigned)rc);
}

static void cli_cmd_log_init(int argc, char *argv[]) {
    int ring = (argc >= 3 && strcmp(argv[2], "--ring") == 0);
    uint8_t rc = ring ? zinf_format_ring(zinf_ctx) : zinf_format(zinf_ctx);
    printf("zinf_format(%s): %u (%s)\r\n", ring ? "ring" : "linear", (unsigned)rc, status_str(rc));
}

static void cli_cmd_info(void) {
    uint64_t first = 0u;
    uint64_t committed = zinf_storage_committed_sectors(zinf_ctx, &first);
    printf("Format version   : v%u\r\n", (unsigned)zinf_ctx->format_version);
    printf("Open             : %s\r\n", zinf_ctx->is_open ? "yes" : "no");
    printf("Mode             : %s\r\n",
           (zinf_ctx->ckpt_flags & ZINF_CKPT_FLAG_RING_MODE) ? "ring" : "linear");
    printf("Active slot      : %c (%u)\r\n",
           zinf_ctx->active_ckpt_slot ? 'B' : 'A', (unsigned)zinf_ctx->active_ckpt_slot);
    printf("Generation       : %llu\r\n", (unsigned long long)zinf_ctx->generation);
    printf("Boot session     : %u\r\n", (unsigned)zinf_ctx->boot_session);
    printf("Next seq         : %llu\r\n", (unsigned long long)zinf_ctx->next_seq);
    printf("Last sector      : %llu\r\n", (unsigned long long)zinf_ctx->last_sector);
    printf("Committed sects  : %llu (first=%llu)\r\n",
           (unsigned long long)committed, (unsigned long long)first);
}

static void cli_cmd_scrub(void) {
    zinf_scrub_report_t rep;
    uint8_t rc = zinf_scrub_volume(zinf_ctx, &rep);
    printf("scrub: rc=%u (%s) checked=%u healthy=%u repaired=%u unrecoverable=%u repair_failed=%u\r\n",
           (unsigned)rc, status_str(rc),
           (unsigned)rep.checked, (unsigned)rep.healthy, (unsigned)rep.repaired,
           (unsigned)rep.unrecoverable, (unsigned)rep.repair_failed);
}

static void cli_cmd_msg_save(const char *arg) {
    uint32_t v = 0;
    if (!parse_u32(arg, &v) || v > 255) {
        printf("usage: msg save <0-255>\r\n");
        return;
    }
    uint8_t b = (uint8_t)v;
    uint8_t rc = save_msg(zinf_ctx, &b);
    printf("save_msg: %u\r\n", (unsigned)rc);
}

static void cli_cmd_msg_test(void) {
    uint8_t rc = test_save_msg(zinf_ctx);
    printf("test_save_msg: %u\r\n", (unsigned)rc);
}

static void cli_cmd_raid_sensor(int argc, char *argv[]) {
    if (argc < 4) { printf("usage: raid sensor <count> <temp> <humidity> | <v0> <v1> ...\r\n"); return; }

    uint32_t count_u32 = 0;
    if (!parse_u32(argv[2], &count_u32)) { printf("invalid count\r\n"); return; }
    if (count_u32 == 0) { printf("count must be > 0\r\n"); return; }

    const uint32_t max_records = (uint32_t)((PAYLOAD_SIZE - 2u) / SENSOR_WIRE_SIZE);
    if (count_u32 > max_records) {
        printf("count too big (max %lu per payload)\r\n", (unsigned long)max_records);
        return;
    }

    sensor_t buf[(PAYLOAD_SIZE - 2u) / SENSOR_WIRE_SIZE];
    uint32_t provided = (uint32_t)(argc - 3);

    /* Shorthand: `raid sensor <count> <temp> <humidity>` fills <count> records */
    if (provided == 2u && count_u32 > 2u) {
        float temp = 0.0f, hum = 0.0f;
        if (!parse_f32(argv[3], &temp) || !parse_f32(argv[4], &hum)) {
            printf("invalid float values\r\n");
            return;
        }
        for (uint32_t i = 0; i < count_u32; i++) {
            buf[i].temp     = temp;
            buf[i].humidity = hum;
        }
    } else {
        if (provided < count_u32) {
            printf("need %lu values, got %lu\r\n",
                   (unsigned long)count_u32, (unsigned long)provided);
            return;
        }
        for (uint32_t i = 0; i < count_u32; i++) {
            float v = 0.0f;
            if (!parse_f32(argv[3 + i], &v)) {
                printf("invalid value at index %lu\r\n", (unsigned long)i);
                return;
            }
            buf[i].temp     = v;
            buf[i].humidity = v;
        }
    }

    uint8_t rc = raid_sensor_values(zinf_ctx, buf, (size_t)count_u32);
    printf("raid_sensor_values: %u (%s)\r\n", (unsigned)rc, status_str(rc));
}

static void cli_process_line(const char *line_in) {
    if (!line_in) return;
    char line[CLI_MAX_LINE];
    strncpy(line, line_in, sizeof(line) - 1);
    line[sizeof(line) - 1] = '\0';

    char *argv[CLI_MAX_TOKENS];
    int argc = tokenize(line, argv, CLI_MAX_TOKENS);
    if (argc == 0) { cli_prompt(); return; }

    if (strcmp(argv[0], "help") == 0) { cli_help(); }
    else if (strcmp(argv[0], "cfg") == 0 && argc >= 2 && strcmp(argv[1], "show") == 0)
        cli_cfg_show();
    else if (strcmp(argv[0], "info") == 0)
        cli_cmd_info();
    else if (strcmp(argv[0], "scrub") == 0)
        cli_cmd_scrub();
    else if (strcmp(argv[0], "storage") == 0 && argc >= 2 && strcmp(argv[1], "init") == 0)
        cli_cmd_storage_init();
    else if (strcmp(argv[0], "log") == 0 && argc >= 2 && strcmp(argv[1], "init") == 0)
        cli_cmd_log_init(argc, argv);
    else if (strcmp(argv[0], "msg") == 0) {
        if      (argc >= 2 && strcmp(argv[1], "test") == 0) cli_cmd_msg_test();
        else if (argc >= 3 && strcmp(argv[1], "save") == 0) cli_cmd_msg_save(argv[2]);
        else printf("usage: msg save <0-255> | msg test\r\n");
    }
    else if (strcmp(argv[0], "raid") == 0 && argc >= 2 && strcmp(argv[1], "sensor") == 0)
        cli_cmd_raid_sensor(argc, argv);
    else
        printf("unknown command: %s\r\n", argv[0]);

    cli_prompt();
}

static void cli_rx_char(char c) {
    if (c == '\r') return;
    if (c == '\n') {
        g_line[g_len] = '\0';
        printf("\r\n");
        cli_process_line(g_line);
        g_len = 0;
        return;
    }
    if (c == '\b' || c == 127) {
        if (g_len > 0) { g_len--; printf("\b \b"); }
        return;
    }
    if (g_len < (CLI_MAX_LINE - 1)) {
        g_line[g_len++] = c;
        putchar(c);
    }
}

/* =========================================================
   Execution Logic
   ========================================================= */

static int run_fill(const char *dev) {
    zinf_ctx->raid_offset = compute_raid_offset(dev);
    if (setup_storage(zinf_ctx) != STORAGE_OK) {
        fprintf(stderr, "Failed to setup storage for %s\n", dev);
        return 1;
    }
    uint8_t orc = zinf_open(zinf_ctx);
    if (orc != STORAGE_OK) {
        fprintf(stderr, "Cannot open ZINF volume on %s: rc=%u (%s)\n"
                        "Hint: run 'zinf format %s' first.\n",
                dev, (unsigned)orc, status_str(orc), dev);
        (void)zinf_close_ctx(zinf_ctx);
        return 1;
    }

    printf("Filling %s with synthetic sensor data until full...\n", dev);

    uint64_t start_sector = zinf_ctx->last_sector;
    uint64_t ring_cap     = zinf_storage_ring_capacity(zinf_ctx);
    int      is_ring      = ((zinf_ctx->ckpt_flags & ZINF_CKPT_FLAG_RING_MODE) != 0u);
    printf("Starting from logical sector: %llu (RAID offset: %llu, mode: %s)\n",
           (unsigned long long)start_sector,
           (unsigned long long)zinf_ctx->mirror_offset,
           is_ring ? "ring" : "linear");

    const int max_records = (int)((PAYLOAD_SIZE - 2u) / SENSOR_WIRE_SIZE);
    sensor_t sensors[(PAYLOAD_SIZE - 2u) / SENSOR_WIRE_SIZE];
    uint32_t tick = 0;
    uint64_t total_records = 0;
    uint64_t sectors_written = 0;

    while (1) {
        if (is_ring && sectors_written >= ring_cap) {
            break; /* Filled one full ring pass */
        }
        for (int i = 0; i < max_records; i++) {
            sensor_generate(&sensors[i], tick++);
        }

        uint8_t rc = raid_sensor_values(zinf_ctx, sensors, (size_t)max_records);

        if (rc == STORAGE_ERR_FULL) {
            break;
        } else if (rc != STORAGE_OK && rc != STORAGE_WARN_DEGRADED) {
            fprintf(stderr, "\nWrite error rc=%u (%s) at record %llu\n",
                    (unsigned)rc, status_str(rc), (unsigned long long)total_records);
            (void)zinf_close_ctx(zinf_ctx);
            return 1;
        }

        sectors_written++;
        total_records += (uint64_t)max_records;
        if (total_records % 1260 == 0) {
            printf("\rWritten %llu records...", (unsigned long long)total_records);
            fflush(stdout);
        }
    }

    (void)zinf_close_ctx(zinf_ctx);
    printf("\nDone. Total records written: %llu\n", (unsigned long long)total_records);
    return 0;
}

static void print_usage(const char *argv0) {
    printf("Usage: %s <command> [device] [options]\n"
           "\n"
           "Commands:\n"
           "  format <device> [--ring]  Format a device or image as ZINF v5 (linear or ring)\n"
           "  info   <device>           Inspect on-disk ZINF volume metadata (read-only)\n"
           "  scrub  <device>           Verify and repair all committed mirrors on device\n"
           "  export <device> [args...] Export records via headless zinf-export (CSV/JSONL/Parquet)\n"
           "  fill   [device]           Fill an opened device with synthetic data\n"
           "  bench  [device]           Throughput/latency benchmark (CSV to stdout)\n"
           "  shell  [device]           Interactive command shell\n"
           "  help                      Show this help\n"
           "\n"
           "Flags:\n"
           "  -d <device>   Equivalent to passing device positionally\n"
           "                (default: /dev/loop0)\n"
           "  -R            Use RAM mock driver\n"
           "  --ring        Format in circular/ring overwrite mode\n"
           "  --random-payload\n"
           "  --jitter <us>\n"
           "  --pre-degraded <count>\n"
           "\n"
           "Examples:\n"
           "  sudo %s format /dev/sdb\n"
           "  sudo %s format /dev/sdb --ring\n"
           "  %s info /dev/sdb\n"
           "  sudo %s scrub /dev/sdb\n"
           "  %s export /dev/sdb --schema zinf.yaml --format parquet --out dump.parquet\n"
           "  sudo %s bench /dev/sdb > results.csv\n",
           argv0, argv0, argv0, argv0, argv0, argv0, argv0);
}

static void join_argv(char *out, size_t out_sz, int argc, char **argv, int start) {
    size_t pos = 0;
    out[0] = '\0';
    for (int i = start; i < argc; i++) {
        size_t n = strlen(argv[i]);
        if (pos + n + 2 >= out_sz) { fprintf(stderr, "Command too long\n"); exit(2); }
        memcpy(&out[pos], argv[i], n);
        pos += n;
        if (i != argc - 1) out[pos++] = ' ';
    }
    out[pos] = '\0';
}

/* =========================================================
   Reader / Info (strictly read-only inspection of on-disk metadata)
   ========================================================= */

static int run_reader(const char *img) {
    zinf_ctx->raid_offset = compute_raid_offset(img);
    uint8_t rc = setup_storage(zinf_ctx);
    if (rc != STORAGE_OK) {
        fprintf(stderr, "Cannot open '%s' (setup_storage rc=%u: %s)\n",
                img, (unsigned)rc, status_str(rc));
        return 1;
    }
    rc = zinf_open_readonly(zinf_ctx);
    if (rc != STORAGE_OK) {
        fprintf(stderr, "Cannot read ZINF volume on '%s' (rc=%u: %s)\n",
                img, (unsigned)rc, status_str(rc));
        (void)zinf_close_ctx(zinf_ctx);
        return 1;
    }

    uint64_t total     = zinf_ctx->driver->total_sectors;
    uint64_t ring_cap  = zinf_storage_ring_capacity(zinf_ctx);
    uint64_t first     = 0u;
    uint64_t committed = zinf_storage_committed_sectors(zinf_ctx, &first);
    double   fill_pct  = (ring_cap > 0u) ? (100.0 * (double)committed / (double)ring_cap) : 0.0;
    int      is_ring   = ((zinf_ctx->ckpt_flags & ZINF_CKPT_FLAG_RING_MODE) != 0u);
    int      wrapped   = ((zinf_ctx->ckpt_flags & ZINF_CKPT_FLAG_RING_WRAPPED) != 0u);

    printf("Device         : %s\n", img);
    printf("Format version : v%u%s\n",
           (unsigned)zinf_ctx->format_version,
           (zinf_ctx->format_version == META_FORMAT_VER_V4) ? " (legacy read-only)" : "");
    printf("Write mode     : %s%s\n",
           is_ring ? "ring (circular overwrite)" : "linear (stop when full)",
           wrapped ? " [WRAPPED]" : "");
    if (zinf_ctx->format_version == META_FORMAT_VER) {
        printf("Checkpoint     : Slot %c (generation=%llu)\n",
               zinf_ctx->active_ckpt_slot ? 'B' : 'A',
               (unsigned long long)zinf_ctx->generation);
        printf("Boot session   : %u\n", (unsigned)zinf_ctx->boot_session);
        printf("Next sequence  : %llu\n", (unsigned long long)zinf_ctx->next_seq);
        if (is_ring) {
            printf("Ring wraps     : %u\n", (unsigned)zinf_ctx->ring_wraps);
            printf("Tail sector    : %llu\n", (unsigned long long)zinf_ctx->tail_sector);
        }
    }
    printf("Sector size    : %u\n", (unsigned)zinf_ctx->sector_size);
    printf("Payload size   : %u\n", (unsigned)PAYLOAD_SIZE);
    printf("Metadata sects : %u\n", (unsigned)zinf_ctx->metadata_sectors);
    printf("Mirrors        : %u\n", (unsigned)zinf_ctx->mirror_count);
    printf("RAID offset    : %llu\n", (unsigned long long)zinf_ctx->mirror_offset);
    printf("Total sectors  : %llu\n", (unsigned long long)total);
    printf("Usable logical : %llu\n", (unsigned long long)ring_cap);
    printf("Committed      : %llu (first=%llu, last=%llu, %.1f%%)\n",
           (unsigned long long)committed,
           (unsigned long long)first,
           (unsigned long long)zinf_ctx->last_sector,
           fill_pct);
    printf("Message log    : %u / %u bytes\n",
           (unsigned)zinf_ctx->msg_write_pos,
           (unsigned)zinf_msg_log_capacity(zinf_ctx));

    (void)zinf_close_ctx(zinf_ctx);
    return 0;
}

static int run_scrub(const char *dev) {
    zinf_ctx->raid_offset = compute_raid_offset(dev);
    uint8_t rc = setup_storage(zinf_ctx);
    if (rc != STORAGE_OK) {
        fprintf(stderr, "setup_storage failed (%u: %s)\n", (unsigned)rc, status_str(rc));
        return 1;
    }
    rc = zinf_open(zinf_ctx);
    if (rc != STORAGE_OK) {
        fprintf(stderr, "zinf_open failed (%u: %s)\n", (unsigned)rc, status_str(rc));
        (void)zinf_close_ctx(zinf_ctx);
        return 1;
    }

    zinf_scrub_report_t report;
    rc = zinf_scrub_volume(zinf_ctx, &report);
    (void)zinf_close_ctx(zinf_ctx);
    if (rc != STORAGE_OK) {
        fprintf(stderr, "zinf_scrub_volume failed (%u: %s)\n", (unsigned)rc, status_str(rc));
        return 1;
    }

    printf("Scrub complete on %s:\n", dev);
    printf("  Checked       : %u\n", (unsigned)report.checked);
    printf("  Healthy       : %u\n", (unsigned)report.healthy);
    printf("  Repaired      : %u\n", (unsigned)report.repaired);
    printf("  Unrecoverable : %u\n", (unsigned)report.unrecoverable);
    printf("  Repair failed : %u\n", (unsigned)report.repair_failed);
    return (report.unrecoverable > 0u || report.repair_failed > 0u) ? 2 : 0;
}

static int run_export_proxy(int argc, char **argv, int mode_idx) {
    /* Forward `zinf export <args...>` to the shared Rust `zinf-export` binary */
    int extra = argc - (mode_idx + 1);
    char **exec_argv = (char **)calloc((size_t)(extra + 3), sizeof(char *));
    if (!exec_argv) return 1;
    exec_argv[0] = "zinf-export";
    exec_argv[1] = "export";
    for (int i = 0; i < extra; i++) {
        exec_argv[2 + i] = argv[mode_idx + 1 + i];
    }
    exec_argv[2 + extra] = NULL;
    execvp("zinf-export", exec_argv);
    free(exec_argv);
    fprintf(stderr, "Could not execute 'zinf-export' from PATH.\n"
                    "Build and install it from crates/zinf-export (cargo build --release -p zinf-export).\n");
    return 127;
}

/* =========================================================
   Benchmark
   ========================================================= */

static int run_benchmark(int random_payload, int jitter_us, int pre_degraded) {
    const char *dev = g_device;
    printf("PayloadSize,Throughput_KBps,MaxLatency_us,AvgLatency_us,SectorsWritten\n");

    int CHUNK_COUNTS[] = { 1,2,4,6,8,10,12,14,16,32,1024,2048,4096 };
    int NUM_TESTS = (int)(sizeof(CHUNK_COUNTS) / sizeof(CHUNK_COUNTS[0]));
    const int TARGET_TOTAL_BYTES = 500 * 1024;
    const int max_records = (int)(PAYLOAD_SIZE / SENSOR_WIRE_SIZE);

    if (max_records <= 0) { fprintf(stderr, "PAYLOAD_SIZE too small\n"); return 1; }

    sensor_t sensors[max_records];
    uint32_t tick = 0;
    uint32_t rng_seed = (uint32_t)time(NULL);

    for (int t = 0; t < NUM_TESTS; t++) {
        int chunks     = CHUNK_COUNTS[t];
        int write_size = chunks * (int)PAYLOAD_SIZE;

        reset_zinf(dev);

        if (pre_degraded > 0) {
            for (int i = 0; i < pre_degraded; i++) {
                uint64_t bad_lba = (xs32(&rng_seed) % (CSV_IMG_SECTS - 2)) + 2;
                zinf_mark_bad_sector(zinf_ctx, bad_lba);
            }
        }

        uint64_t max_lat = 0, total_lat = 0;
        int ops = 0, total_bytes = 0;
        uint64_t t_start = get_time_ns();

        while (total_bytes < TARGET_TOTAL_BYTES) {
            int current_chunks = random_payload ? (int)(xs32(&rng_seed) % chunks + 1) : chunks;
            
            uint64_t t0 = get_time_ns();
            for (int i = 0; i < current_chunks; i++) {
                for (int k = 0; k < max_records; k++) sensor_generate(&sensors[k], tick++);
                uint8_t rc = raid_sensor_values(zinf_ctx, sensors, (size_t)max_records);
                if (rc != STORAGE_OK && rc != STORAGE_WARN_DEGRADED) { 
                    fprintf(stderr, "write error rc=%u\n", rc); return 1; 
                }
            }
            uint64_t dt = get_time_ns() - t0;
            if (dt > max_lat) max_lat = dt;
            total_lat += dt; ops++;
            total_bytes += (current_chunks * (int)PAYLOAD_SIZE);

            if (jitter_us > 0) {
                struct timespec ts = {0, (long)(xs32(&rng_seed) % jitter_us) * 1000};
                nanosleep(&ts, NULL);
            }
        }

        double dur = (get_time_ns() - t_start) / 1e9;
        printf("%d,%.2f,%.2f,%.2f,%d\n",
               write_size,
               (total_bytes / 1024.0) / dur,
               max_lat / 1000.0,
               (total_lat / (double)ops) / 1000.0,
               chunks);
    }
    return 0;
}

/* =========================================================
   Format
   ========================================================= */

static int run_format(const char *dev, int ring_mode) {
    printf("Formatting %s as ZINF v%u (%s)...\n",
           dev, (unsigned)META_FORMAT_VER, ring_mode ? "ring" : "linear");
    zinf_ctx->raid_offset = compute_raid_offset(dev);
    uint8_t rc = setup_storage(zinf_ctx);
    if (rc != STORAGE_OK) {
        fprintf(stderr, "setup_storage failed (%u: %s)\n", (unsigned)rc, status_str(rc));
        return 1;
    }
    rc = ring_mode ? zinf_format_ring(zinf_ctx) : zinf_format(zinf_ctx);
    if (rc != STORAGE_OK) {
        fprintf(stderr, "zinf_format failed (%u: %s)\n", (unsigned)rc, status_str(rc));
        (void)zinf_close_ctx(zinf_ctx);
        return 1;
    }
    printf("Done. %s is now a ZINF v%u %s partition (metadata=%u, mirrors=%u, offset=%llu).\n",
           dev, (unsigned)META_FORMAT_VER,
           ring_mode ? "ring" : "linear",
           (unsigned)zinf_ctx->metadata_sectors,
           (unsigned)zinf_ctx->mirror_count,
           (unsigned long long)zinf_ctx->mirror_offset);
    (void)zinf_close_ctx(zinf_ctx);
    return 0;
}

/* =========================================================
   CLI mode
   ========================================================= */

static void cli_init_storage(void) {
    zinf_ctx->raid_offset = compute_raid_offset(g_device);
    if (setup_storage(zinf_ctx) != STORAGE_OK) {
        fprintf(stderr, "setup_storage failed (need sudo?)\n"); exit(1);
    }
    uint8_t orc = zinf_open(zinf_ctx);
    if (orc != STORAGE_OK && orc != STORAGE_ERR_INVALID_FORMAT) {
        fprintf(stderr, "Warning: zinf_open returned %u (%s)\n", (unsigned)orc, status_str(orc));
    }
}

static int run_cli_interactive(void) {
    cli_init_storage();
    printf("ZINF CLI (%s). Type 'help'.\n", g_device);
    cli_prompt(); fflush(stdout);
    int c;
    while ((c = getchar()) != EOF) { cli_rx_char((char)c); fflush(stdout); }
    (void)zinf_close_ctx(zinf_ctx);
    return 0;
}

static int run_cli_one_shot(int argc, char **argv, int start) {
    cli_init_storage();
    char line[512];
    join_argv(line, sizeof(line), argc, argv, start);
    cli_process_line(line);
    (void)zinf_close_ctx(zinf_ctx);
    return 0;
}

/* =========================================================
   Main
   ========================================================= */

int main(int argc, char **argv) {
    int random_payload = 0;
    int jitter_us = 0;
    int pre_degraded = 0;
    int use_ram = 0;
    int ring_mode = 0;
    int mode_idx = -1;

    /* Handle `export` early so subcommand flags pass through untouched */
    if (argc >= 2 && strcmp(argv[1], "export") == 0) {
        return run_export_proxy(argc, argv, 1);
    }

    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "-d") == 0 && i + 1 < argc) {
            g_device = argv[++i];
        } else if (strcmp(argv[i], "--random-payload") == 0) {
            random_payload = 1;
        } else if (strcmp(argv[i], "--jitter") == 0 && i + 1 < argc) {
            jitter_us = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--pre-degraded") == 0 && i + 1 < argc) {
            pre_degraded = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--ring") == 0) {
            ring_mode = 1;
        } else if (strcmp(argv[i], "-R") == 0) {
            use_ram = 1;
        } else if (mode_idx == -1) {
            mode_idx = i;
        }
    }

    if (use_ram) {
        ram_driver_set_capacity(CSV_IMG_SECTS);
        zinf_ctx->driver = &ram_driver;
    } else {
        linux_driver_set_path(g_device);
        zinf_ctx->driver = &linux_driver;
    }

    if (mode_idx == -1) { print_usage(argv[0]); return 0; }

    const char *mode = argv[mode_idx];
    const char *pos_dev = NULL;
    for (int i = mode_idx + 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            if ((strcmp(argv[i], "-d") == 0 || strcmp(argv[i], "--jitter") == 0 ||
                 strcmp(argv[i], "--pre-degraded") == 0) && i + 1 < argc) {
                i++;
            }
            continue;
        }
        pos_dev = argv[i];
        break;
    }
    const char *dev = pos_dev ? pos_dev : g_device;

    if (strcmp(mode, "bench") == 0) {
        g_device = dev;
        if (!use_ram) linux_driver_set_path(dev);
        return run_benchmark(random_payload, jitter_us, pre_degraded);
    }
    if (strcmp(mode, "fill") == 0) {
        g_device = dev;
        if (!use_ram) linux_driver_set_path(dev);
        return run_fill(dev);
    }
    if (strcmp(mode, "format") == 0) {
        g_device = dev;
        if (!use_ram) linux_driver_set_path(dev);
        return run_format(dev, ring_mode);
    }
    if (strcmp(mode, "info") == 0) {
        g_device = dev;
        if (!use_ram) linux_driver_set_path(dev);
        return run_reader(dev);
    }
    if (strcmp(mode, "scrub") == 0) {
        g_device = dev;
        if (!use_ram) linux_driver_set_path(dev);
        return run_scrub(dev);
    }
    if (strcmp(mode, "export") == 0) {
        return run_export_proxy(argc, argv, mode_idx);
    }
    if (strcmp(mode, "shell") == 0 || strcmp(mode, "cli") == 0) {
        g_device = dev;
        if (!use_ram) linux_driver_set_path(dev);
        return run_cli_interactive();
    }
    if (strcmp(mode, "help") == 0 || strcmp(mode, "--help") == 0) {
        print_usage(argv[0]);
        return 0;
    }

    return run_cli_one_shot(argc, argv, mode_idx);
}
