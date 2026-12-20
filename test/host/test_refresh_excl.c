/* The REAL main/refresh.c on the host: its exclusive-section code (refresh_exclusive_begin / _begin_prep / _end on the
 * writer's side; excl_serve, excl_detach, excl_attach on the refresh task's side) and the media-change handling
 * (sd_inserted, sd_gone), against fake FreeRTOS / esp / usb_msc / sdcard / lcd_ui layers (stubs_refresh/) that record
 * every call in one ordered log. Every scenario asserts on that log, not only on the end state.
 *
 * How the task is driven without a scheduler and without touching refresh.c: the file is #included, so its statics are
 * visible and reset between scenarios; refresh_start() runs for real (the xTaskCreatePinnedToCore fake only stores a
 * handle, the task body never runs); xTaskNotifyGive(s_task), which excl_call uses to wake the task, runs excl_serve()
 * inline with the virtual clock. That is exactly what the task's loop does first on every wake-up
 * (`if (excl_serve(now)) continue;`), so the writer side blocks on the real semaphore protocol: the fake Take on an
 * empty semaphore does not block but fails the scenario (a missing Give would hang the target). vTaskDelay advances the
 * virtual clock, so the replug hold is real arithmetic. The writer's identity is the fake current-task handle. */
#include "t.h"
#include <stdarg.h>
#include <stdlib.h>
#include "../../main/refresh.c"

/* ---- the call log ---- */
static char g_log[4096];
static void L(const char *fmt, ...) {
    size_t n = strlen(g_log);
    va_list ap; va_start(ap, fmt);
    if (n) g_log[n++] = ' ';
    vsnprintf(g_log + n, sizeof g_log - n, fmt, ap);
    va_end(ap);
}
static void log_clear(void) { g_log[0] = 0; }

/* ---- virtual clock and fake state ---- */
static uint32_t g_now_ms;
int64_t esp_timer_get_time(void) { return (int64_t)g_now_ms * 1000; }
static uint32_t g_vbus_off_at, g_vbus_on_at;
static bool     g_vbus_on_state;               /* what the bus is doing now */

static uint32_t g_last_write, g_last_read, g_read_burst, g_inflight;
static bool     g_released, g_present, g_mount_ok;
static uint32_t g_serial;
static esp_err_t g_remount[8];                 /* results handed out in order; exhausted = ESP_OK */
static int g_remount_n, g_remount_i;
static card_vol_t g_vol = { 2048, 1000 };
static bool g_vol_null;
static int g_starved;

uint32_t usb_msc_last_write_ms(void) { return g_last_write; }
uint32_t usb_msc_last_read_ms(void) { return g_last_read; }
uint32_t usb_msc_read_burst_start_ms(void) { return g_read_burst; }
bool     usb_msc_host_released(void) { return g_released; }
void usb_msc_set_state(msc_state_t s) { L(s == MSC_READY ? "st:READY" : s == MSC_BUSY ? "st:BUSY" : "st:NO_MEDIUM"); }
void usb_msc_set_volume(const card_vol_t *v) { L(v ? "vol" : "vol:null"); }
void usb_msc_media_changed(void) { L("media_changed"); }
/* D7: the shape follows the pairing window; not logged (the sequences below are about the bus) */
static bool g_window, g_want_cdc, g_cdc;
bool applink_window_is_open(void) { return g_window; }
bool usb_msc_set_shape(bool cdc) { g_want_cdc = cdc; return cdc; }
bool usb_msc_cdc_on(void) { return g_cdc; }
void usb_msc_vbus(bool on) {
    L(on ? "vbus1" : "vbus0");
    if (on) g_vbus_on_at = g_now_ms; else g_vbus_off_at = g_now_ms;
    g_vbus_on_state = on;
    if (on) g_cdc = g_want_cdc;                        /* the descriptor swap, just before the bus comes back */
}
esp_err_t sdcard_mount(void) { L("mount"); return g_mount_ok ? ESP_OK : ESP_FAIL; }
void sdcard_unmount(void) { L("unmount"); }
esp_err_t sdcard_remount(void) {
    L("remount");
    return g_remount_i < g_remount_n ? g_remount[g_remount_i++] : ESP_OK;
}
bool sdcard_present(void) { L("present"); return g_present; }
const card_vol_t *sdcard_volume(void) { return g_vol_null ? NULL : &g_vol; }
uint32_t sdcard_volume_serial(void) { return g_serial; }
const char *sdcard_ff_drive(void) { return "0:"; }
void sdcard_lock(void) {}
void sdcard_unlock(void) {}
void lcd_ui_set_busy(uint8_t b) { L("busy:%u", (unsigned)b); }
void lcd_ui_set_card_read_only(bool ro) { L(ro ? "ro1" : "ro0"); }
void card_prep_poll(void) {}
void card_prep_classify_mounted(void) {}
void stack_mark(const char *where) { (void)where; }
void fsio_set_root(const char *drive) { (void)drive; }
int fs_recover(void) { L("recover"); return FS_OK; }
int fs_probe_writable(void) { L("probe"); return FS_OK; }
int fs_mkdir_at_mount(const char *rel) { (void)rel; L("mkdir"); return FS_OK; }
uint32_t fs_inflight(void) { return g_inflight; }
esp_err_t esp_vfs_fat_info(const char *p, uint64_t *t, uint64_t *f) { (void)p; *t = *f = 0; return ESP_OK; }

