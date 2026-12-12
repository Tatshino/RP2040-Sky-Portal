#include <string.h>
#include "pico/stdlib.h"
#include "hardware/pio.h"
#include "hardware/flash.h"
#include "hardware/sync.h"
#include "hardware/clocks.h"
#include "hardware/structs/ioqspi.h"
#include "hardware/structs/sio.h"
#include "hardware/watchdog.h"
#include "tusb.h"
#include "disk.h"
#include "ws2812.pio.h"

/* ===== settings you can change ===== */
static const uint16_t test_ids[] = {16, 14};   /* blank figures, used when the drive is empty */
#define DRIVE_MAGIC 0x44524956

void disk_init(void); void disk_scan(void);
void disk_write(uint32_t addr, const uint8_t *data, uint32_t len);
static bool drive_mode = false;
static volatile bool go_portal = false;

/* ===== LED (WS2812 on GP16) ===== */
static void led(uint8_t r, uint8_t g, uint8_t b) {
    pio_sm_put_blocking(pio0, 0, ((uint32_t)g << 24) | ((uint32_t)r << 16) | ((uint32_t)b << 8));
}
static void led_init(void) {
    uint off = pio_add_program(pio0, &ws2812_program);
    pio_sm_config c = ws2812_program_get_default_config(off);
    pio_gpio_init(pio0, 16);
    pio_sm_set_consecutive_pindirs(pio0, 0, 16, 1, true);
    sm_config_set_sideset_pins(&c, 16);
    sm_config_set_out_shift(&c, false, true, 24);
    sm_config_set_clkdiv(&c, clock_get_hz(clk_sys) / 8000000.0f);
    pio_sm_init(pio0, 0, off, &c);
    pio_sm_set_enabled(pio0, 0, true);
}

/* ===== figures (0 and 1 = character or top + bottom, 2 = item) ===== */
static uint8_t fig[3][1024];
static int at_of[3], count = 1;         /* position in the roster */
static int item = -1;                    /* roster position of the item, -1 = none */
static bool dirty[3];
static absolute_time_t save_at;

