/*
 * zinf-probe — detect a ZINF filesystem (Format v4 or Format v5) on a block device.
 *
 * Checks sector 0 (Checkpoint A / v4 primary metadata) and falls back to sector 1
 * (Checkpoint B in Format v5) if sector 0 was torn by power loss.
 */

#include <stdio.h>
#include <fcntl.h>
#include <unistd.h>
#include <stdint.h>
#include <string.h>

static const uint8_t ZINF_MAGIC[4] = { 0x5A, 0x49, 0x4E, 0x46 };

int main(int argc, char **argv) {
    int udev_mode = 0;
    const char *dev = NULL;

    if (argc == 3 && strcmp(argv[1], "--udev") == 0) {
        udev_mode = 1;
        dev = argv[2];
    } else if (argc == 2) {
        dev = argv[1];
    } else {
        fprintf(stderr, "usage: zinf-probe [--udev] <device>\n");
        return 1;
    }

    int fd = open(dev, O_RDONLY);
    if (fd < 0) return 1;

    uint8_t sectors[1024];
    ssize_t n = read(fd, sectors, sizeof(sectors));
    close(fd);

    uint16_t version = 0u;
    int found = 0;

    if (n >= 6 && memcmp(sectors, ZINF_MAGIC, 4) == 0) {
        version = (uint16_t)sectors[4] | ((uint16_t)sectors[5] << 8);
        found = 1;
    } else if (n >= 518 && memcmp(sectors + 512, ZINF_MAGIC, 4) == 0) {
        uint16_t v = (uint16_t)sectors[516] | ((uint16_t)sectors[517] << 8);
        if (v >= 5u) {
            version = v;
            found = 1;
        }
    }

    if (!found) return 1;

    if (udev_mode) {
        printf("ID_FS_TYPE=zinf\n");
        printf("ID_FS_VERSION=%u\n", (unsigned)version);
    } else {
        printf("zinf\n");
    }

    return 0;
}