/* fake FreeRTOS */
struct ft_sem { int n; };
struct ft_task { int id; };
static struct ft_task g_refresh_task = { 100 }, g_writer_a = { 1 }, g_writer_b = { 2 };
static TaskHandle_t g_cur = &g_writer_a;
SemaphoreHandle_t xSemaphoreCreateBinary(void) { return calloc(1, sizeof(struct ft_sem)); }
BaseType_t xSemaphoreGive(SemaphoreHandle_t s) { s->n++; return 1; }
BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t t) {
    (void)t;
    if (s->n <= 0) { g_starved++; return 0; }
    s->n--; return 1;
}
BaseType_t xTaskCreatePinnedToCore(TaskFunction_t fn, const char *name, uint32_t stack, void *arg, int prio,
                                   TaskHandle_t *out, int core) {
    (void)fn; (void)name; (void)stack; (void)arg; (void)prio; (void)core;
    *out = &g_refresh_task;                    /* the body is never run: the test calls excl_serve() */
    return 1;
}
TaskHandle_t xTaskGetCurrentTaskHandle(void) { return g_cur; }
BaseType_t xTaskNotifyGive(TaskHandle_t t) { (void)t; excl_serve(now_ms()); return 1; }
uint32_t ulTaskNotifyTake(BaseType_t c, TickType_t t) { (void)c; (void)t; return 0; }
void vTaskDelay(TickType_t ticks) { L("delay:%u", (unsigned)ticks); g_now_ms += ticks; }

/* ---- scenario plumbing ---- */
#define SERIAL_A 0x1111u
#define SERIAL_B 0x2222u
static void reset(void) {
    log_clear();
    g_now_ms = 100000; g_vbus_off_at = g_vbus_on_at = 0; g_vbus_on_state = true;
    g_last_write = g_last_read = g_read_burst = g_inflight = 0;
    g_window = g_want_cdc = g_cdc = false;
    g_released = false; g_present = true; g_mount_ok = true; g_vol_null = false; g_serial = SERIAL_A;
    g_remount_n = g_remount_i = 0; g_starved = 0;
    g_cur = &g_writer_a;
    static bool started;
    if (!started) { started = true; refresh_start(NULL); }   /* the real one: semaphore + (fake) task create */
    while (xSemaphoreTake(s_excl_done, 0)) {}
    g_starved = 0;
    s_excl_req = EXCL_NONE; s_excl_res = 0; s_excl_active = false; s_excl_since = 0;
    s_writer.owner = 0; s_writer.depth = 0;
    s_sd_ok = true; s_fs_ok = true; s_serial = SERIAL_A; s_generation = 0;
    s_last_replug_ms = s_last_remount_ms = 0;
    s_count_due = false;
}
static void fail_remounts(int n) {          /* the first n remount calls fail */
    for (int i = 0; i < n; i++) g_remount[i] = ESP_FAIL;
    g_remount_n = n;
}
static const char *last_vbus(void) {              /* the last VBUS call in the log */
    const char *p = NULL, *q = g_log;
    while ((q = strstr(q, "vbus"))) { p = q; q += 4; }
    return p ? p : "";
}
/* The invariant behind every path: whatever happened, the bus is on again and the last VBUS call says so. */
static void check_vbus_back(void) {
    T_CHECK(g_vbus_on_state);
    T_CHECK(!*last_vbus() || !strncmp(last_vbus(), "vbus1", 5));   /* no VBUS call at all = never touched */
    T_EQ_INT(g_starved, 0);
}
#define WRITER_A ((uint32_t)(uintptr_t)&g_writer_a)
#define LOG_IS(s) T_EQ_STR(g_log, s)