static uint16_t crc16(const uint8_t *d, int n) {
    uint16_t c = 0xFFFF;
    while (n--) {
        c ^= *d++ << 8;
        for (int i = 0; i < 8; i++) c = c & 0x8000 ? (c << 1) ^ 0x1021 : c << 1;
    }
    return c;
}
static void make_blank(uint8_t *fig, uint16_t id) {   /* same layout Dolphin uses */
    memset(fig, 0, 1024);
    const uint8_t uid[4] = {0x54, 0x45, id & 0xFF, id >> 8};
    memcpy(fig, uid, 4);
    fig[4] = uid[0] ^ uid[1] ^ uid[2] ^ uid[3];
    fig[5] = 0x81; fig[6] = 0x01; fig[7] = 0x0F;
    for (int s = 0; s < 16; s++) {
        const uint8_t first[4] = {0x0F, 0x0F, 0x0F, 0x69}, rest[4] = {0x7F, 0x0F, 0x08, 0x69};
        memcpy(&fig[s * 64 + 0x36], s ? rest : first, 4);
    }
    fig[0x10] = id & 0xFF; fig[0x11] = id >> 8;
    uint16_t c = crc16(fig, 0x1E);
    fig[0x1E] = c & 0xFF; fig[0x1F] = c >> 8;
}
static int roster(void) { return file_count ? file_count : 2; }
static uint16_t id_at(int i) {
    if (!file_count) return test_ids[i];
    const uint8_t *d = disk_ptr(files[i].lba[0]);
    return d[0x10] | d[0x11] << 8;
}
/* Swap Force halves next to each other: bottoms are 1000-1999, tops 2000-2999 */
static bool halves(int i) {
    if (i < 0 || i + 1 >= roster()) return false;
    uint16_t a = id_at(i), b = id_at(i + 1);
    return a >= 1000 && a < 3000 && b >= 1000 && b < 3000 && a / 1000 != b / 1000;
}
/* magic items and adventure packs, told apart from characters by their ID */
static bool is_item(int i) {
    if (!file_count) return false;
    uint16_t id = id_at(i);
    return (id >= 200 && id < 400) || (id >= 3200 && id < 3220) || (id >= 3300 && id < 3400);
}
static bool occupied(int k) { return k < 2 ? k < count : item >= 0; }
static void read_fig(int k, int i) {
    at_of[k] = i;
    if (!file_count) { make_blank(fig[k], test_ids[i]); return; }
    memcpy(fig[k], disk_ptr(files[i].lba[0]), 512);
    memcpy(fig[k] + 512, disk_ptr(files[i].lba[1]), 512);
}
static void load(int i) {               /* i < 0: no characters on the drive */
    count = 0;
    if (i < 0) return;
    read_fig(0, i);
    count = 1;
    if (halves(i)) { read_fig(1, i + 1); count = 2; }
}
static void save(void) {                 /* game progress goes back into the file */
    for (int k = 0; k < 3; k++) {
        if (!dirty[k]) continue;
        if (file_count) {
            const fig_file *f = &files[at_of[k]];
            if (f->lba[1] == f->lba[0] + 1) disk_write(f->lba[0] * 512, fig[k], 1024);
            else {
                disk_write(f->lba[0] * 512, fig[k], 512);
                disk_write(f->lba[1] * 512, fig[k] + 512, 512);
            }
        }
        dirty[k] = false;
    }
}
static void show_colour(bool present) {  /* colour follows position in the roster */
    static const uint8_t c[8][3] = {{20,0,30}, {0,0,40}, {40,0,0}, {0,40,0},
                                    {30,20,0}, {0,30,30}, {40,10,0}, {20,20,20}};
    int d = present ? 1 : 8, s = at_of[0] % 8;
    led(c[s][0] / d, c[s][1] / d, c[s][2] / d);
}

/* ===== portal protocol ===== */
enum { REMOVED = 0, READY = 1, REMOVING = 2, ADDED = 3 };
static uint8_t st[3], next_st[3][2], qn[3];   /* state of each figure and what's coming */
static uint8_t counter = 0;
static bool active = false, present = true;
static uint8_t replies[16][32];
static volatile int head = 0, tail = 0;

static void reply(const uint8_t *d, int n) {
    int next = (head + 1) % 16;
    if (next == tail) return;
    memset(replies[head], 0, 32);
    memcpy(replies[head], d, n);
    head = next;
}
static void set_on(int k, bool on) {
    next_st[k][0] = on ? ADDED : REMOVING;
    next_st[k][1] = on ? READY : REMOVED;
    qn[k] = 2;
}
static void place(bool on) {             /* the character (or top + bottom) */
    present = on;
    for (int k = 0; k < count; k++) set_on(k, on);
    show_colour(on);
}

static void command(const uint8_t *c, int n) {
    if (n < 1 || n > 32) return;        /* longer packets are portal audio */
    uint8_t r[32] = {0};
    switch (c[0]) {
        case 'R':                       /* reset: deactivate */
            active = false;
            for (int k = 0; k < 3; k++) {
                if (qn[k]) { st[k] = next_st[k][1]; qn[k] = 0; }
                st[k] &= 1;             /* keep only "is on the portal" */
            }
            r[0] = 'R'; r[1] = 0x02; r[2] = 0x18; reply(r, 3); break;
        case 'A': {
            bool was = active;
            active = n > 1 && c[1];
            r[0] = 'A'; r[1] = active; r[2] = 0xFF; r[3] = 0x77; reply(r, 4);
            if (active && !was)
                for (int k = 0; k < 3; k++)
                    if (occupied(k) && (k == 2 || present)) set_on(k, true);
            break;
        }
        case 'Q': case 'W': {
            if (n < 3) return;
            int i = c[1] & 0x0F;
            bool ok = i < 3 && (st[i] & 1) && c[2] < 64;
            r[0] = c[0]; r[1] = ok ? 0x10 | i : i; r[2] = c[2];
            if (ok && c[0] == 'Q') memcpy(r + 3, fig[i] + c[2] * 16, 16);
            if (ok && c[0] == 'W' && n >= 19) {
                memcpy(fig[i] + c[2] * 16, c + 3, 16);
                dirty[i] = true; save_at = make_timeout_time_ms(1000);
            }
            reply(r, 19);
            break;
        }
        case 'J': r[0] = 'J'; reply(r, 1); break;
        case 'M': r[0] = 'M'; r[1] = n > 1 ? c[1] : 0; r[3] = 0x19; reply(r, 4); break;
    }
}

