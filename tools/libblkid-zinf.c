/*
 * libblkid superblock prober for the ZINF filesystem (Format v4 and v5).
 *
 * This file adds ZINF detection to libblkid so that:
 *   blkid /dev/sdX          → TYPE="zinf" VERSION="5"
 *   lsblk -f /dev/sdX       → FSTYPE=zinf  FSVER=5
 *
 * Build path:
 *   See tools/install-libblkid-zinf.sh — it fetches the matching util-linux
 *   source, drops this file in, patches the probe list, and installs the
 *   resulting libblkid.so over the system copy.
 *
 * On-disk layout:
 *   Sector 0 (byte offset 0):   Checkpoint Slot A (v5) or primary metadata (v4)
 *   Sector 1 (byte offset 512): Checkpoint Slot B (v5 fallback if Slot A was torn)
 *     [0..3]  Magic: 'Z','I','N','F'  (0x5A 0x49 0x4E 0x46)
 *     [4..5]  Format version (uint16 LE) — 4 or 5
 *     [6..7]  Flags / reserved
 */

#include <errno.h>
#include <stdint.h>
#include "superblocks.h"

struct zinf_super {
	uint8_t  magic[4];    /* 'Z','I','N','F' */
	uint16_t version;     /* format version, little-endian */
	uint16_t flags;
} __attribute__((packed));

static int probe_zinf(blkid_probe pr, const struct blkid_idmag *mag)
{
	const struct zinf_super *sb;
	uint16_t ver;

	sb = blkid_probe_get_sb(pr, mag, struct zinf_super);
	if (!sb)
		return errno ? -errno : 1;

	ver = le16_to_cpu(sb->version);

	/* Sector 1 (sboff == 512) is only a checkpoint slot in Format v5+ */
	if (mag->sboff >= 512 && ver < 5)
		return 1;

	if (ver < 4)
		return 1;

	blkid_probe_set_version(pr, "%u", (unsigned)ver);
	return 0;
}

const struct blkid_idinfo zinf_idinfo = {
	.name      = "zinf",
	.usage     = BLKID_USAGE_FILESYSTEM,
	.probefunc = probe_zinf,
	.magics    = (const struct blkid_idmag[]) {
		{
			.magic = "ZINF",
			.len   = 4,
			.kboff = 0,     /* Sector 0: Checkpoint Slot A (v5) or v4 metadata */
			.sboff = 0,
		},
		{
			.magic = "ZINF",
			.len   = 4,
			.kboff = 0,     /* Sector 1: Checkpoint Slot B (v5 torn-A fallback) */
			.sboff = 512,
		},
		{ NULL }
	}
};