/* (1) the host wrote a second ago: refused, nothing touched */
static void test_begin_host_busy(void) {
    reset();
    g_last_write = g_now_ms - 1000;
    T_EQ_INT(refresh_exclusive_begin(), DG_BUSY_HOST);
    LOG_IS("");                                        /* VBUS never touched, no state change, no remount */
    T_EQ_INT(s_writer.owner, 0);                       /* the token was given back */
    T_CHECK(!s_excl_active);
    T_EQ_INT(refresh_generation(), 0);
    check_vbus_back();
    /* the same, for a host that reads in a burst */
    reset();
    g_last_read = g_now_ms - 10; g_read_burst = g_now_ms - 500;
    T_EQ_INT(refresh_exclusive_begin(), DG_BUSY_HOST);
    LOG_IS("");
    /* a host that ejected the disk is let go of at once, even right after a write */
    reset();
    g_last_write = g_now_ms - 100; g_released = true;
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    refresh_exclusive_end();
    check_vbus_back();
}

/* (2) quiet host: detach, then re-attach after the hold */
static void test_begin_end_quiet(void) {
    reset();
    g_last_write = g_now_ms - 5000;
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    LOG_IS("st:BUSY vbus0 busy:1 remount");            /* state first, then the bus, LCD, then the FAT re-read */
    T_CHECK(!g_vbus_on_state);
    T_CHECK(s_excl_active);
    T_EQ_INT(s_writer.owner, WRITER_A);
    T_EQ_INT(refresh_generation(), 0);
    log_clear();
    g_now_ms += 120;                                   /* the writer's work */
    refresh_exclusive_end();
    LOG_IS("remount delay:380 st:READY vbus1 busy:0");  /* hold 500 ms in total from VBUS off */
    T_CHECK(g_vbus_on_at - g_vbus_off_at >= RP_REPLUG_HOLD_MS);
    T_EQ_INT(refresh_generation(), 1);
    T_CHECK(!s_excl_active);
    T_EQ_INT(s_writer.owner, 0);
    T_CHECK(s_count_due);
    check_vbus_back();

    /* a long section: no extra wait */
    reset();
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    log_clear();
    g_now_ms += 2000;
    refresh_exclusive_end();
    LOG_IS("remount st:READY vbus1 busy:0");
    check_vbus_back();

    /* an instant section: the full hold */
    reset();
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    log_clear();
    refresh_exclusive_end();
    LOG_IS("remount delay:500 st:READY vbus1 busy:0");
    T_CHECK(g_vbus_on_at - g_vbus_off_at >= 500);
}

/* (3) nested begin by the same writer: one detach, one attach */
/* D7: a send-time detach is also a window-shape cycle: the shape is chosen from the window each time the bus goes down. */
static void test_shape_rides_the_detach(void) {
    reset();
    g_window = true; g_want_cdc = false;
    g_last_write = g_now_ms - 5000;
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    T_CHECK(g_want_cdc);                               /* window open: the bus came back as MSC + CDC */
    refresh_exclusive_end();
    g_window = false;
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    T_CHECK(!g_want_cdc);                              /* window closed: MSC only */
    refresh_exclusive_end();
}
/* The per-tick shape switch (refresh.c shape_tick): window open -> composite is scheduled and applied under the gate;
 * window closed -> MSC only; gate closed -> nothing until it opens; no mismatch -> nothing; and the one replug also
 * serves a pending forced refresh. */