static void portal_task(void) {
    static absolute_time_t next;
    if (!tud_hid_ready()) return;
    if (tail != head) {
        if (tud_hid_report(0, replies[tail], 32)) tail = (tail + 1) % 16;
    } else if (time_reached(next)) {
        next = make_timeout_time_ms(20);
        uint8_t status = 0;
        for (int k = 0; k < 3; k++) {
            if (qn[k]) { st[k] = next_st[k][2 - qn[k]]; qn[k]--; }
            status |= st[k] << (2 * k);
        }
        uint8_t s[32] = {'S', status, 0, 0, 0, counter++, 1};   /* RPCS3 and KAOS always send 1 */
        tud_hid_report(0, s, 32);
    }
}

/* ===== USB descriptors: a Portal of Power, or a plain USB drive ===== */
static const tusb_desc_device_t drive_dev = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
    .bMaxPacketSize0 = 64, .idVendor = 0xCafe, .idProduct = 0x4058, .bcdDevice = 0x0100,
    .iManufacturer = 1, .iProduct = 2, .iSerialNumber = 3, .bNumConfigurations = 1};
static const uint8_t drive_cfg[] = {
    TUD_CONFIG_DESCRIPTOR(1, 1, 0, TUD_CONFIG_DESC_LEN + TUD_MSC_DESC_LEN, 0, 100),
    TUD_MSC_DESCRIPTOR(0, 0, 0x03, 0x83, 64)};
static const tusb_desc_device_t dev = {
    .bLength = sizeof(tusb_desc_device_t), .bDescriptorType = TUSB_DESC_DEVICE, .bcdUSB = 0x0200,
    .bMaxPacketSize0 = 64, .idVendor = 0x1430, .idProduct = 0x0150, .bcdDevice = 0x0100,
    .iManufacturer = 1, .iProduct = 2, .bNumConfigurations = 1};
static const uint8_t hid_desc[] = {      /* same 29 bytes as the KAOS emulator */
    0x06,0x00,0xFF, 0x09,0x01, 0xA1,0x01, 0x19,0x01, 0x29,0x40, 0x15,0x00, 0x26,0xFF,0x00,
    0x75,0x08, 0x95,0x20, 0x81,0x00, 0x19,0x01, 0x29,0xFF, 0x91,0x00, 0xC0};
static const uint8_t cfg[] = {
    9,2,0x29,0, 1,1,0,0x80,0xFA,                     /* configuration */
    9,4,0,0,2,3,0,0,0,                              /* HID interface */
    9,0x21,0x11,0x01,0,1,0x22,sizeof(hid_desc),0,   /* HID 1.11 */
    7,5,0x81,3,0x40,0,1,                            /* interrupt IN */
    7,5,0x02,3,0x40,0,1};                           /* interrupt OUT */
