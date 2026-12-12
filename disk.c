#include <string.h>
#include <stdint.h>
#include <stdbool.h>
#include "pico/stdlib.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "disk.h"

fig_file files[MAX_FIGS];
int file_count;

static uint16_t crc16(const uint8_t *d, int n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= *d++ << 8;
        for (int i = 0; i < 8; i++) c = c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1;
    }
    return c;
}
static bool valid(const uint8_t *d) {
    uint16_t c = crc16(d, 0x1E);
    return d[0x1E] == (c & 0xFF) && d[0x1F] == c >> 8;
}

/* write any bytes to the drive (erases only the 4 KB blocks that change) */
void disk_write(uint32_t addr, const uint8_t *data, uint32_t len) {
    static uint8_t block[FLASH_SECTOR_SIZE];
    while (len) {
        uint32_t base = addr & ~(FLASH_SECTOR_SIZE - 1u), off = addr - base;
        uint32_t n = FLASH_SECTOR_SIZE - off;
        if (n > len) n = len;
        memcpy(block, (const void *)(XIP_BASE + DISK_OFFSET + base), sizeof block);
        if (memcmp(block + off, data, n)) {
            memcpy(block + off, data, n);
            uint32_t irq = save_and_disable_interrupts();
            flash_range_erase(DISK_OFFSET + base, sizeof block);
            flash_range_program(DISK_OFFSET + base, block, sizeof block);
            restore_interrupts(irq);
        }
        addr += n; data += n; len -= n;
    }
}

static uint16_t u16(const uint8_t *p) { return p[0] | p[1] << 8; }
static bool formatted(void) {
    const uint8_t *b = disk_ptr(0);
    return b[510] == 0x55 && b[511] == 0xAA && u16(b + 11) == 512 && b[13];
}

/* first boot: make an empty FAT12 drive, keeping figures saved by the old firmware */
void disk_init(void) {
    if (formatted()) return;
    static uint8_t old[8][1024];
    int kept[8], n = 0;
    for (int s = 0; s < 8; s++) {
        const uint8_t *p = (const uint8_t *)(XIP_BASE + 1024 * 1024 + s * 4096);
        if (valid(p)) { memcpy(old[n], p, 1024); kept[n++] = s; }
    }
    static uint8_t meta[40 * 512];          /* boot + FAT + root folder */
    static const uint8_t boot[] = {0xEB,0x3C,0x90,'M','S','D','O','S','5','.','0',
        0,2, 8, 6,0, 1, 0,2, DISK_SECTORS & 0xFF, DISK_SECTORS >> 8, 0xF8, 2,0, 1,0, 1,0,
        0,0,0,0, 0,0,0,0, 0x80,0,0x29, 0x78,0x56,0x34,0x12,
        'S','K','Y','L','A','N','D','E','R','S',' ', 'F','A','T','1','2',' ',' ',' '};
    memset(meta, 0, sizeof meta);
    memcpy(meta, boot, sizeof boot);
    meta[510] = 0x55; meta[511] = 0xAA;
    uint8_t *fat = meta + 6 * 512, *root = meta + 8 * 512;
    fat[0] = 0xF8; fat[1] = 0xFF; fat[2] = 0xFF;
    memcpy(root, "SKYLANDERS ", 11); root[11] = 0x08;
    for (int i = 0; i < n; i++) {
        int c = 2 + i, off = c * 3 / 2;
        if (c & 1) { fat[off] |= 0xF0; fat[off + 1] = 0xFF; }
        else       { fat[off] = 0xFF;  fat[off + 1] |= 0x0F; }
        uint8_t *e = root + 32 * (i + 1);
        memcpy(e, "SLOT0   BIN", 11); e[4] = '1' + kept[i];
        e[11] = 0x20; e[26] = c; e[29] = 4;   /* size 0x400 */
        disk_write((40 + i * 8) * 512, old[i], 1024);
    }
    disk_write(0, meta, sizeof meta);
}

/* list every 1024-byte figure file in the top folder, sorted by name */
void disk_scan(void) {
    file_count = 0;
    if (!formatted()) return;
    const uint8_t *b = disk_ptr(0);
    uint32_t spc = b[13], res = u16(b + 14), nfat = b[16], ents = u16(b + 17), spf = u16(b + 22);
    uint32_t root = res + nfat * spf, data = root + (ents * 32 + 511) / 512;
    if (!spf || data >= DISK_SECTORS) return;
    const uint8_t *fat = disk_ptr(res), *dir = disk_ptr(root);
    for (uint32_t i = 0; i < ents && file_count < MAX_FIGS; i++) {
        const uint8_t *e = dir + i * 32;
        if (!e[0]) break;
        if (e[0] == 0xE5 || (e[11] & 0x1E)) continue;          /* deleted, folder, hidden */
        if (memcmp(e + 8, "BIN", 3) && memcmp(e + 8, "SKY", 3) && memcmp(e + 8, "DMP", 3) &&
            memcmp(e + 8, "DUM", 3)) continue;
        if (u16(e + 28) != 1024 || u16(e + 30)) continue;
        uint32_t c = u16(e + 26);
        if (c < 2) continue;
        uint32_t first = data + (c - 2) * spc, second = first + 1;
        if (spc == 1) {                                        /* follow the FAT chain */
            uint16_t v = u16(fat + c * 3 / 2);
            uint32_t next = c & 1 ? v >> 4 : v & 0xFFF;
            if (next < 2) continue;
            second = data + next - 2;
        }
        if (first >= DISK_SECTORS || second >= DISK_SECTORS || !valid(disk_ptr(first))) continue;
        int at = file_count++;
        while (at && memcmp(files[at - 1].name, e, 11) > 0) { files[at] = files[at - 1]; at--; }
        memcpy(files[at].name, e, 11);
        files[at].lba[0] = first; files[at].lba[1] = second;
    }
}