static void test_shape_tick(void) {
    reset();
    shape_tick(g_now_ms);
    LOG_IS(""); T_CHECK(!g_cdc);                       /* no mismatch: no disconnect */
    g_window = true; g_last_write = g_now_ms - 500;    /* the machine wrote 0.5 s ago: the gate says wait */
    shape_tick(g_now_ms);
    LOG_IS(""); T_CHECK(!g_cdc);
    g_now_ms += 3000;                                  /* quiet for 3 s: the gate opens */
    shape_tick(g_now_ms);
    LOG_IS("vbus0 delay:500 vbus1"); T_CHECK(g_cdc);    /* one disconnect, composite back */
    log_clear();
    shape_tick(g_now_ms);
    LOG_IS("");                                        /* applied: nothing more */
    g_window = false; g_last_read = g_read_burst = g_now_ms - 100; log_clear();    /* closing while the host reads: wait */
    shape_tick(g_now_ms);
    LOG_IS(""); T_CHECK(g_cdc);
    g_now_ms += 1500;
    s_forced_req_ms = g_now_ms;                        /* a short press: forced refresh pending as well */
    shape_tick(g_now_ms);
    T_CHECK(!g_cdc); T_EQ_INT(s_forced_req_ms, 0);     /* MSC only again, and the forced request is served by it */
    T_EQ_INT(strstr(g_log, "vbus0") != NULL, 1);
}
static void test_nested(void) {
    reset();
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);        /* a nested step of the same task */
    T_EQ_INT(s_writer.depth, 2);
    LOG_IS("st:BUSY vbus0 busy:1 remount");            /* still only the one detach */
    log_clear();
    refresh_exclusive_end();                           /* inner end: nothing happens to the bus */
    LOG_IS("");
    T_EQ_INT(s_writer.depth, 1);
    T_CHECK(!g_vbus_on_state);
    T_EQ_INT(refresh_generation(), 0);
    refresh_exclusive_end();                           /* outermost */
    LOG_IS("remount delay:500 st:READY vbus1 busy:0");
    T_EQ_INT(refresh_generation(), 1);
    T_EQ_INT(s_writer.owner, 0);
    check_vbus_back();
    /* the nested prep after a plain begin is also just a step */
    reset();
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    log_clear();
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_GO);
    LOG_IS("");
    refresh_exclusive_end(); refresh_exclusive_end();
    check_vbus_back();
}

/* (4) a second writer while one holds */
static void test_second_writer(void) {
    reset();
    g_cur = &g_writer_a;
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    log_clear();
    g_cur = &g_writer_b;
    T_EQ_INT(refresh_exclusive_begin(), DG_BUSY_WRITER);
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_BUSY_WRITER);
    LOG_IS("");                                        /* the refusal never reaches the refresh task */
    T_EQ_INT(s_writer.owner, WRITER_A);
    T_EQ_INT(s_writer.depth, 1);
    refresh_exclusive_end();                           /* b never held it: must not attach, must not free it */
    LOG_IS("");
    T_EQ_INT(s_writer.owner, WRITER_A);
    T_CHECK(!g_vbus_on_state);
    g_cur = &g_writer_a;
    refresh_exclusive_end();
    LOG_IS("remount delay:500 st:READY vbus1 busy:0");
    check_vbus_back();
    g_cur = &g_writer_b;                               /* free again: b gets in */
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    refresh_exclusive_end();
    check_vbus_back();
}