uint8_t const *tud_descriptor_device_cb(void) { return (uint8_t const *)(drive_mode ? &drive_dev : &dev); }
uint8_t const *tud_descriptor_configuration_cb(uint8_t i) { return drive_mode ? drive_cfg : cfg; }
uint8_t const *tud_hid_descriptor_report_cb(uint8_t i) { return hid_desc; }
uint16_t const *tud_descriptor_string_cb(uint8_t index, uint16_t lang) {
    static uint16_t out[33];
    int n = 1;
    if (index == 0) out[1] = 0x0409;
    else {
        const char *s = index == 1 ? (drive_mode ? "DIY" : "Activision")
                      : index == 2 ? (drive_mode ? "Figure Drive" : "Spyro Porta")
                      : index == 3 && drive_mode ? "123456" : NULL;
        if (!s) return NULL;
        for (n = 0; s[n]; n++) out[n + 1] = s[n];
    }
    out[0] = (TUSB_DESC_STRING << 8) | (2 * n + 2);
    return out;
}
uint16_t tud_hid_get_report_cb(uint8_t i, uint8_t id, hid_report_type_t t, uint8_t *b, uint16_t n) { return 0; }
void tud_hid_set_report_cb(uint8_t i, uint8_t id, hid_report_type_t t, uint8_t const *b, uint16_t n) {
    command(b, n);
}

/* ===== drive mode ===== */
static bool ejected = false;
void tud_msc_inquiry_cb(uint8_t l, uint8_t v[8], uint8_t p[16], uint8_t r[4]) {
    memcpy(v, "DIY     ", 8); memcpy(p, "Figure Drive    ", 16); memcpy(r, "1.0 ", 4);
}
bool tud_msc_test_unit_ready_cb(uint8_t l) {
    if (ejected) tud_msc_set_sense(l, SCSI_SENSE_NOT_READY, 0x3A, 0);
    return !ejected;
}
void tud_msc_capacity_cb(uint8_t l, uint32_t *n, uint16_t *size) { *n = DISK_SECTORS; *size = 512; }
bool tud_msc_is_writable_cb(uint8_t l) { return true; }
int32_t tud_msc_read10_cb(uint8_t l, uint32_t lba, uint32_t off, void *buf, uint32_t n) {
    if (lba * 512 + off + n > DISK_SECTORS * 512) return -1;
    memcpy(buf, disk_ptr(lba) + off, n);
    return n;
}
int32_t tud_msc_write10_cb(uint8_t l, uint32_t lba, uint32_t off, uint8_t *buf, uint32_t n) {
    if (lba * 512 + off + n > DISK_SECTORS * 512) return -1;
    disk_write(lba * 512 + off, buf, n);
    return n;
}
bool tud_msc_start_stop_cb(uint8_t l, uint8_t power, bool start, bool load_eject) {
    if (load_eject && !start) { ejected = true; go_portal = true; }   /* Windows "Eject" */
    return true;
}
int32_t tud_msc_scsi_cb(uint8_t l, uint8_t const cmd[16], void *buf, uint16_t n) {
    tud_msc_set_sense(l, SCSI_SENSE_ILLEGAL_REQUEST, 0x20, 0);
    return -1;
}
static void restart(bool drive) {
    watchdog_hw->scratch[0] = drive ? DRIVE_MAGIC : 0;
    watchdog_reboot(0, 0, drive ? 50 : 500);   /* give Windows time after an eject */
    while (true) tud_task();
}

/* ===== BOOT button ===== */
static bool __no_inline_not_in_flash_func(boot_pressed)(void) {
    uint32_t irq = save_and_disable_interrupts();
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_LOW << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    for (volatile int i = 0; i < 1000; ++i);
    bool down = !(sio_hw->gpio_hi_in & (1u << 1));
    hw_write_masked(&ioqspi_hw->io[1].ctrl, GPIO_OVERRIDE_NORMAL << IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_LSB,
                    IO_QSPI_GPIO_QSPI_SS_CTRL_OEOVER_BITS);
    restore_interrupts(irq);
    return down;
}

