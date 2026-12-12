/* 1.5 MB drive in flash: the last 1.5 MB of the chip */
#define DISK_OFFSET  (512 * 1024)
#define DISK_SECTORS 3072
#define MAX_FIGS     200

typedef struct { char name[11]; uint16_t lba[2]; } fig_file;
extern fig_file files[MAX_FIGS];
extern int file_count;

static inline const uint8_t *disk_ptr(uint32_t lba) {
    return (const uint8_t *)(XIP_BASE + DISK_OFFSET + lba * 512);
}