/* (5) the re-mount fails at the detach: the disk is given back */
static void test_detach_remount_fails(void) {
    reset();                                           /* card still in the slot: the volume is broken */
    fail_remounts(1);
    T_EQ_INT(refresh_exclusive_begin(), DG_BUSY_STICK);
    LOG_IS("st:BUSY vbus0 busy:1 remount present delay:500 st:READY vbus1 busy:0");
    T_CHECK(!s_fs_ok);
    T_CHECK(s_sd_ok);                                  /* broken, not gone */
    T_CHECK(!s_excl_active);
    T_EQ_INT(s_writer.owner, 0);
    T_EQ_INT(refresh_generation(), 0);
    T_CHECK(g_vbus_on_at - g_vbus_off_at >= 500);
    check_vbus_back();

    reset();                                           /* card gone */
    fail_remounts(1); g_present = false;
    T_EQ_INT(refresh_exclusive_begin(), DG_BUSY_STICK);
    LOG_IS("st:BUSY vbus0 busy:1 remount present ro0 st:NO_MEDIUM vol:null unmount delay:500 st:NO_MEDIUM vbus1 busy:0");
    T_CHECK(!s_sd_ok);
    T_CHECK(!s_fs_ok);
    T_EQ_INT(s_serial, 0);
    T_EQ_INT(s_writer.owner, 0);
    check_vbus_back();

    reset();                                           /* the next section refuses: no disk / volume not usable */
    s_fs_ok = false;
    T_EQ_INT(refresh_exclusive_begin(), DG_NO_DISK);
    LOG_IS("");
}

/* (6) the re-mount fails at the attach */
static void test_attach_remount_fails(void) {
    reset();                                           /* card gone: MSC_NO_MEDIUM must precede VBUS on */
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    log_clear();
    fail_remounts(1); g_present = false;
    refresh_exclusive_end();
    LOG_IS("remount present ro0 st:NO_MEDIUM vol:null unmount delay:500 st:NO_MEDIUM vbus1 busy:0");
    T_CHECK(strstr(g_log, "st:NO_MEDIUM") < strstr(g_log, "vbus1"));
    T_CHECK(!strstr(g_log, "st:READY"));
    T_CHECK(!s_sd_ok);
    T_EQ_INT(refresh_generation(), 1);
    T_EQ_INT(s_writer.owner, 0);
    check_vbus_back();

    reset();                                           /* card still there, volume broken: the host still sees it */
    T_EQ_INT(refresh_exclusive_begin(), DG_GO);
    log_clear();
    fail_remounts(1);
    refresh_exclusive_end();
    LOG_IS("remount present delay:500 st:READY vbus1 busy:0");
    T_CHECK(s_sd_ok);
    T_CHECK(!s_fs_ok);
    check_vbus_back();

    reset();                                           /* a recovered volume after a broken one is usable again */
    s_fs_ok = false;
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_GO);
    log_clear();
    refresh_exclusive_end();
    LOG_IS("remount delay:500 st:READY vbus1 busy:0");
    T_CHECK(s_fs_ok);
    check_vbus_back();
}

/* (7) card preparation */
static void test_prep(void) {
    reset();
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_GO);
    LOG_IS("st:BUSY vbus0 busy:2 remount");            /* re-mounted and counted: only a card without files is prepared (S5) */
    log_clear();
    g_serial = SERIAL_B;                               /* the section wrote a new volume */
    refresh_exclusive_end();
    LOG_IS("remount media_changed delay:500 st:READY vbus1 busy:0");
    T_EQ_INT(s_serial, SERIAL_B);                      /* the presence poll must not take it for a swap */
    check_vbus_back();

    reset();                                           /* same volume: no media change */
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_GO);
    log_clear();
    refresh_exclusive_end();
    LOG_IS("remount delay:500 st:READY vbus1 busy:0");

    reset();                                           /* prep refused when the host wrote just now, like a plain begin */
    g_last_write = g_now_ms - 500;
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_BUSY_HOST);
    LOG_IS("");
    reset();                                           /* prep needs a card in the slot, not a usable volume */
    s_sd_ok = false;
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_NO_DISK);
    LOG_IS("");
    reset();                                           /* a web stream holding a FIL refuses both */
    g_inflight = 1;
    T_EQ_INT(refresh_exclusive_begin(), DG_BUSY_STICK);
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_BUSY_STICK);
    LOG_IS("");
}