/* tap: next.  double tap: previous.  triple tap: next item (then none).
   hold 1 s and release: lift off / put back.  hold 3 s: drive mode */
static int swap_to = -1, item_to = -2;   /* -1 / -2 = nothing waiting */
static absolute_time_t swap_at, item_at, flash_end;
static bool flashing = false;

static void flash(uint8_t r, uint8_t g, uint8_t b) {
    led(r, g, b); flashing = true; flash_end = make_timeout_time_ms(400);
}
/* next character in direction dir, skipping items */
static int find_char(int from, int dir) {
    int n = roster();
    for (int k = 0; k < n; k++) {
        int i = ((from + dir * k) % n + n) % n;
        if (!is_item(i)) return i;
    }
    return -1;
}
static void step(int dir) {
    if (!count) return;
    int target = find_char(dir > 0 ? at_of[0] + count : at_of[0] - 1, dir);
    if (dir < 0 && halves(target - 1)) target--;
    save(); place(false);
    swap_to = target; swap_at = make_timeout_time_ms(500);
}
static void step_item(void) {
    int i = item + 1;
    while (i < roster() && !is_item(i)) i++;
    if (i >= roster()) i = -1;           /* past the last one: no item */
    if (i < 0 && item < 0) { flash(40, 0, 0); return; }   /* red: no items on the drive */
    save();
    if (item >= 0) set_on(2, false);
    item = -1;
    item_to = i; item_at = make_timeout_time_ms(500);
    flash(30, 30, 30);
}

static void button_task(void) {
    static absolute_time_t next, since, tap_end;
    static bool was = false, fired = false;
    static int taps = 0;
    if (swap_to >= 0 && time_reached(swap_at)) { save(); load(swap_to); place(true); swap_to = -1; }
    if (item_to != -2 && time_reached(item_at)) {
        if (item_to >= 0) { read_fig(2, item_to); item = item_to; set_on(2, true); }
        item_to = -2;
    }
    if (flashing && time_reached(flash_end)) { flashing = false; show_colour(present); }
    if (!time_reached(next)) return;
    next = make_timeout_time_ms(20);
    bool down = boot_pressed();
    int64_t ms = absolute_time_diff_us(since, get_absolute_time()) / 1000;
    if (down && !was) { since = get_absolute_time(); fired = false; }
    if (down && was && !fired && ms > 3000) {
        fired = true; save(); led(30, 30, 30);   /* white: let go now */
    }
    if (!down && was && fired) restart(true);
    if (!down && was && !fired) {
        if (ms > 1000) { taps = 0; if (swap_to < 0) place(!present); }
        else { taps++; tap_end = make_timeout_time_ms(350); }
    }
    if (taps && !down && time_reached(tap_end)) {
        if (swap_to < 0 && item_to == -2) {
            if (taps == 1) step(1);
            else if (taps == 2) step(-1);
            else step_item();
        }
        taps = 0;
    }
    was = down;
}

int main(void) {
    drive_mode = watchdog_hw->scratch[0] == DRIVE_MAGIC;
    watchdog_hw->scratch[0] = 0;         /* unplugging always returns to portal mode */
    led_init();
    disk_init();
    if (drive_mode) {
        led(30, 30, 30);                 /* white = drive mode */
        tusb_init();
        bool armed = false, pressed = false;
        while (true) {
            tud_task();
            if (go_portal) restart(false);
            static absolute_time_t next;
            if (time_reached(next)) {
                next = make_timeout_time_ms(50);
                bool down = boot_pressed();
                if (!down) { if (pressed) restart(false); armed = true; }
                else if (armed) pressed = true;
            }
        }
    }
    disk_scan();
    load(find_char(0, 1));
    show_colour(true);
    tusb_init();
    while (true) {
        tud_task();
        portal_task();
        button_task();
        if ((dirty[0] || dirty[1] || dirty[2]) && time_reached(save_at)) save();
    }
}