/* never-block guards */
static void test_guards(void) {
    reset();                                           /* the refresh task asking itself would wait for itself */
    g_cur = &g_refresh_task;
    T_EQ_INT(refresh_exclusive_begin(), DG_BUSY_STICK);
    LOG_IS("");
    T_EQ_INT(s_writer.owner, 0);
    reset();                                           /* end without a begin: nothing happens */
    refresh_exclusive_end();
    LOG_IS("");
    T_EQ_INT(s_writer.owner, 0);
    reset();                                           /* a stray attach request while no section is open is a no-op */
    s_excl_req = EXCL_ATTACH;
    T_CHECK(!excl_serve(now_ms()));
    LOG_IS("");
    T_EQ_INT(s_excl_res, DG_GO);
    T_EQ_INT(s_excl_req, EXCL_NONE);
}

/* media changes: sd_inserted / sd_gone */
static void test_sd_inserted(void) {
    reset();
    s_sd_ok = false; s_fs_ok = false; s_serial = 0;
    g_serial = 0x3333;
    T_CHECK(sd_inserted());
    /* mount, the card's own recovery and write probe, THEN the unit attention and volume, READY, THEN the bus cycle */
    LOG_IS("mount recover probe ro0 mkdir mkdir media_changed vol st:READY vbus0 delay:500 vbus1");
    T_CHECK(s_sd_ok); T_CHECK(s_fs_ok);
    T_EQ_INT(s_serial, 0x3333);
    T_EQ_INT(refresh_generation(), 1);
    T_CHECK(g_vbus_on_at - g_vbus_off_at >= 500);
    check_vbus_back();

    reset();                                           /* mount fails: the host is told nothing */
    s_sd_ok = false; g_mount_ok = false;
    T_CHECK(!sd_inserted());
    LOG_IS("mount");
    T_CHECK(!s_sd_ok);

    reset();                                           /* mounted without a volume window: unmounted again */
    s_sd_ok = false; g_vol_null = true;
    T_CHECK(!sd_inserted());
    LOG_IS("mount recover probe ro0 mkdir mkdir unmount");
    T_CHECK(!strstr(g_log, "media_changed"));
}

static void test_sd_gone(void) {
    reset();
    sd_gone();
    LOG_IS("ro0 st:NO_MEDIUM vol:null unmount");       /* state first so new reads bounce, then the unmount */
    T_CHECK(!s_sd_ok); T_CHECK(!s_fs_ok);
    T_EQ_INT(s_serial, 0);
    /* gone, then back in: the unit attention comes with the insert */
    log_clear();
    T_CHECK(sd_inserted());
    T_CHECK(strstr(g_log, "media_changed") != NULL);
    check_vbus_back();
}

/* review-4 S5: card preparation formats only a card with no user file. Its claim re-mounts a usable volume and counts
 * it with the host away (card_prep.c refuses on files > 0); a re-mount that fails (a card swapped a moment ago, not
 * initialised yet) gives the disk back and refuses. A broken volume is not re-mounted (nothing readable to keep). */
static void test_prep_counts_the_card(void) {
    reset();
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_GO);
    T_CHECK(strstr(g_log, "vbus0") && strstr(g_log, "remount"));
    refresh_exclusive_end();
    check_vbus_back();
    reset();
    fail_remounts(1);
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_BUSY_STICK);
    check_vbus_back();
    reset();
    s_fs_ok = false;
    T_EQ_INT(refresh_exclusive_begin_prep(), DG_GO);
    T_CHECK(!strstr(g_log, "remount"));
    refresh_exclusive_end();
    check_vbus_back();
}

int main(void) {
    T_RUN(test_prep_counts_the_card);
    T_RUN(test_shape_rides_the_detach);
    T_RUN(test_shape_tick);
    T_RUN(test_begin_host_busy);
    T_RUN(test_begin_end_quiet);
    T_RUN(test_nested);
    T_RUN(test_second_writer);
    T_RUN(test_detach_remount_fails);
    T_RUN(test_attach_remount_fails);
    T_RUN(test_prep);
    T_RUN(test_guards);
    T_RUN(test_sd_inserted);
    T_RUN(test_sd_gone);
    T_DONE();
}
