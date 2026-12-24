/*
 * Scenarios for the display firmware: the real UIBuilder, Telltales,
 * TelemetryStore and ConfigManager, on LVGL, on the PC.
 *
 * Each scenario runs in its own process (run.py), so every one starts from a
 * fresh LVGL, filesystem and clock.
 */
#include <Arduino.h>
#include <ArduinoJson.h>
#include <lvgl.h>

#include <functional>
#include <map>
#include <string>
#include <vector>

#include "DNSServer.h"
#include "DisplayManager.h"
#include "FS.h"
#include "LittleFS.h"
#include "WebServer.h"
#include "WiFi.h"
#include "host.h"

// White-box access to the singletons' state, for checks only.
#define private public
#define protected public
#include "ConfigManager.h"
#include "TelemetryStore.h"
#include "Telltales.h"
#include "UIBuilder.h"
#undef private
#undef protected

#include "HardwareConfig.h"
#include "MasterPacket.h"
#include "Palette.h"

using host::car;
using host::run;

static const bool ROUND = LCD_WIDTH == LCD_HEIGHT;

/* ─────────────────────────────── checks ────────────────────────────────── */

static std::vector<std::string> g_fail;
#define CHECK(c, ...)                                                          \
    do {                                                                       \
        if (!(c)) {                                                            \
            char _b[400];                                                      \
            snprintf(_b, sizeof _b, __VA_ARGS__);                              \
            g_fail.push_back("line " + std::to_string(__LINE__) + ": " + _b);  \
        }                                                                      \
    } while (0)

static std::string env(const char *k, const char *d = "") {
    const char *v = getenv(k);
    return v ? v : d;
}
static std::string readFile(const std::string &path) {
    FILE *f = fopen(path.c_str(), "rb");
    if (!f) { printf("cannot read %s\n", path.c_str()); exit(3); }
    std::string s;
    char b[4096];
    size_t n;
    while ((n = fread(b, 1, sizeof b, f)) > 0) s.append(b, n);
    fclose(f);
    return s;
}
static void shot(const std::string &name) {
    host::screenshot(env("SHOT_DIR", ".") + "/" + name + ".png");
}

/** Print and return the LVGL heap: measured here, estimated for the device. */
static host::HeapReport heapLine(const char *when) {
    const host::HeapReport h = host::heapReport();
    printf("    LVGL heap %s: device ~%zu B used, ~%zu B peak of %zu (%zu objects); "
           "PC %zu used, model %zu (%.0f%% seen)\n",
           when, h.targetUsed, h.targetPeak, h.budget, h.objects, h.pcUsed, h.pcModel,
           h.pcUsed ? 100.0 * (h.pcModel + h.baseline64) / h.pcUsed : 0.0);
    return h;
}

/* ─────────────────────────────── setup ─────────────────────────────────── */

/** The project's shipped layout, as a document to adjust. */
static JsonDocument shippedLayout() {
    JsonDocument d;
    deserializeJson(d, readFile(env("PROJECT_DIR") + "/data/layout.json"));
    // A captured touch calibration, as a configured device has: without one
    // the cluster boots into the calibration wizard.
    JsonObject tc = d["global"]["touch_cal"].to<JsonObject>();
    tc["valid"] = true;
    return d;
}

/** Boot the firmware the way main.cpp does, from this layout. */
static void boot(JsonDocument &layout) {
    std::string text;
    serializeJson(layout, text);
    hostfs::files["/layout.json"] = text;
    host::lvglInit();
    Config.begin();
    Telemetry.begin(Config.emaAlpha(), Config.staleMs());
    UI.begin();
    UI.startupSweep();
    run(2500);                            // sweep over, first frames drawn
}
static void boot() { JsonDocument d = shippedLayout(); boot(d); }

static int screenOf(const char *type) {
    JsonArray s = Config.layout()["screens"].as<JsonArray>();
    for (size_t i = 0; i < s.size(); i++)
        if (!strcmp(s[i]["type"] | "", type)) return (int)i;
    return -1;
}
static void gotoScreen(int idx) {
    for (int guard = 0; guard < 20 && (int)UI._active != idx; guard++) {
        UI.nextScreen();
        run(400);
    }
}
static void gotoType(const char *type) { gotoScreen(screenOf(type)); }
/** A screen that is neither the dash nor diagnostics, for the strip. */
static void gotoPlain() {
    JsonArray s = Config.layout()["screens"].as<JsonArray>();
    for (size_t i = 0; i < s.size(); i++) {
        const char *t = s[i]["type"] | "";
        if (strcmp(t, "dash") && strcmp(t, "diag")) { gotoScreen((int)i); return; }
    }
}

static const Lamp &lamp(const char *key) {
    const int i = UI._lamps.find(key);
    if (i < 0) { printf("no lamp %s\n", key); exit(3); }
    return UI._lamps[(size_t)i];
}
static bool alertShown() { return UI._alertShown; }
static std::string alertName() { return lv_label_get_text(UI._alertName); }
[[maybe_unused]] static std::string alertValue() { return lv_label_get_text(UI._alertValue); }
[[maybe_unused]] static std::string alertDetail() { return lv_label_get_text(UI._alertDetail); }
static bool alertIsLamp(const char *key) {
    return UI._alertShown && UI._alertKey == (ALERT_LAMP_KEY | (uint32_t)UI._lamps.find(key));
}
static bool hidden(lv_obj_t *o) { return lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN); }

static void engineOn() { car.set(METRIC_ID_RPM, 850); car.set(METRIC_ID_SPEED, 0); }

/** The shipped layout with no screen coming up by itself (the parking screen
 *  does in reverse): for checks of another screen's readouts in reverse. */
static JsonDocument noAutoScreens() {
    JsonDocument d = shippedLayout();
    for (JsonObject sc : d["screens"].as<JsonArray>()) {
        sc.remove("show_when");
        sc.remove("back_after_s");
        sc.remove("back_now_when");
    }
    return d;
}

/* ───────────────────────────── scenarios ───────────────────────────────── */

static std::map<std::string, std::function<void()>> &registry() {
    static std::map<std::string, std::function<void()>> r;
    return r;
}
struct Reg { Reg(const char *n, std::function<void()> f) { registry()[n] = f; } };
#define SCENARIO(name) \
    static void sc_##name(); static Reg reg_##name(#name, sc_##name); static void sc_##name()

/* ─────────────────────────── from the code review ──────────────────────── */

/* LVGL's meter and chart work in whole numbers. A dial or a trend of a small
 * fractional range - boost in bar, the battery in volts - must still move in
 * fine steps: measured here as where the needle and the last point sit within
 * their own scale, whatever units the widget runs in. */
SCENARIO(fractional_meter_and_chart) {
    JsonDocument d = shippedLayout();
    JsonArray s = d["screens"].to<JsonArray>();
    JsonObject m = s.add<JsonObject>();
    m["type"] = "meter_gauge"; m["metric_id"] = "0x1001"; m["label"] = "BOOST";
    m["units"] = "bar"; m["decimals"] = 2; m["min"] = -1; m["max"] = 2;
    m["major_tick_every"] = 0.5;
    JsonObject c = s.add<JsonObject>();
    c["type"] = "chart"; c["metric_id"] = "0x0142"; c["label"] = "BATT"; c["units"] = "V";
    c["min"] = 11; c["max"] = 15; c["sample_ms"] = 100;
    boot(d);
    car.set(METRIC_ID_BOOST, 0.73f);
    car.set(METRIC_ID_BATT_VOLTAGE, 12.34f);
    run(3000);

    const GaugeBinding &mb = UI._screens[0].bindings[0];
    const lv_meter_scale_t *sc = mb.needle->scale;
    const float frac = (float)(mb.lastNeedleVal - sc->min) / (float)(sc->max - sc->min);
    const float want = (0.73f + 1.0f) / 3.0f;
    CHECK(fabsf(frac - want) < 0.01f, "the needle sits at 0.73 bar: %.3f of the dial, want %.3f",
          frac, want);

    const GaugeBinding &cb = UI._screens[1].bindings[0];
    const uint16_t cnt = lv_chart_get_point_count(cb.chart);
    const lv_coord_t last = cb.series->y_points[(cb.series->start_point + cnt - 1) % cnt];
    const lv_chart_t *ch = (const lv_chart_t *)cb.chart;
    const float cfrac = (float)(last - ch->ymin[0]) / (float)(ch->ymax[0] - ch->ymin[0]);
    const float cwant = (12.34f - 11.0f) / 4.0f;
    CHECK(fabsf(cfrac - cwant) < 0.01f, "the trend holds 12.34 V: %.3f of the range, want %.3f",
          cfrac, cwant);
    shot("fractional_meter");
}

/* A lerp_speed above 1 in the layout would carry a needle past its value, and
 * above 2 swing it further every frame. */
SCENARIO(lerp_speed_clamped) {
    JsonDocument d = shippedLayout();
    d["global"]["lerp_speed"] = 5;
    boot(d);
    GaugeBinding *rpm = nullptr;
    for (auto &b : UI._screens[UI._active].bindings)
        if (b.metricId == METRIC_ID_RPM) { rpm = &b; break; }
    if (!rpm) { CHECK(false, "no RPM binding on the first screen"); return; }
    car.set(METRIC_ID_RPM, 1000);
    run(1500);
    car.set(METRIC_ID_RPM, 3000);
    float peak = 0;
    for (int i = 0; i < 150; i++) { run(20); peak = fmaxf(peak, rpm->lastValue); }
    CHECK(peak <= 3000.5f, "the needle never passes the value it heads for (%.0f)", peak);
    CHECK(rpm->lastValue > 2990.0f, "and still gets there (%.0f)", rpm->lastValue);
}

/* A layout.json that will not load - cut short, or too big for the memory
 * there is at that moment - is kept as layout.bad, not overwritten: it holds
 * the screens and the touch calibration. */
SCENARIO(unreadable_layout_kept) {
    const std::string cut = "{\"version\":2,\"screens\":[{\"type\":\"dash\"";
    hostfs::files["/layout.json"] = cut;
    host::lvglInit();
    Config.begin();
    CHECK(hostfs::files.count("/layout.bad") && hostfs::files["/layout.bad"] == cut,
          "the unreadable layout is kept as /layout.bad");
    CHECK(Config.layout()["screens"].as<JsonArray>().size() > 0,
          "and the display runs on the built-in one");
}

/* A layout with no screens would be refused at the next boot - and replaced
 * by the built-in one. So the studio's save refuses it now. */
SCENARIO(empty_layout_refused) {
    boot();
    Config.enterConfigMode();
    const std::string before = hostfs::files["/layout.json"];
    Config._server.request(HTTP_POST, "/api/layout", "{\"version\":2,\"screens\":[]}");
    CHECK(Config._server.code == 400, "a layout without screens is refused (%d)", Config._server.code);
    CHECK(hostfs::files["/layout.json"] == before, "and the saved one is untouched");
}

/* An infinite value must not reach the store: it would stick as the peak for
 * good, since a peak only ever rises. */
SCENARIO(non_finite_ignored) {
    boot();
    car.set(METRIC_ID_RPM, 2000);
    run(500);
    car.set(METRIC_ID_RPM, INFINITY);
    run(300);
    car.set(METRIC_ID_RPM, 2500);
    run(500);
    MetricSample s;
    CHECK(Telemetry.peek(METRIC_ID_RPM, s) && isfinite(s.peak) && isfinite(s.value),
          "value and peak stay finite (%g, peak %g)", s.value, s.peak);
}

#if LCD_WIDTH != LCD_HEIGHT
/* The colour sliders show a test pattern and come back to the portal's screen
 * after each pause: that screen is built once, not once per return (each was
 * a screenful of LVGL heap, never freed). And a touch calibration started from
 * the studio ends back on it, not on the gauges - frozen while the portal
 * runs. */
SCENARIO(config_screen_reused) {
    boot();
    Config.enterConfigMode();
    UI.showConfigScreen(Config.apSsid(), Config.apIP().c_str());
    run(1000);
    const lv_obj_t *cfg = lv_scr_act();
    size_t used0 = 0;
    for (int i = 0; i < 6; i++) {
        UI.showColorPreview();
        run(7000);                                    // the pattern times out
        if (i == 0) used0 = host::heapReport().pcUsed;
    }
    CHECK(lv_scr_act() == cfg, "back on the portal's own screen");
    const size_t used = host::heapReport().pcUsed;
    CHECK(used <= used0 + 256, "no screen left behind per return (%zu -> %zu B)", used0, used);
    UI.startTouchCalibration();
    run(500);
    UI.onCalibrationDrag(300, 0);
    UI.onCalibrationDrag(0, 200);
    run(2000);
    CHECK(!UI._calActive && lv_scr_act() == cfg,
          "a calibration from the studio ends on the portal's screen");
    UI.startTouchCalibration();
    run(500);
    UI.nextScreen();                                  // the BOOT button: cancelled
    run(1000);
    CHECK(!UI._calActive && lv_scr_act() == cfg, "and so does one cancelled");
    shot("config_screen");
}

/* No touch calibration: the cluster asks for it - but it must not hold the
 * gauges hostage when touch does not work. The BOOT button, or a minute
 * without an answer, gives the gauges back, and they run. */
SCENARIO(calibration_escape) {
    boot();
    UI.startTouchCalibration();
    run(1000);
    CHECK(UI._calActive, "the wizard is up");
    UI.nextScreen();                                  // the BOOT button's short press
    run(500);
    CHECK(!UI._calActive, "the BOOT button ends it");
    CHECK(lv_scr_act() == UI._screens[UI._active].scr, "and shows the gauges");
    UI.startTouchCalibration();
    run(61000);
    CHECK(!UI._calActive, "a minute without an answer ends it too");
    CHECK(lv_scr_act() == UI._screens[UI._active].scr, "back on the gauges");
    GaugeBinding *rpm = nullptr;
    for (auto &b : UI._screens[UI._active].bindings)
        if (b.metricId == METRIC_ID_RPM) { rpm = &b; break; }
    car.set(METRIC_ID_RPM, 3000);
    run(2000);
    CHECK(rpm && rpm->lastValue > 2900.0f, "and they move again (%.0f)", rpm ? rpm->lastValue : -1.0f);
}
#endif

#if LCD_WIDTH != LCD_HEIGHT
/* The touch calibration is measured on the device and written straight to
 * flash. A studio page opened before that still holds the old one - and its
 * next Save must not put it back. */
SCENARIO(touch_cal_survives_studio_save) {
    boot();
    Config.enterConfigMode();
    std::string stale;
    serializeJson(Config.layout(), stale);             // what the open page holds
    TouchCal c;
    c.hx = 0.25f; c.hy = 0.75f; c.vx = -0.5f; c.vy = 0.5f; c.hLen = 321; c.vLen = 123;
    c.valid = true;
    Config.saveTouchCal(c);                            // measured on the device
    Config._server.request(HTTP_POST, "/api/layout", stale);   // the page saves
    CHECK(Config._server.code == 200, "saved (%d)", Config._server.code);
    JsonDocument saved;
    deserializeJson(saved, hostfs::files["/layout.json"]);
    CHECK(fabsf((saved["global"]["touch_cal"]["hx"] | 0.0f) - 0.25f) < 1e-4f &&
          (saved["global"]["touch_cal"]["hlen"] | 0.0f) == 321.0f,
          "the device's calibration stands (hx %g)", saved["global"]["touch_cal"]["hx"] | 0.0f);
    CHECK(fabsf(Config.touchCal().hx - 0.25f) < 1e-4f, "in memory too");
}
#endif

/* The studio is the only way into the display's settings, and it needs the
 * config AP: a channel, name or password the AP cannot take must not keep it
 * from starting. */
SCENARIO(config_ap_always_starts) {
    JsonDocument d = shippedLayout();
    d["network"]["wifi_channel"] = 0;
    d["network"]["ap_ssid"] = "";
    d["network"]["ap_password"] = std::string(70, 'x');
    boot(d);
    Config.enterConfigMode();
    CHECK(WiFi.apUp, "the config AP is up (name '%s', channel %d, key of %zu)",
          WiFi.apSsid.c_str(), WiFi.apChannel, WiFi.apPass.size());
    CHECK(WiFi.apSsid == CONFIG_AP_SSID, "under the built-in name ('%s')", WiFi.apSsid.c_str());
    CHECK(WiFi.apChannel == 1 && WiFi.apPass.empty(), "on channel 1, open (%d, key of %zu)",
          WiFi.apChannel, WiFi.apPass.size());
}

/* No filesystem at all - a partition table without the data partition: the
 * gauges still run, on the built-in layout. */
SCENARIO(no_filesystem_still_gauges) {
    hostfs::mountNever = true;
    host::lvglInit();
    Config.begin();
    Telemetry.begin(Config.emaAlpha(), Config.staleMs());
    UI.begin();
    run(2500);
    CHECK(UI._screens.size() > 1, "the built-in screens are up (%zu)", UI._screens.size());
}

/* An asset that cannot be stored whole is reported and leaves no half image
 * behind; an upload without a file name is refused. */
SCENARIO(asset_upload_failures) {
    boot();
    Config.enterConfigMode();
    const std::string img(5000, '\x5A');
    Config._server.upload("/api/asset", "bg.bin", img);
    CHECK(Config._server.code == 200 && hostfs::files.count("/assets/bg.bin") &&
          hostfs::files["/assets/bg.bin"].size() == img.size(),
          "an upload is stored whole (%d)", Config._server.code);
    hostfs::writeBudget = 3000;                       // flash full part-way through
    Config._server.upload("/api/asset", "big.bin", img);
    hostfs::writeBudget = -1;
    CHECK(Config._server.code == 400, "flash full is reported (%d)", Config._server.code);
    CHECK(!hostfs::files.count("/assets/big.bin"), "and no half image is kept");
    Config._server.upload("/api/asset", "../", img);
    CHECK(Config._server.code == 400, "an upload without a name is refused (%d)",
          Config._server.code);
    Config._server.upload("/api/asset", "cut.bin", img, true);
    CHECK(!hostfs::files.count("/assets/cut.bin"), "an aborted upload leaves nothing");
    Config._server.request(HTTP_POST, "/api/asset");
    CHECK(Config._server.code == 400, "nor does a POST without a file pass (%d)",
          Config._server.code);
}

/* A tick spacing far finer than a dial can draw is thinned out to what LVGL
 * draws each frame, as any fine one is. */
SCENARIO(meter_tiny_ticks) {
    JsonDocument d = shippedLayout();
    JsonArray s = d["screens"].to<JsonArray>();
    JsonObject m = s.add<JsonObject>();
    m["type"] = "meter_gauge"; m["metric_id"] = "0x010C"; m["label"] = "RPM";
    m["min"] = 0; m["max"] = 8000; m["major_tick_every"] = 1e-6;
    boot(d);
    const GaugeBinding &b = UI._screens[0].bindings[0];
    const unsigned n = b.needle ? (unsigned)b.needle->scale->tick_cnt : 0u;
    CHECK(n == 41, "41 ticks, the most a dial gets (%u)", n);
}

/* Boot on the shipped layout, visit every screen, and watch LVGL's heap:
 * running out at boot is an assert, and the display simply hangs. */
SCENARIO(boot_all_screens) {
    engineOn();
    car.set(METRIC_ID_COOLANT_TEMP, 88);
    car.set(METRIC_ID_FUEL_LEVEL, 63);
    car.set(METRIC_ID_BATT_VOLTAGE, 14.1f);
    car.set(METRIC_ID_GEAR, 2);
    boot();
    const host::HeapReport h = heapLine("after boot");
    // Headroom for what comes and goes at run time: toasts, the colour and
    // calibration screens, label text growing.
    CHECK(h.targetUsed + 8192 <= h.budget,
          "device LVGL heap estimate %zu of %zu bytes: under 8 KB left", h.targetUsed, h.budget);
    CHECK(h.targetPeak + 4096 <= h.budget,
          "device LVGL peak estimate %zu of %zu bytes", h.targetPeak, h.budget);

    // Where it goes, per screen, on the device.
    for (size_t i = 0; i < UI._screens.size(); i++)
        printf("      screen %zu %-12s %6zu B\n", i,
               Config.layout()["screens"][i]["type"] | "?",
               host::deviceBytes(UI._screens[i].scr));
    printf("      lamp strip        %6zu B\n      alert card        %6zu B\n",
           host::deviceBytes(UI._strip), host::deviceBytes(UI._alertCard));

    const size_t n = UI._screens.size();
    for (size_t i = 0; i < n; i++) {
        char nm[32];
        snprintf(nm, sizeof nm, "screen_%zu_%s", i,
                 Config.layout()["screens"][i]["type"] | "?");
        shot(nm);
        UI.nextScreen();
        run(600);
    }
    const host::HeapReport h2 = heapLine("after touring every screen");
    CHECK(h2.pcUsed <= h.pcUsed + 2048, "LVGL heap grew by %zu bytes touring screens",
          h2.pcUsed - h.pcUsed);
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* An older layout gains the dash and the warnings block once, and never
 * again: deleting the dash in the studio must stick. */
SCENARIO(migrate_v1_layout) {
    JsonDocument d = shippedLayout();
    d["version"] = 1;
    d.remove("warnings");
    JsonArray s = d["screens"].as<JsonArray>();
    for (size_t i = 0; i < s.size(); i++)
        if (!strcmp(s[i]["type"] | "", "dash")) { s.remove(i); break; }
    const size_t before = s.size();
    boot(d);

    CHECK((Config.layout()["version"] | 0) == 7, "version not bumped");
    CHECK(Config.layout()["screens"].size() == before + 1, "dash not added");
    CHECK(!strcmp(Config.layout()["screens"][0]["type"] | "", "dash"), "dash not first");
    CHECK(Config.layout()["warnings"].is<JsonObject>(), "warnings block not added");
    CHECK(UI._screens[0].dash == 0, "dash screen not built");
    // Saved, so the next boot sees version 4 already.
    JsonDocument saved;
    deserializeJson(saved, hostfs::files["/layout.json"]);
    CHECK((saved["version"] | 0) == 7, "migration not saved");
    CHECK(!hostfs::files.count("/layout.tmp"), "temporary file left behind");

    // The user deletes the dash; a reboot must not bring it back.
    JsonArray ss = Config.layout()["screens"].as<JsonArray>();
    ss.remove(0);
    Config.persistLayout();
    Config.begin();
    CHECK(Config.layout()["screens"].size() == before, "dash came back after being deleted");
    // A second pass over an up-to-date layout changes nothing.
    CHECK(!Config.migrateLayout(), "migration ran twice");

    // Every screen of the migrated layout still has its type.
    for (JsonObject sc : Config.layout()["screens"].as<JsonArray>())
        CHECK(strlen(sc["type"] | "") > 0, "a screen lost its type in the migration");
}

/* The built-in default (no layout.json at all) boots, and has the dash. */
SCENARIO(default_layout) {
    host::lvglInit();
    Config.begin();                       // empty filesystem
    Telemetry.begin(Config.emaAlpha(), Config.staleMs());
    UI.begin();
    run(500);
    CHECK(!strcmp(Config.layout()["screens"][0]["type"] | "", "dash"), "default has no dash");
    CHECK((Config.layout()["version"] | 0) == 7, "default is not version 7");
    CHECK(UI._screens.size() == 8, "default built %zu screens", UI._screens.size());
    CHECK(screenOf("horizon") >= 0 && UI._screens[screenOf("horizon")].horizon >= 0,
          "default has no attitude indicator");
    CHECK(screenOf("car") >= 0 && UI._screens[screenOf("car")].car >= 0, "default has no car screen");
    CHECK(screenOf("park") >= 0 && UI._screens[screenOf("park")].park >= 0, "default has no parking screen");
    shot("default_dash");
}

/*
 * The studio's Save, as the page sends it: the whole layout as a form's file.
 * It used to be held in memory - by the server twice while reading it, by the
 * handler a third time, and parsed twice beside the layout in use - which the
 * ESP32-C3 cannot hold with its access point up: "Save failed" on the car
 * (2026-11-27). It goes to the flash as it arrives now, and is parsed into
 * the place of the old layout. Whatever is wrong with an upload, the stored
 * layout and the one in memory stay as they were.
 */
SCENARIO(studio_save_streamed) {
    hostfs::files["/layout.up"] = "{\"screens\":[";        // a power cut mid-upload
    boot();
    CHECK(!hostfs::files.count("/layout.up"), "a leftover upload is removed at boot");
    Config.enterConfigMode();
    const size_t screens = Config.layout()["screens"].as<JsonArray>().size();

    JsonDocument d = shippedLayout();
    d["global"]["alert_ack_ms"] = 4321;
    std::string body;
    serializeJson(d, body);
    Config._server.upload("/api/layout", "layout.json", body);
    CHECK(Config._server.code == 200, "saved as a form's file (%d %s)", Config._server.code,
          Config._server.body.c_str());
    CHECK(hostfs::files["/layout.json"] == body, "stored exactly as sent (%zu of %zu bytes)",
          hostfs::files["/layout.json"].size(), body.size());
    CHECK((Config.layout()["global"]["alert_ack_ms"] | 0) == 4321, "and in use in memory");
    CHECK(!hostfs::files.count("/layout.up"), "the upload is not left behind");
    const std::string good = hostfs::files["/layout.json"];

    // Cut short (the phone gave up part way): refused, nothing changed.
    Config._server.upload("/api/layout", "layout.json", body.substr(0, body.size() / 2));
    CHECK(Config._server.code == 400 &&
          Config._server.body.find("invalid layout") != std::string::npos,
          "a layout cut short is refused, saying why (%d %s)", Config._server.code,
          Config._server.body.c_str());
    CHECK(hostfs::files["/layout.json"] == good, "the stored layout is untouched");
    CHECK((Config.layout()["global"]["alert_ack_ms"] | 0) == 4321 &&
          Config.layout()["screens"].as<JsonArray>().size() == screens,
          "and the one in memory is the stored one again");
    CHECK(!hostfs::files.count("/layout.up"), "the refused upload is removed");

    // The phone went away mid-upload: the server never calls the handler.
    Config._server.upload("/api/layout", "layout.json", body, true);
    CHECK(!hostfs::files.count("/layout.up") && hostfs::files["/layout.json"] == good,
          "an aborted upload leaves nothing and changes nothing");

    // Far bigger than any layout: refused without filling the flash.
    std::string huge = "{\"screens\":[{\"type\":\"diag\"}],\"pad\":\"";
    huge.append(140 * 1024, 'x');
    huge += "\"}";
    Config._server.upload("/api/layout", "layout.json", huge);
    CHECK(Config._server.code == 400 && Config._server.body.find("too big") != std::string::npos,
          "a 140 KB upload is refused as too big (%d %s)", Config._server.code,
          Config._server.body.c_str());
    CHECK(hostfs::files["/layout.json"] == good && !hostfs::files.count("/layout.up"),
          "and nothing is kept of it");

    // The flash full while the upload arrives.
    hostfs::writeBudget = 500;
    Config._server.upload("/api/layout", "layout.json", body);
    hostfs::writeBudget = -1;
    CHECK(Config._server.code == 500 && Config._server.body.find("could not store") != std::string::npos,
          "flash full: refused, saying so (%d %s)", Config._server.code, Config._server.body.c_str());
    CHECK(hostfs::files["/layout.json"] == good && !hostfs::files.count("/layout.up"),
          "the stored layout is untouched");
}

/* Saving a layout: a short write keeps the old file, a layer that will not
 * rename over a file still saves, and an interrupted save is recovered. */
SCENARIO(layout_persistence) {
    boot();
    Config.enterConfigMode();
    const std::string good = hostfs::files["/layout.json"];
    JsonDocument d = shippedLayout();
    d["global"]["alert_ack_ms"] = 12345;
    std::string body;
    serializeJson(d, body);

    hostfs::writeBudget = 100;            // flash full part-way through
    Config._server.request(HTTP_POST, "/api/layout", body);
    hostfs::writeBudget = -1;
    CHECK(Config._server.code == 500, "short write reported %d", Config._server.code);
    CHECK(hostfs::files["/layout.json"] == good, "short write damaged layout.json");
    CHECK(!hostfs::files.count("/layout.tmp"), "short write left a temporary file");

    hostfs::renameNoOverwrite = true;
    Config._server.request(HTTP_POST, "/api/layout", body);
    hostfs::renameNoOverwrite = false;
    CHECK(Config._server.code == 200, "save with no-overwrite rename failed");
    CHECK(hostfs::files["/layout.json"] == body, "saved text differs");

    Config._server.request(HTTP_POST, "/api/layout", "{\"screens\":5}");
    CHECK(Config._server.code == 400, "invalid layout accepted");
    CHECK(hostfs::files["/layout.json"] == body, "invalid layout written");

    // Power cut between writing the new file and renaming it in.
    hostfs::files["/layout.tmp"] = body;
    hostfs::files["/layout.json"] = body.substr(0, 40);
    Config.begin();
    CHECK((Config.layout()["global"]["alert_ack_ms"] | 0) == 12345,
          "interrupted save not recovered");
    CHECK(hostfs::files["/layout.json"].size() > 100, "recovered layout not rewritten");

    // The studio page is served from the firmware, gzipped.
    Config._server.request(HTTP_GET, "/");
    CHECK(Config._server.code == 200, "studio page code %d", Config._server.code);
    CHECK(Config._server.headers["Content-Encoding"] == "gzip", "studio not gzip");
    CHECK(Config._server.body.size() > 1000 &&
          (uint8_t)Config._server.body[0] == 0x1F && (uint8_t)Config._server.body[1] == 0x8B,
          "studio body is not gzip data");
    CHECK(UI._alertShown == false && UI._stripShown == false,
          "overlays left over the config screen");
}

/* Seat belt: shown standing still, pops up and flashes once moving, a tap
 * mutes it for alert_ack_ms, and it nags again after. */
SCENARIO(lamp_seatbelt) {
    engineOn();
    boot();
    gotoPlain();
    car.set(METRIC_ID_SEATBELT, 1);
    run(500);
    CHECK(lamp("seatbelt").on, "belt lamp not on");
    CHECK(UI._stripShown, "strip not shown for a lit lamp");
    CHECK(!alertShown(), "popup at a standstill");
    bool dark = false;
    for (int i = 0; i < 40; i++) { run(25); dark |= !lamp("seatbelt").lit; }
    CHECK(!dark, "belt lamp flashes while parked");

    car.set(METRIC_ID_SPEED, 30);
    run(500);
    CHECK(alertIsLamp("seatbelt"), "no belt popup at 30 km/h");
    CHECK(alertName() == "FASTEN SEAT BELT", "popup title '%s'", alertName().c_str());
    shot("alert_seatbelt");
    int flips = 0;
    bool prev = lamp("seatbelt").lit;
    for (int i = 0; i < 80; i++) {
        run(25);
        if (lamp("seatbelt").lit != prev) { flips++; prev = !prev; }
    }
    CHECK(flips >= 3, "belt lamp did not flash at speed (%d changes)", flips);

    CHECK(UI.acknowledgeAlert(), "tap not taken by the popup");
    run(500);
    CHECK(!alertShown(), "popup back straight after the tap");
    run(28000);
    CHECK(!alertShown(), "popup back before alert_ack_ms");
    run(3000);
    CHECK(alertIsLamp("seatbelt"), "belt popup did not return after alert_ack_ms");

    // Slowing below the gate clears the popup, but keeps the lamp.
    car.set(METRIC_ID_SPEED, 3);
    run(500);
    CHECK(!alertShown(), "popup stays at 3 km/h");
    CHECK(lamp("seatbelt").on, "lamp went out with the speed");

    car.set(METRIC_ID_SEATBELT, 0);
    run(300);
    CHECK(!lamp("seatbelt").on && !UI._stripShown, "belt fastened but lamp still on");
}

/* Check engine: pops up once with the code count, hides by itself, and only
 * returns when the lamp goes out and lights again. */
SCENARIO(lamp_mil_once) {
    engineOn();
    boot();
    gotoPlain();
    car.set(METRIC_ID_MIL, 1);
    car.set(METRIC_ID_DTC_COUNT, 2);
    run(500);
    CHECK(alertIsLamp("mil"), "no MIL popup");
    CHECK(std::string(UI._alertLastValue) == "2 CODES" ||
          std::string(UI._alertLastDetail) == "2 CODES",
          "MIL value '%s' / '%s'", UI._alertLastValue, UI._alertLastDetail);
    shot("alert_mil");
    run(10500);
    CHECK(!alertShown(), "MIL popup did not hide after popup_secs");
    run(40000);
    CHECK(!alertShown(), "MIL popup came back while still lit");
    CHECK(lamp("mil").on, "MIL lamp went out");
    car.set(METRIC_ID_MIL, 0);
    run(500);
    car.set(METRIC_ID_MIL, 1);
    run(500);
    CHECK(alertIsLamp("mil"), "MIL popup did not return on a new lighting");
}

/* Oil pressure is only judged with the engine running a while. */
SCENARIO(lamp_engine_gate) {
    car.set(METRIC_ID_RPM, 0);
    car.set(METRIC_ID_SPEED, 0);
    car.set(METRIC_ID_OIL_PRESSURE, 0.1f);
    car.set(METRIC_ID_BATT_VOLTAGE, 11.0f);
    // The shipped watchdog also guards oil pressure and battery, and would
    // (rightly) take the card; here only the lamps are under test.
    JsonDocument d = shippedLayout();
    d["watchdog"]["enabled"] = false;
    boot(d);
    gotoPlain();
    run(3000);
    CHECK(!lamp("oil").on, "oil lamp on with the engine off");
    CHECK(!lamp("charging").on, "charging lamp on with the engine off");
    car.set(METRIC_ID_RPM, 900);
    run(2000);
    CHECK(!lamp("oil").on, "oil lamp on 2 s after start");
    run(2500);
    CHECK(lamp("oil").on, "oil lamp off with no pressure and the engine running");
    CHECK(alertIsLamp("oil"), "no oil popup");
    CHECK(UI._alertLevel == AlarmState::Critical, "oil popup not critical");
    car.set(METRIC_ID_RPM, 0);
    run(300);
    CHECK(!lamp("oil").on, "oil lamp stays on after the engine stops");
    // RPM that disappears is not a running engine.
    car.set(METRIC_ID_RPM, 900);
    run(5000);
    CHECK(lamp("oil").on, "oil lamp not back");
    car.drop(METRIC_ID_RPM);
    run(2000);
    CHECK(!lamp("oil").on, "oil lamp on with RPM gone stale");
}

/* Indicators: a steady bit flashes by itself; a bus that reports the flasher
 * is followed; hazards light both. */
SCENARIO(lamp_turn_signals) {
    engineOn();
    boot();
    gotoPlain();
    car.set(METRIC_ID_TURN_LEFT, 1);
    car.send();
    run(300);
    CHECK(lamp("turn_left").lit, "indicator dark at first");
    std::vector<bool> seq;
    for (int i = 0; i < 100; i++) { run(25); seq.push_back(lamp("turn_left").lit); }
    int flips = 0;
    for (size_t i = 1; i < seq.size(); i++) flips += seq[i] != seq[i - 1];
    CHECK(flips >= 5 && flips <= 9, "steady indicator made %d changes in 2.5 s", flips);
    CHECK(lamp("turn_left").on, "indicator not 'on' through its dark phase");
    CHECK(UI._stripShown, "strip closed during a flash");

    // A bus that reports the flasher itself, 400 ms on / 400 ms off.
    car.set(METRIC_ID_TURN_LEFT, 0);
    run(1500);
    int agree = 0, total = 0;
    for (int k = 0; k < 6; k++) {
        car.set(METRIC_ID_TURN_LEFT, 1); car.send();
        for (int i = 0; i < 16; i++) { run(25); agree += lamp("turn_left").lit; total++; }
        car.set(METRIC_ID_TURN_LEFT, 0); car.send();
        for (int i = 0; i < 16; i++) { run(25); agree += !lamp("turn_left").lit; total++; }
    }
    CHECK(agree * 100 / total >= 85, "lamp followed the flasher only %d%% of the time",
          agree * 100 / total);

    car.set(METRIC_ID_TURN_LEFT, 1);
    car.set(METRIC_ID_TURN_RIGHT, 1);
    car.send();
    int mismatch = 0;
    for (int i = 0; i < 80; i++) {
        run(25);
        mismatch += lamp("turn_left").lit != lamp("turn_right").lit;
    }
    CHECK(mismatch <= 2, "hazard lamps out of step %d times", mismatch);
    shot("strip_hazard");
}

/* The hazard switch alone lights both arrows, flashing in step; with the
 * car's flasher on the bus they follow that instead; and an indicator on its
 * own never lights the other side. */
SCENARIO(lamp_hazard_switch) {
    engineOn();
    boot();
    gotoPlain();
    auto flashes = [](const char *key, int ms) {
        int flips = 0; bool prev = lamp(key).lit;
        for (int i = 0; i < ms / 25; i++) { run(25); flips += lamp(key).lit != prev; prev = lamp(key).lit; }
        return flips;
    };
    // Only the switch is known: nothing about either side.
    car.set(METRIC_ID_HAZARD, 1);
    car.send();
    run(300);
    CHECK(lamp("turn_left").on && lamp("turn_right").on, "hazard switch on: both arrows on");
    int mismatch = 0;
    for (int i = 0; i < 100; i++) { run(25); mismatch += lamp("turn_left").lit != lamp("turn_right").lit; }
    CHECK(mismatch == 0, "the two arrows out of step %d times", mismatch);
    const int f = flashes("turn_left", 2500);
    CHECK(f >= 5 && f <= 9, "hazard arrows made %d changes in 2.5 s", f);
    shot("strip_hazard_switch");
    car.set(METRIC_ID_HAZARD, 0);
    car.send();
    run(300);
    CHECK(!lamp("turn_left").lit && !lamp("turn_right").lit, "switch off: both dark");

    // Each side's bit is the lever (steady 0 in the centre) and the switch is
    // on: they still flash, by themselves, in step.
    car.set(METRIC_ID_TURN_LEFT, 0);
    car.set(METRIC_ID_TURN_RIGHT, 0);
    car.set(METRIC_ID_HAZARD, 1);
    car.send();
    run(300);
    mismatch = 0;
    for (int i = 0; i < 100; i++) { run(25); mismatch += lamp("turn_left").lit != lamp("turn_right").lit; }
    CHECK(mismatch == 0 && lamp("turn_left").on, "lever bits at rest, switch on: both flash in step (%d)", mismatch);

    // The car's flasher on the bus, 350 ms on / 350 ms off, both sides: the
    // arrows follow it, not a rhythm of their own.
    int agree = 0, total = 0;
    for (int k = 0; k < 6; k++) {
        car.set(METRIC_ID_TURN_LEFT, 1); car.set(METRIC_ID_TURN_RIGHT, 1); car.send();
        for (int i = 0; i < 14; i++) { run(25); agree += lamp("turn_left").lit && lamp("turn_right").lit; total++; }
        car.set(METRIC_ID_TURN_LEFT, 0); car.set(METRIC_ID_TURN_RIGHT, 0); car.send();
        for (int i = 0; i < 14; i++) { run(25); agree += !lamp("turn_left").lit && !lamp("turn_right").lit; total++; }
    }
    CHECK(agree * 100 / total >= 85, "arrows followed the car's flasher only %d%% of the time", agree * 100 / total);

    // The switch off, the left indicator on: the right arrow stays dark.
    car.set(METRIC_ID_HAZARD, 0);
    car.send();
    run(1500);
    int rightLit = 0;
    for (int k = 0; k < 4; k++) {
        car.set(METRIC_ID_TURN_LEFT, 1); car.send();
        for (int i = 0; i < 14; i++) { run(25); rightLit += lamp("turn_right").lit; }
        car.set(METRIC_ID_TURN_LEFT, 0); car.send();
        for (int i = 0; i < 14; i++) { run(25); rightLit += lamp("turn_right").lit; }
    }
    CHECK(rightLit == 0, "left indicator lit the right arrow %d times", rightLit);
}

/* A lamp whose signal stops arriving goes dark, popup and all. */
SCENARIO(lamp_stale) {
    engineOn();
    car.set(METRIC_ID_SPEED, 20);
    car.set(METRIC_ID_DOOR_OPEN, 1);
    boot();
    gotoPlain();
    run(500);
    CHECK(alertIsLamp("door"), "no door popup while moving");
    CHECK(UI._alertLevel == AlarmState::Critical, "door popup not critical");
    car.drop(METRIC_ID_DOOR_OPEN);
    run(2500);
    CHECK(!lamp("door").on, "door lamp on with no data");
    CHECK(!alertShown(), "door popup survived the data going stale");
    car.radio = false;
    run(3000);
    CHECK(!UI._stripShown, "strip up with the link down");
}

/* Warnings switched off: nothing lights, nothing pops up, the dash shows
 * only ghosts. */
SCENARIO(switch_all_off) {
    engineOn();
    car.set(METRIC_ID_SPEED, 40);
    car.set(METRIC_ID_SEATBELT, 1);
    car.set(METRIC_ID_MIL, 1);
    JsonDocument d = shippedLayout();
    d["warnings"]["enabled"] = false;
    boot(d);
    gotoPlain();
    run(1000);
    CHECK(!UI._stripShown, "strip shown with warnings off");
    CHECK(!alertShown(), "popup with warnings off");
    for (size_t i = 0; i < UI._lamps.size(); i++)
        CHECK(!UI._lamps[i].on, "lamp %s on with warnings off", UI._lamps[i].key);
    gotoType("dash");
    run(300);
    for (auto &dv : UI._dash)
        for (size_t k = 0; k < dv.slots; k++)
            CHECK(dv.slotRgb[k] == UI_LAMP_OFF || dv.slotRgb[k] == 0xFFFFFFFFu,
                  "dash slot %zu lit with warnings off", k);
}

SCENARIO(switch_popups_off) {
    engineOn();
    car.set(METRIC_ID_SPEED, 40);
    car.set(METRIC_ID_SEATBELT, 1);
    JsonDocument d = shippedLayout();
    d["warnings"]["popups"] = false;
    boot(d);
    gotoPlain();
    run(1000);
    CHECK(lamp("seatbelt").on && UI._stripShown, "lamp not shown");
    CHECK(!alertShown(), "popup with warnings.popups off");
}

SCENARIO(switch_single_lamp_and_strip) {
    engineOn();
    car.set(METRIC_ID_SPEED, 40);
    car.set(METRIC_ID_SEATBELT, 1);
    car.set(METRIC_ID_HIGH_BEAM, 1);
    JsonDocument d = shippedLayout();
    d["warnings"]["lamps"]["seatbelt"] = false;
    d["warnings"]["strip"] = false;
    boot(d);
    gotoPlain();
    run(1000);
    CHECK(!lamp("seatbelt").on, "disabled lamp lit");
    CHECK(!alertShown(), "disabled lamp popped up");
    CHECK(lamp("high_beam").on, "other lamp affected");
    CHECK(!UI._stripShown, "strip shown with strip off");
}

SCENARIO(switch_per_screen) {
    engineOn();
    car.set(METRIC_ID_SPEED, 40);
    car.set(METRIC_ID_SEATBELT, 1);
    JsonDocument d = shippedLayout();
    JsonArray s = d["screens"].as<JsonArray>();
    int plain = -1;
    for (size_t i = 0; i < s.size(); i++) {
        const char *t = s[i]["type"] | "";
        if (strcmp(t, "dash") && strcmp(t, "diag")) { plain = (int)i; break; }
    }
    s[plain]["show_telltales"] = false;
    s[plain]["show_popup"] = false;
    boot(d);
    gotoScreen(plain);
    run(800);
    CHECK(!UI._stripShown, "strip on a show_telltales:false screen");
    CHECK(!alertShown(), "popup on a show_popup:false screen");
    gotoType("dash");
    run(300);
    CHECK(!UI._stripShown, "strip over the dash");
    CHECK(alertShown(), "popup missing on the dash, which allows it");
}

/* Every dash part switched off: the screen still builds, empty. */
SCENARIO(dash_parts_off) {
    JsonDocument d = shippedLayout();
    JsonObject dash = d["screens"][0];
    for (const char *p : {"tach", "speed", "gear", "fuel", "temp", "info",
                          "shift_light", "lamps"})
        dash[p] = false;
    boot(d);
    CHECK(UI._screens[0].bindings.empty(), "dash built %zu bindings with every part off",
          UI._screens[0].bindings.size());
    CHECK(UI._dash[0].slots == 0 && !UI._dash[0].shift, "dash extras built while off");
    run(500);
    shot("dash_all_off");
}

/* Watchdog and lamps on the same metric: one card, the more urgent one. */
SCENARIO(watchdog_lamp_priority) {
    engineOn();
    car.set(METRIC_ID_COOLANT_TEMP, 90);
    boot();
    gotoPlain();
    car.set(METRIC_ID_COOLANT_TEMP, 112);
    run(3000);
    // Watchdog: warning above 105. Lamp: critical above 110. The critical
    // lamp must not be hidden behind the milder watchdog warning.
    CHECK(alertShown(), "nothing shown at 112 degrees");
    CHECK(UI._alertLevel == AlarmState::Critical,
          "112 degrees shown at warning level only (key 0x%X)", UI._alertKey);
    car.set(METRIC_ID_COOLANT_TEMP, 116);
    run(1000);
    CHECK(UI._alertKey == METRIC_ID_COOLANT_TEMP && UI._alertLevel == AlarmState::Critical,
          "watchdog critical did not take the card (key 0x%X)", UI._alertKey);
    shot("alert_watchdog_coolant");
}

/* A muted watchdog fault steps aside for a second one. */
SCENARIO(ack_second_fault) {
    engineOn();
    car.set(METRIC_ID_BATT_VOLTAGE, 13.9f);
    boot();
    gotoPlain();
    car.set(METRIC_ID_BATT_VOLTAGE, 11.9f);     // watchdog warning (< 12.1)
    run(600);
    CHECK(UI._alertKey == METRIC_ID_BATT_VOLTAGE, "battery not shown (0x%X)", UI._alertKey);
    UI.acknowledgeAlert();
    run(600);
    CHECK(!alertShown(), "muted battery still shown");
    car.set(METRIC_ID_OIL_TEMP, 133);           // second watchdog warning
    run(600);
    CHECK(UI._alertKey == METRIC_ID_OIL_TEMP, "second fault hidden by the mute (0x%X)",
          UI._alertKey);
    car.set(METRIC_ID_OIL_TEMP, 100);
    run(600);
    CHECK(!alertShown(), "muted battery came back before alert_ack_ms");
    // Recovery ends the mute: a fresh dip is a fresh fault.
    car.set(METRIC_ID_BATT_VOLTAGE, 13.9f);
    run(600);
    car.set(METRIC_ID_BATT_VOLTAGE, 11.9f);
    run(600);
    CHECK(UI._alertKey == METRIC_ID_BATT_VOLTAGE, "new battery fault muted by an old tap");
}

/* Gear letters, and the reverse switch winning over the gear value (on the
 * dash: the parking screen stays where it is in reverse). */
SCENARIO(gear_display) {
    engineOn();
    car.set(METRIC_ID_GEAR, 3);
    JsonDocument d = noAutoScreens();
    boot(d);
    gotoType("dash");
    GaugeBinding *g = nullptr;
    for (auto &b : UI._screens[UI._active].bindings)
        if (b.fmt == ValueFmt::Gear) g = &b;
    CHECK(g != nullptr, "dash has no gear binding");
    if (!g) return;
    auto text = [&] { return std::string(lv_label_get_text(g->valueLabel)); };
    run(300);
    CHECK(text() == "3", "gear 3 shown as '%s'", text().c_str());
    car.set(METRIC_ID_GEAR, 0);  run(300);
    CHECK(text() == "N", "gear 0 shown as '%s'", text().c_str());
    car.set(METRIC_ID_GEAR, -1); run(300);
    CHECK(text() == "R", "gear -1 shown as '%s'", text().c_str());
    car.set(METRIC_ID_GEAR, 2);  run(40);
    CHECK(text() == "2", "gear glided instead of switching: '%s'", text().c_str());
    car.set(METRIC_ID_REVERSE, 1); run(300);
    CHECK(text() == "R", "reverse switch ignored: '%s'", text().c_str());
    car.drop(METRIC_ID_GEAR);  run(2500);
    CHECK(text() == "R", "reverse lost with no gear metric: '%s'", text().c_str());
    car.set(METRIC_ID_REVERSE, 0); run(300);
    CHECK(text() == "--", "no gear shown as '%s'", text().c_str());
}

/* The gear lever's letter; in the manual gate the gear itself; the reverse
   switch over both; and the gear again once the lever goes quiet. */
SCENARIO(gear_lever) {
    engineOn();
    car.set(METRIC_ID_GEAR_LEVER, 'P');
    JsonDocument d = noAutoScreens();
    boot(d);
    gotoType("dash");
    GaugeBinding *g = nullptr;
    for (auto &b : UI._screens[UI._active].bindings)
        if (b.fmt == ValueFmt::Gear) g = &b;
    CHECK(g != nullptr, "dash has no gear binding");
    if (!g) return;
    auto text = [&] { return std::string(lv_label_get_text(g->valueLabel)); };
    run(300);
    CHECK(text() == "P", "lever in P shown as '%s'", text().c_str());
    for (char c : {'R', 'N', 'D'}) {
        car.set(METRIC_ID_GEAR_LEVER, c); run(300);
        CHECK(text() == std::string(1, c), "lever in %c shown as '%s'", c, text().c_str());
    }
    car.set(METRIC_ID_GEAR, 3); run(300);
    CHECK(text() == "D", "in D the lever, not the gear: '%s'", text().c_str());
    car.set(METRIC_ID_GEAR_LEVER, 'M'); run(300);
    CHECK(text() == "3", "in the manual gate the gear: '%s'", text().c_str());
    car.drop(METRIC_ID_GEAR); run(2500);
    CHECK(text() == "M", "manual gate with no gear: '%s'", text().c_str());
    car.set(METRIC_ID_GEAR_LEVER, 'D'); car.set(METRIC_ID_REVERSE, 1); run(300);
    CHECK(text() == "R", "the reverse switch wins: '%s'", text().c_str());
    car.set(METRIC_ID_REVERSE, 0); car.drop(METRIC_ID_GEAR_LEVER); car.set(METRIC_ID_GEAR, 2); run(2500);
    CHECK(text() == "2", "the gear again once the lever is gone: '%s'", text().c_str());
}

/* The CVT's manual gate (the 2010 Legacy's TR690, 0x253): the manual gear
   (M1-M6) from its own signal over the gear in use, and the shifts the
   gearbox will take beside it, as the car's cluster shows them (bits 35 up
   and 34 down). Screen rules read the gear the readout shows. */
SCENARIO(gear_manual_gate) {
    engineOn();
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_GEAR, 2);                              // the gear in use
    JsonDocument d = noAutoScreens();
    boot(d);
    gotoType("dash");
    GaugeBinding *g = nullptr;
    for (auto &b : UI._screens[UI._active].bindings)
        if (b.fmt == ValueFmt::Gear) g = &b;
    CHECK(g != nullptr && UI._screens[UI._active].dash >= 0, "dash has no gear binding");
    if (!g || UI._screens[UI._active].dash < 0) return;
    DashView &dv = UI._dash[(size_t)UI._screens[UI._active].dash];
    CHECK(dv.arrows != nullptr, "dash has no shift arrows");
    if (!dv.arrows) return;
    auto text = [&] { return std::string(lv_label_get_text(g->valueLabel)); };
    auto arrows = [&] { return std::string(lv_label_get_text(dv.arrows)); };
    ScreenCond four;
    four.gear = '4';
    four.op = ScreenCond::EQ;

    car.set(METRIC_ID_GEAR_MANUAL, 4);
    car.set(METRIC_ID_SHIFT_UP_OK, 1);
    car.set(METRIC_ID_SHIFT_DOWN_OK, 1);
    run(300);
    CHECK(text() == "D" && arrows().empty(), "in D: the lever, no arrows: '%s' '%s'",
          text().c_str(), arrows().c_str());
    CHECK(!UI.condHolds(four), "in D a rule for gear 4 held");

    car.set(METRIC_ID_GEAR_LEVER, 'M');
    run(300);
    CHECK(text() == "4", "manual gate: the manual gear, not the gear in use: '%s'", text().c_str());
    CHECK(arrows() == LV_SYMBOL_UP "\n" LV_SYMBOL_DOWN, "both shifts allowed: '%s'", arrows().c_str());
    CHECK(UI.condHolds(four), "in M4 a rule for gear 4 did not hold");
    shot("gear_manual_both");

    car.set(METRIC_ID_GEAR_MANUAL, 6);
    car.set(METRIC_ID_SHIFT_UP_OK, 0);
    run(300);
    CHECK(text() == "6" && arrows() == " \n" LV_SYMBOL_DOWN, "M6: down only: '%s' '%s'",
          text().c_str(), arrows().c_str());
    shot("gear_manual_top");

    car.set(METRIC_ID_GEAR_MANUAL, 1);
    car.set(METRIC_ID_SHIFT_UP_OK, 1);
    car.set(METRIC_ID_SHIFT_DOWN_OK, 0);
    run(300);
    CHECK(text() == "1" && arrows() == LV_SYMBOL_UP "\n ", "M1: up only: '%s' '%s'",
          text().c_str(), arrows().c_str());

    // Without them on the bus: the gear in use, as before, and no arrows.
    car.drop(METRIC_ID_SHIFT_UP_OK);
    car.drop(METRIC_ID_SHIFT_DOWN_OK);
    car.drop(METRIC_ID_GEAR_MANUAL);
    run(2500);
    CHECK(text() == "2" && arrows().empty(), "no manual signals: the gear in use, no arrows: '%s' '%s'",
          text().c_str(), arrows().c_str());

    // The reverse switch over everything, and the lever's letter back in D.
    car.set(METRIC_ID_GEAR_MANUAL, 3);
    car.set(METRIC_ID_SHIFT_UP_OK, 1);
    car.set(METRIC_ID_REVERSE, 1);
    run(300);
    CHECK(text() == "R" && arrows().empty(), "the reverse switch wins in the manual gate: '%s' '%s'",
          text().c_str(), arrows().c_str());
    car.set(METRIC_ID_REVERSE, 0);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    run(300);
    CHECK(text() == "D" && arrows().empty(), "back in D: '%s' '%s'", text().c_str(), arrows().c_str());
#if LCD_WIDTH != LCD_HEIGHT
    // The race dash's CVT card: the arrows in its corner badge, else "M".
    gotoType("race_dash");
    GaugeBinding *c = nullptr;
    for (auto &b : UI._screens[UI._active].bindings)
        if (b.fmt == ValueFmt::Gear && b.subBadge) c = &b;
    CHECK(c != nullptr, "race dash has no CVT badge");
    if (!c) return;
    auto badge = [&] { return std::string(lv_label_get_text(c->subBadge)); };
    car.set(METRIC_ID_GEAR_LEVER, 'M');
    car.set(METRIC_ID_SHIFT_DOWN_OK, 1);
    run(300);
    CHECK(std::string(lv_label_get_text(c->valueLabel)) == "3" && badge() == LV_SYMBOL_UP LV_SYMBOL_DOWN,
          "CVT card in M3: '%s' '%s'", lv_label_get_text(c->valueLabel), badge().c_str());
    shot("gear_manual_race_dash");
    car.drop(METRIC_ID_SHIFT_UP_OK);
    car.drop(METRIC_ID_SHIFT_DOWN_OK);
    run(2500);
    CHECK(badge() == "M", "manual gear with no arrows on the bus: '%s'", badge().c_str());
    // In D the virtual step alone ("M4" read as the manual gate), and nothing
    // for the neutral idle control's 6.
    car.drop(METRIC_ID_GEAR_MANUAL);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_GEAR, 4);
    run(300);
    CHECK(std::string(lv_label_get_text(c->valueLabel)) == "D" && badge() == "4", "CVT card in D, step 4: '%s' '%s'",
          lv_label_get_text(c->valueLabel), badge().c_str());
    car.set(METRIC_ID_GEAR, 6);
    run(300);
    CHECK(badge().empty(), "CVT card in D at the neutral idle control: '%s'", badge().c_str());
#endif
}

/* One sample per metric per tick, however many screens bind it. */
SCENARIO(sample_once_per_tick) {
    engineOn();
    boot();
    run(100);
    std::map<uint16_t, int> seen;
    for (auto &c : UI._tickCache) seen[c.id]++;
    for (auto &kv : seen) CHECK(kv.second == 1, "metric 0x%04X sampled %d times", kv.first, kv.second);
    int bound = 0;
    for (auto &sd : UI._screens)
        for (auto &b : sd.bindings) bound += b.metricId == METRIC_ID_RPM;
    printf("    RPM is bound %d times, sampled once per tick\n", bound);
}

/**
 * "count" on a gauge: a counter of the car's that starts from nothing again every few
 * seconds is added up here, on the display - the master only passes it on. Repeats of a
 * reading count nothing, a display that comes on late counts what is there, the radio lost
 * for some seconds loses nothing it can still see, and another drive begins at 0.
 */
SCENARIO(counter_total) {
    JsonDocument d;
    d["version"] = 7;
    JsonObject sc = d["screens"].to<JsonArray>().add<JsonObject>();
    sc["type"] = "quad";
    for (int i = 0; i < 2; i++) {
        JsonObject c = sc["cells"][i].to<JsonObject>();
        c["metric_id"] = "0x2030"; c["label"] = i ? "NOW" : "DRIVE";
        if (!i) c["count"] = true;
        c["thresholds"]["warning"]["value"] = 10; c["thresholds"]["warning"]["hysteresis"] = 0.5;
    }
    JsonObject diag = d["screens"].add<JsonObject>(); diag["type"] = "diag";
    if (!ROUND) d["global"]["touch_cal"]["valid"] = true;
    engineOn();
    car.set(METRIC_ID_SSM_ROUGH_C4, 3);                    // three before the display came on
    boot(d);
    auto says = [](int cell) { return std::string(UI._screens[0].bindings[(size_t)cell].lastText); };
    auto then = [&](float v, const char *drive, const char *now, const char *what) {
        car.set(METRIC_ID_SSM_ROUGH_C4, v);
        run(1200);
        CHECK(says(0) == drive && says(1) == now, "%s: '%s' this drive, '%s' now, want %s and %s", what, says(0).c_str(),
              says(1).c_str(), drive, now);
    };
    then(3, "3", "3", "at first");
    then(5, "5", "5", "two more");
    then(0, "5", "0", "the counter begun anew");
    then(1, "6", "1", "one");
    then(4, "9", "4", "three more");
    CHECK(UI._screens[0].bindings[0].state == AlarmState::Normal, "amber at 9 already");
    then(2, "11", "2", "begun anew, two since");
    CHECK(UI._screens[0].bindings[0].state != AlarmState::Normal && UI._screens[0].bindings[1].state == AlarmState::Normal,
          "the colour goes by the drive's total");
    car.radio = false;                                     // four seconds without the master
    run(4000);
    CHECK(says(0) == "--", "stale: says '%s'", says(0).c_str());
    car.radio = true;
    then(3, "12", "3", "heard again, one more meanwhile");
    UI.nextScreen();
    run(500);
    car.set(METRIC_ID_SSM_ROUGH_C4, 6);
    run(500);
    UI.nextScreen();
    run(20);
    CHECK(says(0) == "15", "counted while another screen was up: '%s' as it comes in", says(0).c_str());
    run(500);
    car.radio = false;                                     // parked: the master sleeps
    run(70000);
    car.set(METRIC_ID_SSM_ROUGH_C4, 0);
    car.radio = true;
    then(0, "0", "0", "the next drive");
    then(1, "1", "1", "its first");
}

/* The first packet seeds the smoothing: no glide up from zero. */
SCENARIO(first_value_not_from_zero) {
    Telemetry.begin(0.35f, 1500);
    car.set(METRIC_ID_COOLANT_TEMP, 90);
    car.send();
    MetricSample s;
    CHECK(Telemetry.peek(METRIC_ID_COOLANT_TEMP, s), "metric missing");
    CHECK(fabsf(s.value - 90) < 0.01f, "first smoothed value %.2f, not 90", s.value);
}

/* The dash and the strip, drawn: engine at the shift point, lamps lit. */
SCENARIO(dash_pictures) {
    car.set(METRIC_ID_RPM, 850);
    car.set(METRIC_ID_SPEED, 0);
    car.set(METRIC_ID_COOLANT_TEMP, 38);
    car.set(METRIC_ID_FUEL_LEVEL, 64);
    car.set(METRIC_ID_GEAR, 0);
    car.set(METRIC_ID_BATT_VOLTAGE, 14.2f);
    car.set(METRIC_ID_OIL_TEMP, 71);
    car.set(METRIC_ID_IAT, 24);
    car.set(METRIC_ID_BOOST, -0.62f);
    car.set(METRIC_ID_SW_LIGHTS, 1);
    boot();
    run(1500);
    shot("dash_idle_cold");

    car.set(METRIC_ID_RPM, 5600);
    car.set(METRIC_ID_SPEED, 96);
    car.set(METRIC_ID_GEAR, 3);
    car.set(METRIC_ID_COOLANT_TEMP, 91);
    car.set(METRIC_ID_FUEL_LEVEL, 9);
    car.set(METRIC_ID_BOOST, 1.05f);
    car.set(METRIC_ID_MIL, 1);
    car.set(METRIC_ID_HIGH_BEAM, 1);
    car.set(METRIC_ID_TURN_RIGHT, 1);
    run(12000);                   // fuel debounce, MIL popup timed out
    shot("dash_driving_lamps");
    car.set(METRIC_ID_RPM, 6700);
    run(400);
    shot("dash_shift");
    CHECK(UI._dash[0].shift, "shift light missing");
    gotoPlain();
    run(300);
    shot("strip_over_screen");
    car.set(METRIC_ID_SEATBELT, 1);
    car.set(METRIC_ID_DOOR_OPEN, 1);
    car.set(METRIC_ID_HANDBRAKE, 1);
    run(600);
    shot("alert_door_over_screen");
    const host::HeapReport h = heapLine("lamps lit, card up");
    CHECK(h.targetPeak + 4096 <= h.budget, "device LVGL peak estimate %zu of %zu",
          h.targetPeak, h.budget);
}

/* Many lamps at once: the strip holds what fits and says how many more. */
SCENARIO(strip_overflow) {
    engineOn();
    car.set(METRIC_ID_SPEED, 50);
    for (uint16_t id : {METRIC_ID_MIL, METRIC_ID_SEATBELT, METRIC_ID_DOOR_OPEN,
                        METRIC_ID_HANDBRAKE, METRIC_ID_HIGH_BEAM, METRIC_ID_CRUISE_ON,
                        METRIC_ID_TURN_LEFT, METRIC_ID_TURN_RIGHT})
        car.set(id, 1);
    car.set(METRIC_ID_FUEL_LEVEL, 5);
    car.set(METRIC_ID_COOLANT_TEMP, 30);
    car.set(METRIC_ID_SSM_KNOCK_CORR, -4);
    boot();
    gotoPlain();
    run(11000);
    size_t on = 0;
    for (size_t i = 0; i < UI._lamps.size(); i++) on += UI._lamps[i].on && UI._lamps[i].strip;
    printf("    %zu lamps lit, strip shows %zu slots, +%d\n", on, UI._stripCount, UI._stripMoreN);
    CHECK(UI._stripCount <= STRIP_SLOTS, "strip overflowed its slots");
    if (on > STRIP_SLOTS) CHECK(UI._stripMoreN != -1, "no +N with %zu lamps", on);
    // The strip must stay on the glass.
    lv_area_t a;
    lv_obj_get_coords(UI._strip, &a);
    CHECK(a.x1 >= 0 && a.x2 < LCD_WIDTH && a.y1 >= 0 && a.y2 < LCD_HEIGHT,
          "strip off screen: %d,%d-%d,%d", a.x1, a.y1, a.x2, a.y2);
    if (ROUND) {
        // Every corner of the pill inside the round glass (radius 120).
        for (int x : {a.x1 + 8, a.x2 - 8})
            for (int y : {a.y1, a.y2}) {
                const float dx = x - 119.5f, dy = y - 119.5f;
                CHECK(dx * dx + dy * dy < 120.0f * 120.0f,
                      "strip corner %d,%d off the round glass", x, y);
            }
    }
    shot("strip_overflow");
}

/* Settings that make no sense must not crash or wedge a lamp. */
SCENARIO(warnings_config_fuzz) {
    const char *bad[] = {
        R"({"lamps":[1,2,3]})",
        R"({"lamps":{"mil":"yes","oil":{"threshold":"x","debounce_ms":-5,"hold_ms":1e12,
            "popup_secs":99999,"decimals":77,"tone":"pink","icon":"nope","rule":"sideways"}}})",
        R"({"lamps":{"custom_1":{"enabled":true,"metric_id":"0x1FFFF"}}})",
        R"({"lamps":{"custom_2":{"enabled":true,"metric_id":-4,"title":"A VERY LONG TITLE THAT DOES NOT FIT AT ALL"}}})",
        R"({"lamps":{"door":{"popup":true},"seatbelt":{"popup":false},"knock":true}})",
        R"(false)", R"(true)", R"(42)", R"("off")",
    };
    Telltales t;
    for (const char *b : bad) {
        JsonDocument d;
        deserializeJson(d, b);
        t.configure(d.as<JsonVariantConst>(), 30000);
        Telemetry.begin(0.35f, 1500);
        t.update(Telemetry, millis());
        for (size_t i = 0; i < t.size(); i++) {
            const Lamp &l = t[i];
            CHECK(l.decimals <= 3, "decimals %u from %s", l.decimals, b);
            CHECK(l.icon < ICON_COUNT, "icon %u from %s", l.icon, b);
            CHECK(strlen(l.title) < sizeof(l.title), "title overflow");
            CHECK(!l.on, "lamp %s on with no data (%s)", l.key, b);
        }
    }
    JsonDocument d;
    deserializeJson(d, R"({"lamps":{"custom_1":{"enabled":true,"metric_id":"0x1FFFF"},
        "oil":{"debounce_ms":-5,"hold_ms":1e12},"door":{"popup":true},
        "seatbelt":{"popup":false}}})");
    t.configure(d.as<JsonVariantConst>(), 30000);
    CHECK(t[t.find("custom_1")].metric == 0, "out-of-range metric id accepted");
    CHECK(t[t.find("oil")].debounceMs == 0 && t[t.find("oil")].holdMs == 60000,
          "durations not clamped: %u %u", t[t.find("oil")].debounceMs, t[t.find("oil")].holdMs);
    CHECK(t[t.find("door")].popup == LampPopup::Repeat, "popup:true changed the mode");
    CHECK(t[t.find("seatbelt")].popup == LampPopup::Off, "popup:false ignored");
}

/* 49.7 days in, millis() wraps. Snoozes and screen changes must not wedge. */
SCENARIO(millis_wrap) {
    engineOn();
    boot();
    gotoPlain();
    host::setMillis(0xFFFFFFFFu - 800);
    car.lastSend = 0;
    car.set(METRIC_ID_SPEED, 30);
    car.set(METRIC_ID_SEATBELT, 1);
    run(600);
    CHECK(alertIsLamp("seatbelt"), "no popup before the wrap");
    UI.acknowledgeAlert();
    UI.nextScreen();                      // a slide straddling the wrap
    run(15000);
    CHECK(millis() < 0x80000000u, "clock did not wrap");
    CHECK(!alertShown(), "snooze broken by the wrap");
    run(20000);
    CHECK(alertShown(), "popup never returned after the wrap");
    // The UI is still being updated at all (a stuck _busyUntilMs stops it).
    car.set(METRIC_ID_SEATBELT, 0);
    run(500);
    CHECK(!alertShown() && !lamp("seatbelt").on, "UI frozen after the wrap");
}

/* Night mode and a lamp card: colours still applied, nothing stranded. */
SCENARIO(config_mode_clears_overlays) {
    engineOn();
    car.set(METRIC_ID_SPEED, 30);
    car.set(METRIC_ID_DOOR_OPEN, 1);
    boot();
    gotoPlain();
    run(500);
    CHECK(alertShown() && UI._stripShown, "setup: nothing to clear");
    Config.enterConfigMode();
    UI.showConfigScreen(Config.apSsid(), Config.apIP().c_str());
    run(1000);
    CHECK(hidden(UI._alertCard) && hidden(UI._strip), "overlays left over the portal");
    shot("config_screen");
}

/* The card-style alert (the round board's only style; the cluster's option):
 * lamp symbol, title and advice, drawn. */
SCENARIO(alert_card_style) {
    engineOn();
    car.set(METRIC_ID_SPEED, 40);
    JsonDocument d = shippedLayout();
    d["watchdog"]["alert_style"] = "card";
    boot(d);
    gotoPlain();
    car.set(METRIC_ID_MIL, 1);
    car.set(METRIC_ID_DTC_COUNT, 3);
    run(500);
    CHECK(alertIsLamp("mil"), "no MIL card");
    CHECK(!hidden(UI._alertImg), "lamp symbol hidden on the card");
    const lv_img_dsc_t *src = (const lv_img_dsc_t *)lv_img_get_src(UI._alertImg);
    CHECK(src && src->header.w == 36,
          "card symbol is %d px", src ? (int)src->header.w : -1);
    CHECK(lv_img_get_zoom(UI._alertImg) == LV_IMG_ZOOM_NONE,
          "alpha symbol zoomed - LVGL 8.3 would draw nothing");
    shot("alert_card_mil");
    car.set(METRIC_ID_DOOR_OPEN, 1);
    run(500);
    CHECK(alertIsLamp("door"), "critical door did not take the card from MIL");
    shot("alert_card_door");
    // Back to a watchdog item: the triangle returns, the symbol goes.
    car.set(METRIC_ID_DOOR_OPEN, 0);
    car.set(METRIC_ID_MIL, 0);
    car.set(METRIC_ID_BOOST, 1.8f);
    run(500);
    CHECK(UI._alertKey == METRIC_ID_BOOST, "boost watchdog not shown (0x%X)", UI._alertKey);
    CHECK(hidden(UI._alertImg) && !hidden(UI._alertIcon), "card kept the lamp layout");
    shot("alert_card_boost");
}

/* The strip switched off builds nothing at all. */
SCENARIO(strip_off_saves_memory) {
    JsonDocument d = shippedLayout();
    d["warnings"]["strip"] = false;
    boot(d);
    CHECK(UI._strip == nullptr, "strip built while switched off");
    engineOn();
    car.set(METRIC_ID_MIL, 1);
    gotoPlain();
    run(500);                             // and nothing dereferences it
    CHECK(lamp("mil").on, "lamp logic affected by the strip being off");
}

/* The strip opens in full when a lamp comes on, then folds to the most
 * urgent fault; information lamps go, indicators hold it open. */
SCENARIO(strip_peek) {
    engineOn();
    JsonDocument d = shippedLayout();
    d["warnings"]["strip_mode"] = "peek";     // the round board's default
    boot(d);
    gotoPlain();
    auto visibleLamps = [] {
        size_t n = 0;
        for (size_t j = 0; j < UI._stripCount && j < STRIP_SLOTS; j++)
            n += !hidden(UI._stripImg[j]);
        return n;
    };
    CHECK(!UI._stripShown, "strip up with nothing lit");

    car.set(METRIC_ID_HIGH_BEAM, 1);
    run(500);
    CHECK(UI._stripShown && visibleLamps() == 1, "high beam not shown on lighting");
    run(7000);
    CHECK(!UI._stripShown, "information lamp still covering the screen after the peek");

    car.set(METRIC_ID_MIL, 1);
    run(500);
    CHECK(UI._stripShown && visibleLamps() == 2, "new lamp did not open the full strip (%zu)",
          visibleLamps());
    run(12000);
    CHECK(UI._stripShown && visibleLamps() == 1, "strip did not fold to the fault (%zu)",
          visibleLamps());
    CHECK(UI._stripIcon[0] == ICON_MIL, "folded badge is not the check-engine lamp");

    car.set(METRIC_ID_SEATBELT, 1);
    car.set(METRIC_ID_DOOR_OPEN, 1);
    run(500);
    CHECK(visibleLamps() == 4, "full strip shows %zu of 4 lamps", visibleLamps());
    shot("strip_peek_full");
    run(7000);
    CHECK(UI._stripCount == 2 && visibleLamps() == 1 && !hidden(UI._stripMore),
          "folded strip is not badge + '+N' (%zu slots)", UI._stripCount);
    CHECK(UI._stripIcon[0] == ICON_DOOR, "badge is not the most urgent lamp (door)");
    shot("strip_peek_folded");

    car.set(METRIC_ID_TURN_LEFT, 1);
    run(20000);
    CHECK(visibleLamps() >= 4, "indicator did not hold the full strip open");
    car.set(METRIC_ID_TURN_LEFT, 0);
    run(1500);
    CHECK(UI._stripCount == 2, "strip did not fold after the indicator (%zu)", UI._stripCount);

    lv_area_t a;
    lv_obj_get_coords(UI._strip, &a);
    CHECK(a.x1 >= 0 && a.x2 < LCD_WIDTH && a.y1 >= 0 && a.y2 < LCD_HEIGHT,
          "strip off screen: %d,%d-%d,%d", a.x1, a.y1, a.x2, a.y2);
}

SCENARIO(strip_always) {
    engineOn();
    JsonDocument d = shippedLayout();
    d["warnings"]["strip_mode"] = "always";
    boot(d);
    gotoPlain();
    car.set(METRIC_ID_HIGH_BEAM, 1);
    run(10000);
    CHECK(UI._stripShown, "strip_mode always folded away an information lamp");

    // With no strip_mode at all, the board's own default applies: always on
    // the cluster (its header band keeps room for the strip), peek on the
    // round glass (where the strip sits over content).
    Telltales t;
    JsonDocument e;
    deserializeJson(e, "{}");
    t.configure(e.as<JsonVariantConst>(), 30000);
    CHECK(t.stripFull() == (LCD_WIDTH != LCD_HEIGHT), "wrong strip default for this board");
}

#if LCD_WIDTH != LCD_HEIGHT
/* The touch calibration wizard (cluster only) owns the screen: no strip, no
 * popup over its instructions, and both back once it is done. */
SCENARIO(calibration_wizard_clear) {
    engineOn();
    car.set(METRIC_ID_SPEED, 30);
    car.set(METRIC_ID_DOOR_OPEN, 1);
    boot();
    gotoPlain();
    run(500);
    CHECK(alertShown() && UI._stripShown, "setup: door popup and strip expected");
    UI.startTouchCalibration();
    run(3000);
    CHECK(hidden(UI._alertCard) && hidden(UI._strip), "overlays drawn over the calibration wizard");
    UI.onCalibrationDrag(300, 0);
    UI.onCalibrationDrag(0, 200);
    run(2500);
    CHECK(alertShown(), "door popup did not come back after calibration");
}
#endif

/* Every screen with lamps lit, by day and by night: the strip must not hide
 * anything that matters on any of them. Pictures only; judged by eye. */
SCENARIO(tour_with_lamps) {
    car.set(METRIC_ID_RPM, 2400);
    car.set(METRIC_ID_SPEED, 62);
    car.set(METRIC_ID_GEAR, 4);
    car.set(METRIC_ID_COOLANT_TEMP, 92);
    car.set(METRIC_ID_OIL_TEMP, 98);
    car.set(METRIC_ID_FUEL_LEVEL, 41);
    car.set(METRIC_ID_BATT_VOLTAGE, 14.1f);
    car.set(METRIC_ID_BOOST, 0.35f);
    car.set(METRIC_ID_IAT, 31);
    car.set(METRIC_ID_THROTTLE, 22);
    car.set(METRIC_ID_ENGINE_LOAD, 38);
    car.set(METRIC_ID_MIL, 1);
    car.set(METRIC_ID_HIGH_BEAM, 1);
    car.set(METRIC_ID_CRUISE_ON, 1);
    car.set(METRIC_ID_TURN_LEFT, 1);
    boot();
    run(12000);                              // MIL popup has timed out
    for (int pass = 0; pass < 2; pass++) {
        car.night = pass == 1;
        run(600);
        for (size_t i = 0; i < UI._screens.size(); i++) {
            gotoScreen((int)i);
            run(300);
            char nm[48];
            snprintf(nm, sizeof nm, "tour_%s_%zu_%s", pass ? "night" : "day", i,
                     Config.layout()["screens"][i]["type"] | "?");
            shot(nm);
        }
    }
}

/* ───────────── trouble codes, oil change, timers, G-meter ─────────────── */

/** A DTC_n channel's value: raw | kind << 16 | module << 18 (MasterPacket.h). */
static float dtc(uint16_t raw, int kind, int module) {
    return (float)((uint32_t)raw | (uint32_t)kind << 16 | (uint32_t)module << 18);
}

/* A v2 layout - the owner's displays - gains the G-meter and the timers once,
 * before the diagnostics screen; deleted in the studio, they stay deleted. */
SCENARIO(migrate_v2_layout) {
    JsonDocument d = shippedLayout();
    d["version"] = 2;
    JsonArray s = d["screens"].as<JsonArray>();
    for (size_t i = s.size(); i-- > 0;)
        if (!strcmp(s[i]["type"] | "", "gmeter") || !strcmp(s[i]["type"] | "", "perf")) s.remove(i);
    const size_t before = s.size();
    boot(d);
    JsonArray now = Config.layout()["screens"].as<JsonArray>();
    CHECK((Config.layout()["version"] | 0) == 7, "version not bumped");
    CHECK(now.size() == before + 2, "screens: %zu, want %zu", now.size(), before + 2);
    const int g = screenOf("gmeter"), p = screenOf("perf"), dg = screenOf("diag");
    CHECK(g >= 0 && p == g + 1 && dg == p + 1, "G-meter %d, timers %d, diagnostics %d", g, p, dg);
    CHECK(g >= 0 && UI._screens[g].gmeter >= 0 && p >= 0 && UI._screens[p].perf >= 0, "not built");
    // Deleted in the studio: a reboot does not bring them back.
    now.remove((size_t)p);
    now.remove((size_t)g);
    Config.persistLayout();
    Config.begin();
    CHECK(Config.layout()["screens"].size() == before, "came back after being deleted");
    CHECK(!Config.migrateLayout(), "migration ran twice");
}

/* The master read P0700 (engine) and P1718 (transmission): the check-engine
 * card names them, one at a time. With the car's lamp off and a code still
 * there, the codes card comes up once - and lights no check-engine symbol. */
SCENARIO(trouble_code_card) {
    engineOn();
    car.set(METRIC_ID_MIL, 1);
    car.set(METRIC_ID_DTC_COUNT, 1);
    car.set(METRIC_ID_DTC_TOTAL, 2);
    car.set(METRIC_ID_DTC_1, dtc(0x0700, 0, 0));
    car.set(METRIC_ID_DTC_2, dtc(0x1718, 0, 1));
    boot();
    gotoPlain();
    UI._lamps._snoozeMs = 0;
    run(800);
    CHECK(alertIsLamp("mil"), "check-engine card not up");
    auto seen = [&]() { return alertName() + " | " + alertDetail(); };
    // One code at a time, the next every 3 s.
    std::string a = seen();
    for (int k = 0; k < 8 && a.find("P0700") == std::string::npos; k++) { run(500); a = seen(); }
    CHECK(a == "P0700 1/2 | Transmission asks for the lamp", "first code: '%s'", a.c_str());
    shot("trouble_code_card_1");
    std::string b = a;
    for (int k = 0; k < 8 && b == a; k++) { run(500); b = seen(); }
    CHECK(b == "P1718 TCM 2/2 | AT CAN communication circuit", "second code: '%s'", b.c_str());
    shot("trouble_code_card_2");
    CHECK(!lamp("codes").on, "the codes card stands down while the check-engine card names them");

    // The car's lamp goes out; a pending code is left.
    UI._lamps.acknowledge((size_t)UI._lamps.find("mil"), millis());
    car.set(METRIC_ID_MIL, 0);
    car.set(METRIC_ID_DTC_TOTAL, 1);
    car.set(METRIC_ID_DTC_1, dtc(0x0171, 1, 0));
    car.drop(METRIC_ID_DTC_2);
    run(1500);
    CHECK(alertIsLamp("codes"), "codes card not up with the lamp off");
    CHECK(seen() == "P0171 PENDING | System too lean B1", "pending code: '%s'", seen().c_str());
    uint32_t rgb; bool lit;
    CHECK(!UI._lamps.iconState(ICON_MIL, rgb, lit), "a check-engine symbol lit with the car's lamp off");
    CHECK(!UI._lamps.onStrip((size_t)UI._lamps.find("codes")), "the codes card is on the strip");
    shot("trouble_code_card_pending");

    // A BIU body code (module 2: B0221) shows its BIU module badge & Subaru BM description.
    car.set(METRIC_ID_DTC_1, dtc(0x8221, 0, 2));
    run(600);
    CHECK(seen() == "B0221 BIU | Wiper deicer / lighting circuit", "BIU code: '%s'", seen().c_str());
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* Oil change due: amber for the last 500 km, then overdue, gone once reset. */
SCENARIO(service_lamp) {
    engineOn();
    car.set(METRIC_ID_SERVICE_KM, 4000);
    boot();
    gotoPlain();
    run(1500);
    CHECK(!lamp("service").on, "service lamp on 4000 km before");
    car.set(METRIC_ID_SERVICE_KM, 320);
    run(1500);
    CHECK(lamp("service").on && alertIsLamp("service"), "service lamp/card not up at 320 km");
    CHECK(alertDetail() == (ROUND ? "320 km" : "BOOK THE SERVICE"), "card: '%s'", alertDetail().c_str());
    if (!ROUND) CHECK(alertValue() == "320 km", "value: '%s'", alertValue().c_str());
    shot("service_lamp");
    car.set(METRIC_ID_SERVICE_KM, -120);
    run(800);
    char v[32];
    UI._lamps.valueText((size_t)UI._lamps.find("service"), v, sizeof v);
    CHECK(!strcmp(v, "OVERDUE 120 km"), "overdue: '%s'", v);
    car.set(METRIC_ID_SERVICE_KM, 7500);
    run(1500);
    CHECK(!lamp("service").on, "still on after the oil change");
}

/* 0-100, 80-120 and the quarter mile, timed here from the speed the master
 * sends: whole km/h every 100 ms, a steady 10.8 km/h a second to 140. */
SCENARIO(perf_timers) {
    engineOn();
    boot();
    gotoType("perf");
    run(1500);                                   // standing still: armed
    const PerfView &pv = UI._perfViews[0];
    CHECK(std::string(lv_label_get_text(pv.status)) == "READY - GO", "status '%s'",
          lv_label_get_text(pv.status));
    const uint32_t t0 = millis();
    for (int k = 0; k < 220; k++) {
        const double s = (millis() - t0) / 1000.0;
        car.set(METRIC_ID_SPEED, (float)(long)std::min(140.0, 10.8 * s));
        car.set(METRIC_ID_RPM, (float)(1500 + 30 * std::min(140.0, 10.8 * s)));
        if (k == 50) shot("perf_timers_running");
        run(100);
    }
    const PerfTimer &p = UI._perf;
    const float z = p.last(PerfTimer::ZERO_100).secs, m = p.last(PerfTimer::MID_80_120).secs,
                q = p.last(PerfTimer::QUARTER).secs, trap = p.last(PerfTimer::QUARTER).trapKmh;
    CHECK(fabsf(z - 9.26f) < 0.15f, "0-100 %.2f s, truth 9.26", z);
    CHECK(fabsf(m - 3.70f) < 0.15f, "80-120 %.2f s, truth 3.70", m);
    CHECK(fabsf(q - 16.82f) < 0.2f && fabsf(trap - 140) < 1.5f, "quarter %.2f s @ %.0f, truth 16.82 @ 140", q, trap);
    run(300);
    char want[16];
    snprintf(want, sizeof want, "%.2fs", z);
    CHECK(std::string(lv_label_get_text(pv.val[0])) == want, "0-100 shows '%s'", lv_label_get_text(pv.val[0]));
    shot("perf_timers");
    // A lift before 100: no time.
    car.set(METRIC_ID_SPEED, 0);
    run(1500);
    for (int k = 0; k < 60; k++) {
        const double s = k / 10.0;
        car.set(METRIC_ID_SPEED, (float)(long)(s < 4 ? 10.8 * s : 43 - 8 * (s - 4)));
        run(100);
    }
    CHECK(fabsf(p.last(PerfTimer::ZERO_100).secs - z) < 1e-6f, "a lifted run replaced the time");
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* The G-meter: braking in a right-hand bend puts the dot low and right. */
SCENARIO(gmeter_screen) {
    engineOn();
    boot();
    gotoType("gmeter");
    run(800);
    const GMeterView &g = UI._gmeters[0];
    CHECK(hidden(g.dot), "a dot with no G known");
    car.set(METRIC_ID_LAT_ACCEL, -0.5f);         // right-hand bend
    car.set(METRIC_ID_LON_ACCEL, -0.3f);         // braking
    run(2500);
    CHECK(!hidden(g.dot), "no dot");
    const int x = lv_obj_get_x(g.dot) + 8, y = lv_obj_get_y(g.dot) + 8;
    CHECK(fabsf(x - (g.cx + 0.5f * g.r)) <= 3 && fabsf(y - (g.cy + 0.3f * g.r)) <= 3,
          "dot at %d,%d; want %.0f,%.0f", x, y, g.cx + 0.5f * g.r, g.cy + 0.3f * g.r);
    CHECK(std::string(lv_label_get_text(g.lat)) == "R 0.50" && std::string(lv_label_get_text(g.lon)) == "BRK 0.30",
          "readouts '%s' '%s'", lv_label_get_text(g.lat), lv_label_get_text(g.lon));
    shot("gmeter");
    car.set(METRIC_ID_LAT_ACCEL, 3.0f);          // beyond the rim: held at it
    car.set(METRIC_ID_LON_ACCEL, 0);
    run(3000);
    const int x2 = lv_obj_get_x(g.dot) + 8;
    CHECK(x2 >= g.cx - g.r - 1 && x2 <= g.cx - g.r + 3, "dot not held at the rim: %d (rim %d)", x2, g.cx - g.r);
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* ───────────────────────────── parking screen ──────────────────────────── */

static std::string text(lv_obj_t *l) { return lv_label_get_text(l); }
/** Where the wheel's top stripe points: its outer end, from the centre [deg,
 *  clockwise from twelve o'clock]. */
static float stripeAt(const ParkView &v) {
    const lv_point_t *p = v.pts + 6;
    const float x = lv_obj_get_x(v.line[3]) + p[1].x - v.cx, y = lv_obj_get_y(v.line[3]) + p[1].y - v.cy;
    return atan2f(x, -y) * 57.29578f;
}

/* The wheel turns as the driver has it: 125 degrees to the left puts the
 * stripe at the top of the rim 125 degrees anticlockwise, the arc runs from
 * the top to the left, and the angle reads 125 - LEFT; within straight_deg
 * of the centre it says STRAIGHT, in green. No angle from the master: "--". */
SCENARIO(park_screen) {
    engineOn();
    boot();
    gotoType("park");
    run(800);
    CHECK(screenOf("park") >= 0 && (int)UI._active == screenOf("park"), "no parking screen in the shipped layout");
    const ParkView &v = UI._parks[0];
    CHECK(v.metric == METRIC_ID_STEERING_ANGLE && v.steerMax == 540 && v.straight == 10,
          "the shipped layout's parking screen: metric %04X, lock %.0f, straight %.0f",
          v.metric, v.steerMax, v.straight);
    CHECK(text(v.value) == "--" && text(v.word) == "NO STEERING ANGLE" && hidden(v.line[3]),
          "no angle: '%s' '%s'", text(v.value).c_str(), text(v.word).c_str());
    shot("park_no_angle");

    car.set(METRIC_ID_STEERING_ANGLE, 4);
    run(2500);
    CHECK(text(v.value) == "4\xC2\xB0" && text(v.word) == "STRAIGHT", "4 deg: '%s' '%s'",
          text(v.value).c_str(), text(v.word).c_str());
    CHECK(lv_obj_get_style_text_color(v.word, 0).full == lv_color_hex(UI_OK).full, "STRAIGHT not in green");
    CHECK(fabsf(stripeAt(v) + 4) < 2.5f, "stripe at %.1f deg, want -4", stripeAt(v));
    shot("park_straight");

    car.set(METRIC_ID_STEERING_ANGLE, 125);
    run(2500);
    CHECK(text(v.value) == "125\xC2\xB0" && text(v.word).find("LEFT") != std::string::npos,
          "125 deg: '%s' '%s'", text(v.value).c_str(), text(v.word).c_str());
    CHECK(fabsf(stripeAt(v) + 125) < 2.5f, "stripe at %.1f deg, want -125", stripeAt(v));
    CHECK(lv_arc_get_value(v.lock) == -125, "lock arc at %d, want -125", lv_arc_get_value(v.lock));
    CHECK(lv_obj_get_style_text_color(v.word, 0).full != lv_color_hex(UI_OK).full, "turned, still green");
    shot("park_left");

    car.set(METRIC_ID_STEERING_ANGLE, -600);               // past full lock
    run(3000);
    CHECK(text(v.value) == "600\xC2\xB0" && text(v.word).find("RIGHT") != std::string::npos,
          "-600 deg: '%s' '%s'", text(v.value).c_str(), text(v.word).c_str());
    CHECK(lv_arc_get_value(v.lock) == 540, "the lock arc not held at full lock: %d", lv_arc_get_value(v.lock));
    CHECK(fabsf(stripeAt(v) - 240) < 2.5f || fabsf(stripeAt(v) + 120) < 2.5f,
          "stripe at %.1f deg, want 600 clockwise (240 = -120)", stripeAt(v));
    shot("park_right_full");

    car.drop(METRIC_ID_STEERING_ANGLE);                    // the angle goes stale
    run(3000);
    CHECK(text(v.value) == "--" && hidden(v.line[0]), "a stale angle still shown: '%s'", text(v.value).c_str());
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* The shipped parking screen's rule (show_when gear R, back after 10 s or at
 * once above 15 km/h): reverse brings it up, wherever the driver was; out of
 * reverse it goes back to that screen 10 s later - not while shuffling
 * between R and D - or at once driving off. A swipe meanwhile is the driver's
 * choice and stays. The lever's R does it too. */
SCENARIO(auto_screen_reverse) {
    engineOn();
    car.set(METRIC_ID_STEERING_ANGLE, -30);
    boot();
    const int park = screenOf("park"), start = 1;
    gotoScreen(start);
    CHECK((int)UI._active == start, "not on screen %d", start);
    car.set(METRIC_ID_REVERSE, 1);
    run(800);
    CHECK((int)UI._active == park, "reverse: on screen %zu, want the parking screen %d", UI._active, park);
    car.set(METRIC_ID_REVERSE, 0);                         // R - D - R while parking
    run(4000);
    CHECK((int)UI._active == park, "went back 4 s after reverse");
    car.set(METRIC_ID_REVERSE, 1);
    run(3000);
    car.set(METRIC_ID_REVERSE, 0);
    run(8000);
    CHECK((int)UI._active == park, "went back 8 s after the second reverse");
    run(3000);
    CHECK((int)UI._active == start, "not back on screen %d 11 s after reverse: %zu", start, UI._active);

    // Driving off: back at once.
    car.set(METRIC_ID_REVERSE, 1);
    run(800);
    CHECK((int)UI._active == park, "second time: not shown");
    car.set(METRIC_ID_REVERSE, 0);
    car.set(METRIC_ID_SPEED, 20);
    run(1200);
    CHECK((int)UI._active == start, "driving off at 20 km/h: still on %zu", UI._active);
    car.set(METRIC_ID_SPEED, 0);

    // A swipe while it is up: the driver's screen stays.
    car.set(METRIC_ID_REVERSE, 1);
    run(800);
    UI.nextScreen();
    run(600);
    const size_t chosen = UI._active;
    car.set(METRIC_ID_REVERSE, 0);
    run(12000);
    CHECK(UI._active == chosen && (int)chosen != park, "the swiped-to screen %zu did not stay: %zu", chosen, UI._active);

    // Already on it by hand: reverse ending does not take it away.
    gotoScreen(park);
    car.set(METRIC_ID_REVERSE, 1);
    run(800);
    car.set(METRIC_ID_REVERSE, 0);
    run(12000);
    CHECK((int)UI._active == park, "chosen by hand, it was taken away");

    // The gear lever's R (no reverse switch on the bus) does it too.
    gotoScreen(start);
    car.drop(METRIC_ID_REVERSE);
    car.set(METRIC_ID_GEAR_LEVER, 'R');
    run(800);
    CHECK((int)UI._active == park, "the lever's R did not bring it up");
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    run(11000);
    CHECK((int)UI._active == start, "not back after the lever left R: %zu", UI._active);
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* No rule on any screen: reverse leaves the display alone. */
SCENARIO(auto_screen_none) {
    JsonDocument d = noAutoScreens();
    engineOn();
    boot(d);
    gotoScreen(1);
    car.set(METRIC_ID_REVERSE, 1);
    car.set(METRIC_ID_SPEED, 120);
    run(1500);
    CHECK(UI._active == 1 && UI._auto.rules() == 0, "no rules, and the screen changed: %zu", UI._active);
}

/** Give screen @p type a rule (show_when, back_after_s, back_now_when). */
static void ruleOn(JsonDocument &d, const char *type, const char *json) {
    for (JsonObject sc : d["screens"].as<JsonArray>())
        if (!strcmp(sc["type"] | "", type)) {
            JsonDocument r;
            deserializeJson(r, json);
            for (JsonPairConst kv : r.as<JsonObjectConst>()) sc[kv.key()] = kv.value();
            return;
        }
    printf("no %s screen\n", type);
    exit(3);
}

/* Rules on any screen and any value: the G-meter above 100 km/h (back at
 * once), the timers above 6000 rpm in third (back 2 s later). The timers'
 * rule coming to hold takes over from the G-meter's; when it stops, the
 * G-meter's still holds, so that comes back - and then the screen the driver
 * had. A value the display has not got holds nothing; a rule that will not
 * read is left out whole; the gear counts the lever's letter and the gear
 * number alike. */
SCENARIO(auto_screen_conditions) {
    JsonDocument d = noAutoScreens();
    ruleOn(d, "gmeter", R"({"show_when":[{"metric_id":"0x010D","op":">","value":100}],"back_after_s":0})");
    ruleOn(d, "perf", R"({"show_when":[{"metric_id":"0x010C","op":">=","value":6000},{"gear":"3"}],
                          "back_after_s":2})");
    ruleOn(d, "diag", R"({"show_when":[{"metric_id":"0x010D","op":"~","value":1}]})");
    engineOn();
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_GEAR, 2);
    boot(d);
    const int start = 1, g = screenOf("gmeter"), p = screenOf("perf");
    gotoScreen(start);
    CHECK(UI._auto.rules() == 2, "rules: %zu, want 2 (the unreadable one left out)", UI._auto.rules());
    bool warned = false;
    for (auto &l : host::logs) warned |= l.find("will not read") != std::string::npos;
    CHECK(warned, "the unreadable rule not said");

    car.set(METRIC_ID_SPEED, 110);
    run(800);
    CHECK((int)UI._active == g, "110 km/h: on %zu, want the G-meter %d", UI._active, g);
    car.set(METRIC_ID_RPM, 6500);                          // in second: not yet
    run(800);
    CHECK((int)UI._active == g, "6500 rpm in second: moved to %zu", UI._active);
    car.set(METRIC_ID_GEAR, 3);                            // the lever still says D
    run(800);
    CHECK((int)UI._active == p, "6500 rpm in third: on %zu, want the timers %d", UI._active, p);
    car.set(METRIC_ID_RPM, 3000);
    run(1000);
    CHECK((int)UI._active == p, "went before its 2 s");
    run(2000);
    CHECK((int)UI._active == g, "after the timers' wait: on %zu, want the G-meter again %d", UI._active, g);
    car.set(METRIC_ID_SPEED, 90);
    run(800);
    CHECK((int)UI._active == start, "90 km/h: on %zu, want screen %d at once", UI._active, start);

    car.drop(METRIC_ID_SPEED);                             // no speed at all: "above 100" never holds
    run(2500);
    car.set(METRIC_ID_RPM, 6500);
    car.drop(METRIC_ID_GEAR);
    car.set(METRIC_ID_GEAR_LEVER, '3');                    // a manual's lever reading "3"
    run(800);
    CHECK((int)UI._active == p, "the lever in 3 at 6500 rpm: on %zu, want the timers", UI._active);
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* What keeps the rules from nagging: a condition must hold hold_ms before
 * its screen comes up (a one-sample spike does nothing); max_s gives the
 * driver's screen back while the condition still holds, and it does not
 * return until the condition has been clear CLEAR_MS; a swipe likewise, so a
 * flicker of the condition right after a swipe is not a new event. */
SCENARIO(auto_screen_hold_and_cap) {
    JsonDocument d = noAutoScreens();
    ruleOn(d, "gmeter", R"({"show_when":[{"metric_id":"0x010D","op":">","value":100}],"hold_ms":400,
                            "max_s":3,"back_after_s":0})");
    engineOn();
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_SPEED, 80);
    boot(d);
    const int start = 1, g = screenOf("gmeter");
    gotoScreen(start);

    car.set(METRIC_ID_SPEED, 110);                         // a 200 ms spike: under hold_ms
    run(200);
    car.set(METRIC_ID_SPEED, 80);
    run(800);
    CHECK((int)UI._active == start, "a 200 ms spike brought up %zu", UI._active);

    car.set(METRIC_ID_SPEED, 110);
    run(300);
    CHECK((int)UI._active == start, "up before its hold_ms 400");
    run(300);
    CHECK((int)UI._active == g, "held 600 ms: on %zu, want the G-meter %d", UI._active, g);
    run(3200);
    CHECK((int)UI._active == start, "max_s 3: still on %zu with the speed held", UI._active);
    run(5000);
    CHECK((int)UI._active == start, "max_s: came back while still above 100 (%zu)", UI._active);
    car.set(METRIC_ID_SPEED, 80);                          // clear under CLEAR_MS: still done
    run(500);
    car.set(METRIC_ID_SPEED, 110);
    run(1000);
    CHECK((int)UI._active == start, "max_s: a 500 ms dip re-armed it (%zu)", UI._active);
    car.set(METRIC_ID_SPEED, 80);                          // clear for longer: armed again
    run(1500);
    car.set(METRIC_ID_SPEED, 110);
    run(800);
    CHECK((int)UI._active == g, "clear 1.5 s then over 100 again: on %zu, want the G-meter", UI._active);

    UI.nextScreen();                                       // the driver swipes away
    run(400);
    const size_t chosen = UI._active;
    CHECK((int)chosen != g, "the swipe did not move");
    car.set(METRIC_ID_SPEED, 80);
    run(400);
    car.set(METRIC_ID_SPEED, 110);
    run(1500);
    CHECK(UI._active == chosen, "a flicker after the swipe brought it back: %zu", UI._active);
    car.set(METRIC_ID_SPEED, 80);
    run(1500);
    car.set(METRIC_ID_SPEED, 110);
    run(800);
    CHECK((int)UI._active == g, "after a real clear: on %zu, want the G-meter", UI._active);
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* A version 4 layout (this firmware's first parking screen): its switch
 * becomes the rule it stood for, or nothing where it was off; the key goes. */
SCENARIO(migrate_v4_layout) {
    JsonDocument d = shippedLayout();
    d["version"] = 4;
    JsonArray s = d["screens"].as<JsonArray>();
    for (JsonObject sc : s)
        if (!strcmp(sc["type"] | "", "park")) {
            sc.remove("show_when"); sc.remove("back_after_s"); sc.remove("back_now_when");
        }
    JsonObject off = s.add<JsonObject>();                  // a second one, switched off
    off["id"] = "park2"; off["type"] = "park"; off["auto_reverse"] = false;
    boot(d);
    JsonArray now = Config.layout()["screens"].as<JsonArray>();
    CHECK((Config.layout()["version"] | 0) == 7, "version not bumped");
    const int k = screenOf("park");
    JsonObject a = now[k], b = now[now.size() - 1];
    CHECK(!strcmp(a["show_when"][0]["gear"] | "", "R") && (a["back_after_s"] | 0) == 10 &&
          (a["back_now_when"][0]["value"] | 0) == 15, "the switch on: not the reverse rule");
    CHECK(b["show_when"].isNull() && b["auto_reverse"].isNull(), "the switch off: a rule, or the key left");
    CHECK(UI._auto.rules() == 1 && UI._auto._rules[0].screen == (size_t)k, "rules: %zu", UI._auto.rules());
    CHECK(!Config.migrateLayout(), "migration ran twice");
}

/* A version 5 layout gains the car from above once, before diagnostics;
 * deleted in the studio, it stays deleted. (The round board: the cluster's
 * LVGL heap has no room for it beside a full layout.) */
SCENARIO(migrate_v5_layout) {
    JsonDocument d = shippedLayout();
    d["version"] = 5;
    JsonArray s = d["screens"].as<JsonArray>();
    for (size_t i = s.size(); i-- > 0;)
        if (!strcmp(s[i]["type"] | "", "car")) s.remove(i);
    const size_t before = s.size();
    boot(d);
    JsonArray now = Config.layout()["screens"].as<JsonArray>();
    CHECK((Config.layout()["version"] | 0) == 7, "version not bumped");
    if (!ROUND) {
        // Offered in the studio, not added: no room for it in the LVGL heap
        // beside a layout like the example one.
        CHECK(now.size() == before && screenOf("car") < 0, "the cluster gained a car screen");
        return;
    }
    CHECK(now.size() == before + 1, "screens: %zu, want %zu", now.size(), before + 1);
    const int c = screenOf("car"), dg = screenOf("diag");
    CHECK(c >= 0 && dg == c + 1 && UI._screens[c].car >= 0, "car %d, diagnostics %d", c, dg);
    now.remove((size_t)c);
    Config.persistLayout();
    Config.begin();
    CHECK(Config.layout()["screens"].size() == before, "came back after being deleted");
    CHECK(!Config.migrateLayout(), "migration ran twice");
}

/* A version 6 layout - the owner's displays - gains the attitude indicator
 * once, before diagnostics; deleted in the studio, it stays deleted. What
 * the owner took out under version 6 stays out: the car from above, and the
 * parking screen's reverse rule (version 5's step runs only below 5). */
SCENARIO(migrate_v6_layout) {
    JsonDocument d = shippedLayout();
    d["version"] = 6;
    JsonArray s = d["screens"].as<JsonArray>();
    for (size_t i = s.size(); i-- > 0;)
        if (!strcmp(s[i]["type"] | "", "horizon") || !strcmp(s[i]["type"] | "", "car")) s.remove(i);
    for (JsonObject sc : s)
        if (!strcmp(sc["type"] | "", "park")) {
            sc.remove("show_when"); sc.remove("back_after_s"); sc.remove("back_now_when");
        }
    const size_t before = s.size();
    boot(d);
    JsonArray now = Config.layout()["screens"].as<JsonArray>();
    CHECK((Config.layout()["version"] | 0) == 7, "version not bumped");
    CHECK(now.size() == before + 1, "screens: %zu, want %zu", now.size(), before + 1);
    const int h = screenOf("horizon"), dg = screenOf("diag");
    CHECK(h >= 0 && dg == h + 1 && UI._screens[h].horizon >= 0, "attitude %d, diagnostics %d", h, dg);
    CHECK(screenOf("car") < 0, "the car from above came back");
    const int k = screenOf("park");
    CHECK(k >= 0 && now[k]["show_when"].isNull() && UI._auto.rules() == 0,
          "the parking screen's reverse rule came back");
    now.remove((size_t)h);
    Config.persistLayout();
    Config.begin();
    CHECK(Config.layout()["screens"].size() == before, "came back after being deleted");
    CHECK(!Config.migrateLayout(), "migration ran twice");
}

/* A version 3 layout - the owner's displays - gains the parking screen once,
 * before diagnostics; deleted in the studio, it stays deleted. */
SCENARIO(migrate_v3_layout) {
    JsonDocument d = shippedLayout();
    d["version"] = 3;
    JsonArray s = d["screens"].as<JsonArray>();
    for (size_t i = s.size(); i-- > 0;)
        if (!strcmp(s[i]["type"] | "", "park")) s.remove(i);
    const size_t before = s.size();
    boot(d);
    JsonArray now = Config.layout()["screens"].as<JsonArray>();
    CHECK((Config.layout()["version"] | 0) == 7, "version not bumped");
    CHECK(now.size() == before + 1, "screens: %zu, want %zu", now.size(), before + 1);
    const int k = screenOf("park"), dg = screenOf("diag");
    CHECK(k >= 0 && dg == k + 1, "parking %d, diagnostics %d", k, dg);
    CHECK(k >= 0 && UI._screens[k].park >= 0 && UI._auto.rules() == 1 && UI._auto._rules[0].screen == (size_t)k,
          "not built, or not with the reverse rule");
    CHECK(screenOf("gmeter") >= 0 && screenOf("perf") >= 0, "the version 3 screens went");
    now.remove((size_t)k);
    Config.persistLayout();
    Config.begin();
    CHECK(Config.layout()["screens"].size() == before, "came back after being deleted");
    CHECK(!Config.migrateLayout(), "migration ran twice");
}

/** The car body's top and bottom edges on screen. */
static int carYTop(const CarView &v) { return lv_obj_get_y(v.body); }
static int carYBottom(const CarView &v) { return lv_obj_get_y(v.body) + lv_obj_get_height(v.body); }

/* ───────────────────────── the attitude indicator ──────────────────────── */

/** The shipped layout with an attitude indicator at the front. */
static JsonDocument withHorizon() {
    JsonDocument d = noAutoScreens();
    JsonArray s = d["screens"].as<JsonArray>();
    JsonDocument old;
    old.set(s);
    s.clear();
    JsonObject h = s.add<JsonObject>();
    h["id"] = "horizon"; h["type"] = "horizon";
    for (JsonVariantConst v : old.as<JsonArrayConst>()) s.add(v);
    return d;
}

/* The road's slope and bank, as an aircraft's attitude indicator: the horizon
 * moves down the dial as the nose goes up and turns against the bank; the
 * readouts say it in % and degrees, and which side is low. Nothing known: the
 * dial drawn level and dimmed, dashes. */
SCENARIO(horizon_screen) {
    engineOn();
    JsonDocument d = withHorizon();
    boot(d);
    gotoType("horizon");
    run(500);
    CHECK(UI._screens[UI._active].horizon == 0, "not on the attitude indicator");
    HorizonView &v = UI._horizons[0];
    auto txt = [](lv_obj_t *l) { return std::string(lv_label_get_text(l)); };
    CHECK(txt(v.grade) == "--" && txt(v.bank) == "--" && !v.draw->ok, "nothing known: '%s' '%s'",
          txt(v.grade).c_str(), txt(v.bank).c_str());
    shot("horizon_nothing");

    car.set(METRIC_ID_ROAD_PITCH, 0); car.set(METRIC_ID_ROAD_GRADE, 0); car.set(METRIC_ID_ROAD_ROLL, 0);
    run(1500);
    CHECK(v.draw->ok && txt(v.grade) == "0.0%" && txt(v.gradeSub) == "LEVEL" && txt(v.bankSub) == "LEVEL",
          "level: '%s' '%s'", txt(v.grade).c_str(), txt(v.bankSub).c_str());
    shot("horizon_level");

    car.set(METRIC_ID_ROAD_PITCH, 6.0f); car.set(METRIC_ID_ROAD_GRADE, 10.5f); car.set(METRIC_ID_ROAD_ROLL, 4.0f);
    run(3000);         // the readouts glide, as every value on the screens
    CHECK(txt(v.grade) == "+10.5%" && txt(v.gradeSub) == "UP 6.0\xC2\xB0", "uphill: '%s' '%s'",
          txt(v.grade).c_str(), txt(v.gradeSub).c_str());
    CHECK(txt(v.bank) == "4.0\xC2\xB0" && txt(v.bankSub) == "RIGHT LOW", "right side low: '%s' '%s'",
          txt(v.bank).c_str(), txt(v.bankSub).c_str());
    CHECK(std::fabs(v.draw->pitch - 6.0f) < 0.05f && std::fabs(v.draw->roll - 4.0f) < 0.05f,
          "drawn at 6 / 4 deg: %.2f / %.2f", v.draw->pitch, v.draw->roll);
    shot("horizon_uphill_right_low");

    car.set(METRIC_ID_ROAD_PITCH, -8.0f); car.set(METRIC_ID_ROAD_GRADE, -14.1f); car.set(METRIC_ID_ROAD_ROLL, -12.0f);
    run(3000);         // the readouts glide, as every value on the screens
    CHECK(txt(v.grade) == "-14.1%" && txt(v.gradeSub) == "DOWN 8.0\xC2\xB0" && txt(v.bankSub) == "LEFT LOW",
          "downhill, left low: '%s' '%s' '%s'", txt(v.grade).c_str(), txt(v.gradeSub).c_str(), txt(v.bankSub).c_str());
    shot("horizon_downhill_left_low");
}

/* The Lineartronic CVT on one screen: the lever's letter with the step
 * beside it (the virtual gear in D, M1-M6 in the manual gate with the shifts
 * allowed), the mode, the pulley ratio on its bar, the torque converter
 * (OPEN / SLIP / LOCK, one box lit) with its slip, and the CVT fluid - amber
 * from 110, red from 120 degrees. Nothing known: dashes, no box lit. */
SCENARIO(cvt_screen) {
    engineOn();
    JsonDocument d = noAutoScreens();
    {
        JsonArray s = d["screens"].as<JsonArray>();
        JsonDocument old;
        old.set(s);
        s.clear();
        JsonObject c = s.add<JsonObject>();
        c["id"] = "cvt"; c["type"] = "cvt";
        for (JsonVariantConst v : old.as<JsonArrayConst>()) s.add(v);
    }
    boot(d);
    gotoType("cvt");
    run(400);
    CHECK(UI._screens[UI._active].cvt == 0, "not on the CVT screen");
    CvtView &v = UI._cvts[0];
    auto txt = [](lv_obj_t *l) { return std::string(lv_label_get_text(l)); };
    auto lit = [&](int i) {
        return lv_obj_get_style_bg_color(v.tc[i], 0).full == lv_color_hex(uiAccent()).full;
    };
    CHECK(txt(v.gear) == "--" && txt(v.ratio) == "--" && !lit(0) && !lit(1) && !lit(2),
          "nothing known: '%s' '%s'", txt(v.gear).c_str(), txt(v.ratio).c_str());
    shot("cvt_nothing");

    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_GEAR, 2);
    car.set(METRIC_ID_CVT_MODE, 0);
    car.set(METRIC_ID_CVT_RATIO, 1.95f);
    car.set(METRIC_ID_TC_STATE, 1);
    car.set(METRIC_ID_TC_SLIP, 140);
    car.set(METRIC_ID_ATF_TEMP, 78);
    run(600);
    CHECK(txt(v.gear) == "D" && txt(v.step) == "2" && txt(v.mode) == "AUTO" && txt(v.ratio) == "1.95 : 1",
          "D2: '%s' '%s' '%s' '%s'", txt(v.gear).c_str(), txt(v.step).c_str(), txt(v.mode).c_str(),
          txt(v.ratio).c_str());
    CHECK(lit(1) && !lit(0) && !lit(2) && txt(v.slip) == "SLIP 140 rpm", "slipping: box %d%d%d, '%s'",
          lit(0), lit(1), lit(2), txt(v.slip).c_str());
    CHECK(lv_bar_get_value(v.bar) > 500 && lv_bar_get_value(v.bar) < 600, "ratio 1.95 on the bar: %d",
          (int)lv_bar_get_value(v.bar));
    shot("cvt_drive");

    car.set(METRIC_ID_GEAR_LEVER, 'M');
    car.set(METRIC_ID_CVT_MODE, 1);
    car.set(METRIC_ID_GEAR_MANUAL, 4);
    car.set(METRIC_ID_SHIFT_UP_OK, 1);
    car.set(METRIC_ID_SHIFT_DOWN_OK, 1);
    car.set(METRIC_ID_TC_STATE, 2);
    car.set(METRIC_ID_TC_SLIP, 0);
    car.set(METRIC_ID_CVT_RATIO, 1.15f);
    car.set(METRIC_ID_ATF_TEMP, 112);
    run(600);
    CHECK(txt(v.gear) == "M" && txt(v.step) == "4" && txt(v.mode) == "MANUAL" &&
          txt(v.arrows) == LV_SYMBOL_UP "\n" LV_SYMBOL_DOWN, "M4: '%s' '%s' '%s' '%s'", txt(v.gear).c_str(),
          txt(v.step).c_str(), txt(v.mode).c_str(), txt(v.arrows).c_str());
    CHECK(lit(2) && !lit(1) && v.lastAtfRgb == uiWarn(), "locked, fluid 112: amber (%06X)", (unsigned)v.lastAtfRgb);
    shot("cvt_manual");
    car.set(METRIC_ID_ATF_TEMP, 121);
    car.set(METRIC_ID_CVT_MODE, 2);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_GEAR, 6);
    run(600);
    CHECK(v.lastAtfRgb == uiCrit() && txt(v.mode) == "NEUTRAL IDLE" && txt(v.step).empty() && txt(v.arrows).empty(),
          "neutral idle, fluid 121: red, no step or arrows: '%s' '%s'", txt(v.mode).c_str(), txt(v.step).c_str());
}

/* ──────────────────────────── the car from above ───────────────────────── */

/** The shipped layout with a car-from-above screen at the front. */
static JsonDocument withCarScreen(const char *extra = "{}") {
    JsonDocument d = noAutoScreens();
    JsonDocument c;
    deserializeJson(c, extra);
    JsonArray s = d["screens"].as<JsonArray>();
    JsonDocument old;
    old.set(s);
    s.clear();
    JsonObject car = s.add<JsonObject>();
    car["id"] = "car"; car["type"] = "car";
    for (JsonPairConst kv : c.as<JsonObjectConst>()) car[kv.key()] = kv.value();
    for (JsonVariantConst v : old.as<JsonArrayConst>()) s.add(v);
    return d;
}
/** Where a line's last point is, in its parent. */
static void lineEnd(lv_obj_t *l, int &x, int &y) {
    const lv_line_t *ln = (const lv_line_t *)l;
    const lv_point_t &p = ln->point_array[ln->point_num - 1];
    x = lv_obj_get_x(l) + p.x;
    y = lv_obj_get_y(l) + p.y;
}

/* What is open, in amber, swung out; the rest shut, in grey; nothing known,
 * said so. The indicators light their corners, the lights the headlamps. The
 * path goes ahead in a drive gear and back in reverse, bending the way the
 * wheel is turned. */
SCENARIO(car_screen) {
    engineOn();
    JsonDocument d = withCarScreen();
    boot(d);
    gotoType("car");
    run(500);
    CHECK(UI._screens[UI._active].car == 0, "not on the car screen");
    CarScreenView &v = UI._cars[0];
    // Round: the line over the car; landscape: the doors' line of the rows,
    // without its colour ("#RRGGBB OPEN#").
    auto status = [&] {
        if (v.status) return std::string(lv_label_get_text(v.status));
        std::string t = lv_label_get_text(v.vals);
        t = t.substr(0, t.find('\n'));
        return t.size() > 9 ? t.substr(8, t.size() - 9) : t;
    };
    CHECK(status() == (ROUND ? "NO DOOR DATA" : "--"), "nothing known: '%s'", status().c_str());
    CHECK(hidden(v.car.path[0]), "a path with no steering angle");
    shot("car_nothing");

    for (uint16_t id : {METRIC_ID_DOOR_FL, METRIC_ID_DOOR_FR, METRIC_ID_DOOR_RL, METRIC_ID_DOOR_RR,
                        METRIC_ID_TRUNK, METRIC_ID_HOOD})
        car.set(id, 0);
    car.set(METRIC_ID_HANDBRAKE, 1);
    run(500);
    CHECK(ROUND ? status() == "ALL SHUT \xE2\x80\xA2 HANDBRAKE" : status() == "SHUT", "all shut: '%s'", status().c_str());
    car.set(METRIC_ID_DOOR_FL, 1);
    car.set(METRIC_ID_TRUNK, 1);
    car.set(METRIC_ID_SW_LIGHTS, 1);
    car.set(METRIC_ID_TURN_LEFT, 1);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_STEERING_ANGLE, 270);
    run(800);
    CHECK(ROUND ? status() == "DOOR FL + BOOT" : status() == "FL", "front left and boot: '%s'", status().c_str());
    CHECK(lv_obj_get_style_line_color(v.car.side[0], 0).full == lv_color_hex(UI_WARN).full &&
          lv_obj_get_style_line_color(v.car.side[1], 0).full == lv_color_hex(UI_MUTED).full,
          "front left amber, front right grey");
    int x0, y0, x1, y1;
    lineEnd(v.car.side[0], x0, y0);
    CHECK(x0 < v.car.cx - (int)(0.89f * v.car.ppm) - 4, "the open door does not swing out: end x %d", x0);
    CHECK(!hidden(v.car.head[0]) && !hidden(v.car.corner[0]), "lights or the left indicator not shown");
    CHECK(!hidden(v.car.path[0]), "no path with the angle known");
    lineEnd(v.car.path[0], x0, y0);
    lineEnd(v.car.path[1], x1, y1);
    CHECK(y0 < carYTop(v.car) && x0 < v.car.cx - (int)(0.89f * v.car.ppm),
          "in D turned left, the path does not go ahead to the left: end %d,%d", x0, y0);
    shot("car_open_left_ahead");

    car.set(METRIC_ID_GEAR_LEVER, 'R');
    car.set(METRIC_ID_STEERING_ANGLE, -270);
    car.set(METRIC_ID_DOOR_FL, 0);
    car.set(METRIC_ID_TRUNK, 0);
    run(800);
    lineEnd(v.car.path[1], x1, y1);
    CHECK(y1 > carYBottom(v.car) && x1 > v.car.cx + (int)(0.89f * v.car.ppm),
          "in R turned right, the path does not go back to the right: end %d,%d", x1, y1);
    shot("car_reverse_right");
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* The parking screen's other view: the car from above and its path, with
 * the angle beside it. */
SCENARIO(park_path_view) {
    engineOn();
    JsonDocument d = noAutoScreens();
    for (JsonObject sc : d["screens"].as<JsonArray>())
        if (!strcmp(sc["type"] | "", "park")) sc["view"] = "path";
    car.set(METRIC_ID_STEERING_ANGLE, 180);
    car.set(METRIC_ID_REVERSE, 1);
    boot(d);
    gotoType("park");
    run(800);
    const ParkView &v = UI._parks[0];
    CHECK(v.pathView && v.car.body && !v.lock, "not the path view");
    CHECK(std::string(lv_label_get_text(v.value)) == "180\xC2\xB0", "angle '%s'", lv_label_get_text(v.value));
    CHECK(!hidden(v.car.path[0]), "no path");
    int x, y;
    lineEnd(v.car.path[0], x, y);
    CHECK(y > carYBottom(v.car) && x < v.car.cx, "in reverse turned left, the path does not go back to the left: %d,%d", x, y);
    shot("park_path_view");
    for (auto &l : host::logs) CHECK(l[0] != 'E', "error logged: %s", l.c_str());
}

/* ─────────────────────────────── backlight ─────────────────────────────── */

/* The backlight by day and at night is the layout's (Gauge Studio, Settings),
 * in percent: 60 % by day is 153 of 255, 10 % at night 26. Out of range it is
 * held to 2-100 % - never quite off, since the screen is how the settings are
 * reached. The studio's slider shows a level live without storing it. */
SCENARIO(backlight_levels) {
    JsonDocument d = shippedLayout();
    d["global"]["brightness_day"] = 60;
    d["global"]["brightness_night"] = 10;
    boot(d);
    CHECK(Display.brightness == 153, "day: %u, want 153 (60 %%)", Display.brightness);
    UI.cycleNightOverride();                     // automatic -> day
    UI.cycleNightOverride();                     // day -> night
    run(500);
    CHECK(Display.brightness == 26, "night: %u, want 26 (10 %%)", Display.brightness);
    UI.cycleNightOverride();                     // night -> automatic: day again
    run(500);
    CHECK(Display.brightness == 153, "back to day: %u", Display.brightness);

    Config._layout["global"]["brightness_day"] = 0;
    Config._layout["global"]["brightness_night"] = 250;
    CHECK(Config.backlightLevel(false) == 5 && Config.backlightLevel(true) == 255,
          "0 %% and 250 %% held to 2 and 100: %u %u", Config.backlightLevel(false), Config.backlightLevel(true));
    Config._layout["global"].remove("brightness_day");
    Config._layout["global"].remove("brightness_night");
    CHECK(Config.backlightLevel(false) == 255 && Config.backlightLevel(true) == (ROUND ? 69 : 79),
          "the defaults: day %u, night %u", Config.backlightLevel(false), Config.backlightLevel(true));

    Config.enterConfigMode();
    Config._server.request(HTTP_POST, "/api/backlight", "{\"pct\":40}");
    CHECK(Config._server.code == 200 && Display.brightness == 102, "the studio's slider at 40 %%: %d, %u",
          Config._server.code, Display.brightness);
    CHECK(Config._layout["global"]["brightness_day"].isNull(), "a slider's level was stored");
    Config._server.request(HTTP_POST, "/api/backlight", "{\"level\":40}");
    CHECK(Config._server.code == 400 && Display.brightness == 102, "a body without pct: %d", Config._server.code);
}

/* A screen left out of the swipe order ("swipe": false) comes up by its rule
 * alone: the display starts on the first screen of the order, swipes go
 * round the others, and its rule still brings it up. One with no rule to
 * bring it up stays in the order (it could never be seen), with a warning. */
SCENARIO(rule_only_screens) {
    engineOn();
    JsonDocument d;
    deserializeJson(d, R"({"version":7,"screens":[
      {"id":"rev","type":"arc_gauge","metric_id":"0x010D","label":"REV","swipe":false,"show_when":[{"gear":"R"}],"back_after_s":2},
      {"id":"a","type":"arc_gauge","metric_id":"0x010C","label":"A"},
      {"id":"c","type":"arc_gauge","metric_id":"0x0105","label":"C"},
      {"id":"norule","type":"arc_gauge","metric_id":"0x010F","label":"D","swipe":false}]})");
    boot(d);
    CHECK(UI._active == 1, "started on screen %zu, want 1 (the first of the swipe order)", UI._active);
    std::string seen;
    for (int i = 0; i < 6; i++) { UI.nextScreen(); run(400); seen += std::to_string(UI._active); }
    CHECK(seen == "231231", "swiped through %s, want 231231 (never 0)", seen.c_str());
    UI.prevScreen(); run(400);
    CHECK(UI._active == 3, "back from 1 to %zu, want 3", UI._active);
    bool warned = false;
    for (auto &l : host::logs) warned |= l.find("needs a show_when rule") != std::string::npos;
    CHECK(warned, "no warning for the rule-only screen without a rule");
    UI.nextScreen(); run(400);
    car.set(METRIC_ID_REVERSE, 1);
    run(800);
    CHECK(UI._active == 0, "reverse: on %zu, want the rule's screen 0", UI._active);
    car.set(METRIC_ID_REVERSE, 0);
    run(3000);
    CHECK(UI._active == 1, "out of reverse: back on %zu, want 1", UI._active);
}

/* The heaviest screen of each kind: a grid and a list at their most, six
 * bars, a chart of 240 points and four traces, a tachometer of 41 ticks, the
 * car with its path, the parking screen's path view, the dash and the
 * landscape cluster (an arc gauge on the round board) - capped by each board
 * as it builds them. */
static void addHeavyScreens(JsonArray s) {
    static const char *const IDS[] = {"0x010C", "0x010D", "0x0105", "0x010F", "0x0111",
                                      "0x0104", "0x010B", "0x0142", "0x0146", "0x015C"};
    auto value = [](JsonArray a, const char *id) {
        JsonObject c = a.add<JsonObject>();
        c["metric_id"] = id; c["label"] = "COOLANT TEMP"; c["units"] = "km/h"; c["decimals"] = 1;
        c["min"] = 0; c["max"] = 8000;
    };
    JsonObject q = s.add<JsonObject>();
    q["type"] = "quad";
    JsonArray cells = q["cells"].to<JsonArray>();
    for (int i = 0; i < 8; i++) value(cells, IDS[i]);
    JsonObject l = s.add<JsonObject>();
    l["type"] = "text_list";
    JsonArray rows = l["rows"].to<JsonArray>();
    for (int i = 0; i < 10; i++) value(rows, IDS[i]);
    JsonObject b = s.add<JsonObject>();
    b["type"] = "bars";
    JsonArray bars = b["rows"].to<JsonArray>();
    for (int i = 0; i < 6; i++) value(bars, IDS[i]);
    JsonObject c = s.add<JsonObject>();
    c["type"] = "chart"; c["metric_id"] = "0x010C"; c["min"] = 0; c["max"] = 8000; c["points"] = 240;
    JsonArray series = c["series"].to<JsonArray>();
    for (int i = 0; i < 4; i++) value(series, IDS[i]);
    JsonObject m = s.add<JsonObject>();
    m["type"] = "meter_gauge"; m["metric_id"] = "0x010C"; m["min"] = 0; m["max"] = 8000; m["major_tick_every"] = 1e-6;
    s.add<JsonObject>()["type"] = "car";
    s.add<JsonObject>()["type"] = "horizon";
    s.add<JsonObject>()["type"] = "cvt";
    JsonObject p = s.add<JsonObject>();
    p["type"] = "park"; p["view"] = "path";
    s.add<JsonObject>()["type"] = "dash";
    s.add<JsonObject>()["type"] = "cluster";
}

/* The figures the layout guard works with hold: every screen of the shipped
 * layout and the heaviest of each kind within its kind's room on the device
 * (UIBuilder::screenRoom),
 * the lamp strip and the alert card within UI_AFTER_SCREENS. Built with the
 * guard out of the way, to measure them all. */
SCENARIO(screen_room) {
    JsonDocument d = shippedLayout();
    JsonArray s = d["screens"].as<JsonArray>();
    addHeavyScreens(s);
    std::string text;
    serializeJson(d, text);
    hostfs::files["/layout.json"] = text;
    host::lvglInit();
    uiLvglFreeFn = []() -> size_t { return (size_t)1 << 30; };
    Config.begin();
    Telemetry.begin(Config.emaAlpha(), Config.staleMs());
    UI.begin();
    UI.startupSweep();
    run(2500);
    CHECK(UI._screensLeftOut == 0 && UI._screens.size() == s.size(), "all %zu built to be measured (%zu)",
          s.size(), UI._screens.size());
    size_t worst = 0, at = 0;
    for (size_t i = 0; i < UI._screens.size(); i++) {
        const char *type = s[i]["type"] | "arc_gauge";
        const size_t n = host::deviceBytes(UI._screens[i].scr);
        if (n > worst) { worst = n; at = i; }
        CHECK(n <= UIBuilder::screenRoom(type), "screen %zu (%s): %zu of the %zu bytes its kind is given",
              i, type, n, UIBuilder::screenRoom(type));
    }
    CHECK(worst <= UI_SCREEN_ROOM, "the biggest screen (%zu, %s) %zu of the %zu bytes for a kind not listed", at,
          s[at]["type"] | "?", worst, UI_SCREEN_ROOM);
    const size_t after = host::deviceBytes(UI._strip) + host::deviceBytes(UI._alertCard);
    CHECK(after <= UI_AFTER_SCREENS, "the lamp strip and the alert card %zu of the %zu bytes allowed",
          after, UI_AFTER_SCREENS);
    printf("    biggest screen %zu B (%s), strip and card %zu B\n", worst, s[at]["type"] | "?", after);
}

/* A layout too big for the display's memory - screens added in the studio
 * for as long as one likes. LVGL does not report running out of its heap:
 * the next widget came back null and the display rebooted into the same
 * layout, for ever (only a USB erase got out of it; a plain upload keeps the
 * layout). The screens that fit are built now, in the layout's order, the
 * rest left out - said by a toast, the log and the studio's device info. */
SCENARIO(layout_too_big) {
    if (host::heapBudget > 144 * 1024) host::heapBudget = 144 * 1024;
    JsonDocument d = shippedLayout();
    JsonArray s = d["screens"].as<JsonArray>();
    const size_t shipped = s.size();
    addHeavyScreens(s);
    addHeavyScreens(s);
    boot(d);
    const host::HeapReport h = heapLine("a layout too big");
    CHECK(UI._screensLeftOut > 0 && UI._screens.size() + UI._screensLeftOut == s.size(),
          "%zu of %zu screens built, %zu left out", UI._screens.size(), s.size(), UI._screensLeftOut);
    CHECK(UI._screens.size() >= shipped, "the layout's first screens - the shipped ones - all built");
    CHECK(h.targetUsed + UI_HEAP_MARGIN <= h.budget,
          "the device's LVGL heap estimate %zu of %zu bytes: within it, the margin kept", h.targetUsed, h.budget);
    bool said = false;
    for (auto &line : host::logs) said |= line.find("screens left out") != std::string::npos;
    CHECK(said, "the log says so");
    Config.enterConfigMode();
    Config._server.request(HTTP_GET, "/api/info");
    char want[48];
    snprintf(want, sizeof want, "\"screens_left_out\":%zu", UI._screensLeftOut);
    CHECK(Config._server.body.find(want) != std::string::npos, "and the studio's device info: %s", want);
}

/* A layout uploaded to the display keeps the display's own network settings
 * wherever the file says nothing of them - the master's channel above all:
 * a file from another display must not take this one off it. What the file
 * does say, it changes. */
SCENARIO(layout_upload_keeps_network) {
    JsonDocument d = shippedLayout();
    d["network"]["wifi_channel"] = 6;
    d["network"]["ap_ssid"] = "Mine";
    d["network"]["ap_password"] = "secret123";
    d["network"]["master_mac"] = "AA:BB:CC:DD:EE:FF";
    boot(d);
    Config.enterConfigMode();
    JsonDocument up = shippedLayout();
    up.remove("network");
    up["network"]["ap_ssid"] = "Telemetry-Gauge-Race";
    std::string body;
    serializeJson(up, body);
    Config._server.upload("/api/layout", "layout.json", body);
    JsonObject n = Config.layout()["network"];
    CHECK(Config._server.code == 200, "uploaded (%d %s)", Config._server.code, Config._server.body.c_str());
    CHECK((n["wifi_channel"] | 0) == 6 && std::string(n["ap_password"] | "") == "secret123" &&
          std::string(n["master_mac"] | "") == "AA:BB:CC:DD:EE:FF", "the display's channel, password and master kept");
    CHECK(std::string(n["ap_ssid"] | "") == "Telemetry-Gauge-Race", "the name the file gives taken: %s",
          (const char *)(n["ap_ssid"] | ""));
    JsonDocument stored;
    deserializeJson(stored, hostfs::files["/layout.json"]);
    CHECK((stored["network"]["wifi_channel"] | 0) == 6, "and stored so");
    up.remove("network");
    body.clear();
    serializeJson(up, body);
    Config._server.upload("/api/layout", "layout.json", body);
    n = Config.layout()["network"];
    CHECK(Config._server.code == 200 && (n["wifi_channel"] | 0) == 6 &&
          std::string(n["ap_ssid"] | "") == "Telemetry-Gauge-Race", "a file with no network block changes none of it");
}

/** A layout file of this board's layouts/ (screens/<board>/layouts/). */
static bool layoutFile(const char *name, JsonDocument &d) {
    const std::string s = readFile(env("PROJECT_DIR") + "/layouts/" + name);
    return !s.empty() && !deserializeJson(d, s);
}
static bool lampOn(const char *key) {
    for (size_t i = 0; i < UI._lamps.size(); i++)
        if (!strcmp(UI._lamps[i].key, key)) return UI._lamps[i].on;
    return false;
}
static void layoutBoots(const char *name, JsonDocument &d) {
    boot(d);
    const host::HeapReport h = heapLine(name);
    CHECK(h.targetUsed + 8192 <= h.budget, "%s: device LVGL heap %zu of %zu bytes, under 8 KB left", name,
          h.targetUsed, h.budget);
    CHECK(UI._screens.size() == d["screens"].as<JsonArray>().size(), "%s: %zu screens built of %zu", name,
          UI._screens.size(), d["screens"].as<JsonArray>().size());
    for (auto &l : host::logs) CHECK(l[0] != 'E' && l[0] != 'W', "%s: %s", name, l.c_str());
}

/** The index of the screen with this "id" in the layout, or -1. */
static int screenId(const char *id) {
    JsonArray s = Config.layout()["screens"].as<JsonArray>();
    for (size_t i = 0; i < s.size(); i++)
        if (!strcmp(s[i]["id"] | "", id)) return (int)i;
    return -1;
}

/** The car at a steady 62 km/h in D, warm, figures as the owner's drives had them
 *  (Dec 2 and Dec 4: coolant 91, CVT fluid 58, 14.3 V, A/F learning about -9 %). */
static void cruise() {
    engineOn();
    const struct { uint16_t id; float v; } k[] = {
        {METRIC_ID_RPM, 1850}, {METRIC_ID_SPEED, 62}, {METRIC_ID_COOLANT_TEMP, 91},
        {METRIC_ID_ATF_TEMP, 58}, {METRIC_ID_IAT, 31}, {METRIC_ID_BATT_VOLTAGE, 14.3f},
        {METRIC_ID_AMBIENT_TEMP, 17}, {METRIC_ID_FUEL_LEVEL, 54}, {METRIC_ID_FUEL_ECON, 7.4f},
        {METRIC_ID_FUEL_ECON_LAST, 6.9f}, {METRIC_ID_FUEL_FLOW, 4.6f}, {METRIC_ID_ODOMETER, 242905.7f},
        {METRIC_ID_SERVICE_KM, 3120}, {METRIC_ID_DTC_TOTAL, 0}, {METRIC_ID_SSM_FINE_KNOCK, 0},
        {METRIC_ID_TIMING_ADV, 28}, {METRIC_ID_SSM_LEARNED_IGN, 0}, {METRIC_ID_SSM_AF_LEARN, -9.4f},
        {METRIC_ID_SSM_AF_CORR, 1.6f}, {METRIC_ID_SSM_LAMBDA, 1.0f}, {METRIC_ID_ENGINE_LOAD, 24},
        {METRIC_ID_MAP, 48}, {METRIC_ID_MAF, 12.5f}, {METRIC_ID_SSM_IVVT_R, 18}, {METRIC_ID_SSM_IVVT_L, 19},
        {METRIC_ID_SSM_IOCV_R, 42}, {METRIC_ID_SSM_IOCV_L, 41}, {METRIC_ID_SSM_INJ_PW1, 3.1f},
        {METRIC_ID_SSM_CPC_DUTY, 18}, {METRIC_ID_SSM_O2_R, 0.72f}, {METRIC_ID_TORQUE_NM, 62},
        {METRIC_ID_TORQUE_REQ_NM, 64}, {METRIC_ID_POWER_KW, 12}, {METRIC_ID_THROTTLE, 18},
        {METRIC_ID_REL_PEDAL, 9}, {METRIC_ID_TURBINE_RPM, 1850}, {METRIC_ID_TC_SLIP, 0},
        {METRIC_ID_CVT_RATIO, 0.92f}, {METRIC_ID_CVT_MODE, 0}, {METRIC_ID_TC_STATE, 2},
        {METRIC_ID_WHEEL_FL, 62.1f}, {METRIC_ID_WHEEL_FR, 62.0f}, {METRIC_ID_WHEEL_RL, 61.9f},
        {METRIC_ID_WHEEL_RR, 62.0f}, {METRIC_ID_LAT_ACCEL, 0.06f}, {METRIC_ID_LON_ACCEL, 0.02f},
        {METRIC_ID_STEERING_ANGLE, -4}, {METRIC_ID_YAW_RATE, 1}, {METRIC_ID_BRAKE_PRESSURE, 0},
        {METRIC_ID_GEAR, 4}, {METRIC_ID_ROAD_GRADE, 3.2f}, {METRIC_ID_ROAD_PITCH, 1.8f},
        {METRIC_ID_ROAD_ROLL, -1.2f}, {METRIC_ID_SSM_ROUGH_C1, 0}, {METRIC_ID_SSM_ROUGH_C2, 0},
        {METRIC_ID_SSM_ROUGH_C3, 0}, {METRIC_ID_SSM_ROUGH_C4, 0}, {METRIC_ID_DOOR_FL, 0},
        {METRIC_ID_SEATBELT, 0}, {METRIC_ID_HANDBRAKE, 0}, {METRIC_ID_MIL, 0},
    };
    for (auto &x : k) car.set(x.id, x.v);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
}

/** Every screen of a layout, the rule-only ones too, drawn with the car cruising:
 *  SHOT_DIR/tour_<name>_NN_<id>.png - what the owner will see on each. */
static void tourLayout(const char *name, JsonDocument &d) {
    cruise();
    layoutBoots(name, d);
    run(1500);
    JsonArray s = d["screens"].as<JsonArray>();
    for (size_t i = 0; i < UI._screens.size() && i < s.size(); i++) {
        UI.loadScreen(i, true);
        run(900);
        char n[96];
        snprintf(n, sizeof n, "tour_%s_%02zu_%s", name, i, (const char *)(s[i]["id"] | "screen"));
        shot(n);
        CHECK((int)UI._active == (int)i, "%s: screen %zu would not stay up while cruising (on %zu)", name, i,
              UI._active);
    }
}

/* Every screen of each shipped layout, drawn while cruising (the renders CI keeps):
 * none comes up by itself, or leaves, at a steady 62 km/h. */
SCENARIO(layout_tour_daily) {
    JsonDocument d;
    CHECK(layoutFile("daily.json", d), "layouts/daily.json does not read");
    tourLayout("daily", d);
}
SCENARIO(layout_tour_race) {
    JsonDocument r;
    CHECK(layoutFile("race.json", r), "layouts/race.json does not read");
    tourLayout("race", r);
}

/* The generic fork's layout for this board (vehicles/generic/layouts/): any
 * car with CAN OBD-II, standard PIDs only, nothing of the owner's car. */
static bool genericLayout(JsonDocument &d) {
    const std::string s = readFile(env("PROJECT_DIR") + "/../../vehicles/generic/layouts/" +
                                   (LCD_WIDTH == LCD_HEIGHT ? "round.json" : "cluster.json"));
    return !s.empty() && !deserializeJson(d, s);
}
/** A car at 62 km/h with nothing but standard OBD-II values to give. */
static void genericCruise() {
    engineOn();
    const struct { uint16_t id; float v; } k[] = {
        {METRIC_ID_RPM, 1850}, {METRIC_ID_SPEED, 62}, {METRIC_ID_COOLANT_TEMP, 88}, {METRIC_ID_IAT, 28},
        {METRIC_ID_BATT_VOLTAGE, 14.2f}, {METRIC_ID_AMBIENT_TEMP, 17}, {METRIC_ID_FUEL_LEVEL, 54},
        {METRIC_ID_OIL_TEMP, 95}, {METRIC_ID_ENGINE_LOAD, 30}, {METRIC_ID_TIMING_ADV, 22},
        {METRIC_ID_STFT_B1, 1.5f}, {METRIC_ID_LTFT_B1, -2.3f}, {METRIC_ID_MAF, 14}, {METRIC_ID_MAP, 45},
        {METRIC_ID_THROTTLE, 16}, {METRIC_ID_FUEL_RATE, 5.1f}, {METRIC_ID_BARO, 101}, {METRIC_ID_CMD_AFR, 1.0f},
        {METRIC_ID_ODOMETER, 123456}, {METRIC_ID_SERVICE_KM, 4000}, {METRIC_ID_DTC_TOTAL, 0},
        {METRIC_ID_MIL, 0}, {METRIC_ID_CAT_TEMP_B1S1, 600}, {METRIC_ID_BOOST, -0.55f},
    };
    for (auto &x : k) car.set(x.id, x.v);
}
/* Every screen of the generic layout, drawn on standard values alone. */
SCENARIO(layout_tour_generic) {
    JsonDocument d;
    CHECK(genericLayout(d), "vehicles/generic/layouts: the board's layout does not read");
    genericCruise();
    layoutBoots("generic", d);
    run(1500);
    JsonArray s = d["screens"].as<JsonArray>();
    for (size_t i = 0; i < UI._screens.size() && i < s.size(); i++) {
        UI.loadScreen(i, true);
        run(900);
        char n[96];
        snprintf(n, sizeof n, "tour_generic_%02zu_%s", i, (const char *)(s[i]["id"] | "screen"));
        shot(n);
        CHECK((int)UI._active == (int)i, "generic: screen %zu would not stay up while cruising (on %zu)", i,
              UI._active);
    }
}
/* Its rules: cruising brings up nothing; the coolant at 105 C held 3 s brings
 * up the big gauge (round) or the vitals (rectangle), cooled it goes back; the
 * fuel at 10 % held 10 s brings up the fuel figures (round) or the trip. */
SCENARIO(layout_generic) {
    JsonDocument d;
    CHECK(genericLayout(d), "vehicles/generic/layouts: the board's layout does not read");
    genericCruise();
    layoutBoots("generic", d);
    const bool round = LCD_WIDTH == LCD_HEIGHT;
    const int hot = screenId(round ? "coolant" : "vitals"), fuel = screenId(round ? "fuel" : "trip");
    CHECK(hot > 0 && fuel > 0, "generic: a screen missing (%d %d)", hot, fuel);
    if (hot <= 0 || fuel <= 0) return;
    run(20000);
    CHECK((int)UI._active == 0, "generic: cruising brought up %zu", UI._active);
    car.set(METRIC_ID_COOLANT_TEMP, 106);
    run(2000);
    CHECK((int)UI._active == 0, "generic: coolant 106 for 2 s already moved to %zu", UI._active);
    run(1500);
    CHECK((int)UI._active == hot, "generic: coolant 106 for 3.5 s, on %zu, want %d", UI._active, hot);
    shot("generic_coolant_hot");
    car.set(METRIC_ID_COOLANT_TEMP, 90);
    run(800);
    CHECK((int)UI._active == 0, "generic: cooled, on %zu, want home", UI._active);
    run(30000);                                            // the card it raised is gone
    car.set(METRIC_ID_FUEL_LEVEL, 9);
    run(11000);
    CHECK((int)UI._active == fuel, "generic: fuel 9 %% for 11 s, on %zu, want %d", UI._active, fuel);
}

/* Each board's two layouts (layouts/daily.json, layouts/race.json) for the
 * 2010 Legacy BM 2.0 CVT, one a scenario: each boots within the LVGL heap with
 * nothing to warn about, and its rules do what its note says. The owner's car
 * has three displays at once (layouts/README.md): the round board with
 * daily.json (the regular one) and a second with race.json, both in the
 * driver's sight, and the rectangle with race.json on the centre console, out
 * of it. The regular round comes up by itself only for the car's own
 * condition, the race round only for the road and the driving, the rectangle
 * only to show the car's information while it stands in P. The thresholds are
 * the car's own drives' (Dec 2 and Dec 4): so a reading or two of fine knock,
 * the last correction the ECU goes on showing at the lights, the 12.9 V of the
 * first minute's idle and an everyday 0.4 g corner bring up nothing, and a
 * launch keeps the timers up while the car speeds up. */

/**
 * A misfire on a layout with the misfire screen as @p rough (from the dash). The ECU's
 * counter starts from nothing again some seconds after each: a single one brings the
 * screen up at once, it still says which cylinder once the counter is back at 0 - the
 * display adds them up over the drive - and the dash is back ten seconds later. A
 * cylinder that misfires all the time has the display for 20 s, not for ever.
 */
static void misfireAlert(int rough) {
    auto shows = [rough](int cyl) { return std::string(UI._screens[(size_t)rough].bindings[(size_t)cyl - 1].lastText); };
    car.set(METRIC_ID_SSM_ROUGH_C4, 1);
    run(350);
    CHECK((int)UI._active == rough, "a single misfire: on %zu after 0.35 s, want %d", UI._active, rough);
    run(1000);
    car.set(METRIC_ID_SSM_ROUGH_C4, 0);                    // the ECU has started counting anew
    run(1500);
    shot("daily_misfire");
    CHECK(shows(4) == "1" && shows(1) == "0", "a misfire in cylinder 4: says '%s' for it, '%s' for the first",
          shows(4).c_str(), shows(1).c_str());
    run(8000);
    CHECK((int)UI._active == rough, "a misfire: gone from the display too soon (%zu)", UI._active);
    run(1100);
    CHECK((int)UI._active == 0, "a misfire 10 s ago: on %zu, want the dash", UI._active);

    car.set(METRIC_ID_SSM_ROUGH_C4, 7);
    run(1000);
    car.set(METRIC_ID_SSM_ROUGH_C4, 2);                    // begun anew, two more since
    run(1000);
    CHECK((int)UI._active == rough && shows(4) == "10", "1, 7 and 2 misfires: on %zu, says '%s'", UI._active, shows(4).c_str());

    car.set(METRIC_ID_SSM_ROUGH_C4, 40);                   // a dead cylinder
    run(20500);
    CHECK((int)UI._active == 0, "misfiring for 20 s: on %zu, the display was not given back", UI._active);
    run(15000);
    CHECK((int)UI._active == 0, "misfiring for 35 s: on %zu, it came up again by itself", UI._active);
    car.set(METRIC_ID_SSM_ROUGH_C4, 0);
    run(12000);
}

/** Knock, on either daily layout, as the drive of Dec 2 had it. The master
 *  repeats a reading until its next one, 1.2 s later with the car's settings
 *  (master's ssm_alert_pace), so the display counts time: two readings are
 *  2.5 s, three 3.7 s. At a standstill the ECU goes on showing what it last
 *  learned: -3.0 for 73 s then. The rule of 500 ms and -3 deg came up 7 times
 *  on that drive (drive_stats.py --layout); this one once, for the real pull. */
static void knockAlert(int engine) {
    car.set(METRIC_ID_SPEED, 0);
    car.set(METRIC_ID_RPM, 650);
    car.set(METRIC_ID_SSM_FINE_KNOCK, -3.0f);
    run(20000);
    CHECK((int)UI._active == 0 && !lampOn("knock"), "daily: -3 deg at the lights: screen %zu, lamp %d", UI._active,
          lampOn("knock"));
    car.set(METRIC_ID_SSM_FINE_KNOCK, -5.0f);              // deeper: the lamp may say so, the dash stays
    run(6000);
    CHECK((int)UI._active == 0, "daily: -5 deg at the lights covered the dash (%zu)", UI._active);
    car.set(METRIC_ID_SSM_FINE_KNOCK, 0);
    run(6000);
    car.set(METRIC_ID_SPEED, 80);
    car.set(METRIC_ID_RPM, 1500);
    car.set(METRIC_ID_SSM_FINE_KNOCK, -6.75f);             // two readings
    run(2500);
    car.set(METRIC_ID_SSM_FINE_KNOCK, 0);
    run(2000);
    CHECK((int)UI._active == 0 && !lampOn("knock"), "daily: two knock readings: screen %zu, lamp %d", UI._active,
          lampOn("knock"));
    car.set(METRIC_ID_SSM_FINE_KNOCK, -5.0f);              // three
    run(3700);
    CHECK((int)UI._active == engine && lampOn("knock"), "daily: knock for three readings, on %zu (want %d), lamp %d",
          UI._active, engine, lampOn("knock"));
    shot("daily_knock");
    car.set(METRIC_ID_SSM_FINE_KNOCK, 0);
    run(6600);
    CHECK((int)UI._active == 0, "daily: knock gone 6.6 s, on %zu, want the dash", UI._active);
}

#if LCD_WIDTH == LCD_HEIGHT
SCENARIO(layout_daily) {
    JsonDocument d;
    CHECK(layoutFile("daily.json", d), "layouts/daily.json does not read");
    cruise();
    car.set(METRIC_ID_SPEED, 0);
    car.set(METRIC_ID_RPM, 750);
    layoutBoots("daily", d);
    const int dash = screenId("dash"), coolant = screenId("coolant"), vitals = screenId("vitals"),
              fuel = screenId("fuel"), cvt = screenId("cvt"), engine = screenId("engine"),
              rough = screenId("rough"), reversing = screenId("reversing"), parked = screenId("parked");
    CHECK(dash == 0 && coolant > 0 && vitals > 0 && fuel > 0 && cvt > 0 && engine > 0 && rough > 0 &&
              reversing > 0 && parked > 0,
          "daily: a screen missing or the dash not at home (%d %d %d %d %d %d %d %d %d)", dash, coolant, vitals,
          fuel, cvt, engine, rough, reversing, parked);
    if (dash != 0 || rough < 0 || reversing < 0 || parked < 0 || vitals < 0 || engine < 0) return;
    CHECK(screenOf("gmeter") < 0 && screenOf("perf") < 0 && screenOf("horizon") < 0,
          "daily: the race round's screens on the regular one");
    CHECK(UI._watchEnabled && UI._watchPopups && UI._lamps.popups(), "daily: the regular round must say it");
    CHECK(!UI._screens[parked].inSwipe && !UI._screens[reversing].inSwipe && !UI._screens[rough].inSwipe,
          "daily: a rule-only screen in the swipe order");
    for (int i = 0; i < 14; i++) {
        UI.nextScreen(); run(300);
        CHECK((int)UI._active != parked && (int)UI._active != reversing && (int)UI._active != rough,
              "daily: swiped onto a rule-only screen (%zu)", UI._active);
    }
    gotoScreen(0);

    // D - R - D through the gate in 120 ms: nothing comes up.
    car.set(METRIC_ID_GEAR_LEVER, 'R');
    run(120);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    run(800);
    CHECK((int)UI._active == 0, "daily: passing through R flashed screen %zu", UI._active);

    car.set(METRIC_ID_GEAR_LEVER, 'P');
    run(800);
    CHECK((int)UI._active == parked, "daily: in P on %zu, want the car %d", UI._active, parked);
    run(8000);                                             // still in P: it goes by itself
    CHECK((int)UI._active == 0, "daily: 8.8 s in P, still on %zu, want the dash", UI._active);
    car.set(METRIC_ID_DOOR_FL, 1);                         // a door opens, still in P: back
    run(800);
    CHECK((int)UI._active == parked, "daily: door open in P on %zu, want the car %d", UI._active, parked);
    car.set(METRIC_ID_DOOR_FL, 0);
    run(2500);
    CHECK((int)UI._active == 0, "daily: door shut 2.5 s, on %zu, want the dash", UI._active);

    car.set(METRIC_ID_GEAR_LEVER, 'R');
    car.set(METRIC_ID_STEERING_ANGLE, 120);
    run(800);
    CHECK((int)UI._active == reversing && UI._parks[UI._screens[reversing].park].pathView,
          "daily: in R on %zu, want the reversing path %d", UI._active, reversing);
    shot("daily_reversing");
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_STEERING_ANGLE, -4);
    car.set(METRIC_ID_SPEED, 50);
    car.set(METRIC_ID_RPM, 1800);
    run(1500);
    CHECK((int)UI._active == 0, "daily: driving off, on %zu, want the dash", UI._active);

    // The road and the driving are the race round's: the manual gate, a steep
    // road and a hard corner leave the regular round on the dash.
    car.set(METRIC_ID_GEAR_MANUAL, 3);
    car.set(METRIC_ID_GEAR_LEVER, 'M');
    car.set(METRIC_ID_ROAD_GRADE, 15);
    car.set(METRIC_ID_LAT_ACCEL, 0.6f);
    run(4000);
    CHECK((int)UI._active == 0 && !alertShown(), "daily: the road moved the regular round to %zu", UI._active);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_ROAD_GRADE, 2);
    car.set(METRIC_ID_LAT_ACCEL, 0.05f);
    run(500);

    // The engine hot: the card at once, the big gauge after 3 s, the dash
    // back as soon as it reads 98.
    car.set(METRIC_ID_COOLANT_TEMP, 105);
    run(1500);
    CHECK(alertShown() && alertName() == "COOLANT", "daily: coolant 105, card %d", alertShown());
    CHECK((int)UI._active == 0, "daily: the gauge before its 3 s (%zu)", UI._active);
    run(2000);
    CHECK((int)UI._active == coolant, "daily: coolant 105 for 3.5 s, on %zu, want the gauge %d", UI._active,
          coolant);
    shot("daily_coolant_hot");
    car.set(METRIC_ID_COOLANT_TEMP, 95);
    run(800);
    CHECK((int)UI._active == 0, "daily: cooled to 95, on %zu, want the dash", UI._active);

    // The CVT fluid at 112: its card at once, the CVT screen after 5 s.
    car.set(METRIC_ID_ATF_TEMP, 112);
    run(4000);
    CHECK((int)UI._active == 0, "daily: the CVT screen before its 5 s (%zu)", UI._active);
    run(1500);
    CHECK((int)UI._active == cvt, "daily: CVT fluid 112 for 5.5 s, on %zu, want the CVT %d", UI._active, cvt);
    car.set(METRIC_ID_ATF_TEMP, 90);
    run(800);
    CHECK((int)UI._active == 0, "daily: CVT fluid cooled, on %zu, want the dash", UI._active);
    run(30000);                                            // the cards those raised are gone

    knockAlert(engine);

    misfireAlert(rough);

    // The battery: the first minute's 12.9 V at idle brings up nothing; 12.5 V
    // while driving brings up the vitals after 10 s and CHARGING after 20.
    car.set(METRIC_ID_SPEED, 0);
    car.set(METRIC_ID_RPM, 700);
    car.set(METRIC_ID_BATT_VOLTAGE, 12.9f);
    run(45000);
    CHECK((int)UI._active == 0 && !lampOn("charging"), "daily: 12.9 V at idle: screen %zu, lamp %d", UI._active,
          lampOn("charging"));
    car.set(METRIC_ID_SPEED, 60);
    car.set(METRIC_ID_RPM, 2000);
    car.set(METRIC_ID_BATT_VOLTAGE, 12.5f);
    run(9000);
    CHECK((int)UI._active == 0, "daily: the vitals before their 10 s (%zu)", UI._active);
    run(1500);
    CHECK((int)UI._active == vitals, "daily: 12.5 V driving, on %zu, want the vitals %d", UI._active, vitals);
    run(10000);
    CHECK(lampOn("charging"), "daily: 12.5 V for 20 s, no CHARGING lamp");
    car.set(METRIC_ID_BATT_VOLTAGE, 14.3f);
    run(16000);
    CHECK((int)UI._active == 0, "daily: charging again, on %zu, want the dash", UI._active);
    run(30000);

    // Fuel at 10 %: economy and the level after 10 s, for 10 s.
    car.set(METRIC_ID_FUEL_LEVEL, 10);
    run(9000);
    CHECK((int)UI._active == 0, "daily: the fuel screen before its 10 s (%zu)", UI._active);
    run(1500);
    CHECK((int)UI._active == fuel, "daily: fuel 10 %%, on %zu, want the fuel %d", UI._active, fuel);
    run(10000);
    CHECK((int)UI._active == 0, "daily: fuel low 20 s, on %zu, want the dash back", UI._active);
    car.set(METRIC_ID_FUEL_LEVEL, 54);
    run(30000);

    car.set(METRIC_ID_AMBIENT_TEMP, 1);                    // ice risk at 3 degrees outside
    run(11000);
    CHECK(lampOn("custom_1") && alertIsLamp("custom_1"), "daily: 1 degree outside, no ICE RISK lamp and card");
    for (auto &l : host::logs) CHECK(l[0] != 'E', "daily: error logged: %s", l.c_str());
}
#else
/* The rectangle's daily layout, for a rectangle on its own: the regular
 * round's rules and the race round's attitude and manual gate in one. */
SCENARIO(layout_daily) {
    JsonDocument d;
    CHECK(layoutFile("daily.json", d), "layouts/daily.json does not read");
    cruise();
    car.set(METRIC_ID_SPEED, 0);
    car.set(METRIC_ID_RPM, 750);
    layoutBoots("daily", d);
    const int parked = screenOf("car"), reversing = screenOf("park"), cvt = screenOf("cvt"),
              horizon = screenOf("horizon"), rough = screenId("rough"), engine = screenId("engine");
    CHECK(parked > 0 && reversing > 0 && cvt > 0 && horizon > 0 && rough > 0 && engine > 0,
          "daily: a screen missing (%d %d %d %d %d %d)", parked, reversing, cvt, horizon, rough, engine);
    if (parked < 0 || reversing < 0 || rough < 0) return;
    CHECK(!UI._screens[parked].inSwipe && !UI._screens[reversing].inSwipe && !UI._screens[rough].inSwipe,
          "daily: a rule-only screen in the swipe order");
    car.set(METRIC_ID_GEAR_LEVER, 'R');
    run(120);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    run(800);
    CHECK((int)UI._active == 0, "daily: passing through R flashed screen %zu", UI._active);
    car.set(METRIC_ID_GEAR_LEVER, 'P');
    run(800);
    CHECK((int)UI._active == parked, "daily: in P on %zu, want the car %d", UI._active, parked);
    run(8000);
    CHECK((int)UI._active == 0, "daily: 8.8 s in P, still on %zu", UI._active);
    car.set(METRIC_ID_GEAR_LEVER, 'R');
    run(800);
    CHECK((int)UI._active == reversing, "daily: in R on %zu, want the reversing view %d", UI._active, reversing);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_SPEED, 50);
    car.set(METRIC_ID_RPM, 1800);
    run(1500);
    CHECK((int)UI._active == 0, "daily: driving off, on %zu", UI._active);
    car.set(METRIC_ID_GEAR_MANUAL, 3);
    car.set(METRIC_ID_GEAR_LEVER, 'M');
    run(800);
    CHECK((int)UI._active == cvt, "daily: in M on %zu, want the CVT %d", UI._active, cvt);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    run(5800);
    CHECK((int)UI._active == 0, "daily: back in D, on %zu", UI._active);
    car.set(METRIC_ID_ROAD_GRADE, 12);
    run(3800);
    CHECK((int)UI._active == horizon, "daily: 12 %% for 3.8 s, on %zu, want the attitude %d", UI._active, horizon);
    car.set(METRIC_ID_ROAD_GRADE, 2);
    run(5800);
    CHECK((int)UI._active == 0, "daily: level again, on %zu", UI._active);
    knockAlert(engine);
    misfireAlert(rough);
    for (auto &l : host::logs) CHECK(l[0] != 'E', "daily: error logged: %s", l.c_str());
}
#endif

#if LCD_WIDTH == LCD_HEIGHT
/* The round race layout, in the driver's sight: RPM at home, and the screen an
 * event of the road or the driving needs comes up by itself - sharp G, a
 * launch, a steep road, the manual gate - with SHIFT and OVER-REV under it and
 * never a card; the car's own faults are the regular round's. */
SCENARIO(layout_race) {
    JsonDocument r;
    CHECK(layoutFile("race.json", r), "layouts/race.json does not read");
    cruise();
    layoutBoots("race", r);
    const int tach = screenOf("meter_gauge"), g = screenOf("gmeter"), perf = screenOf("perf"),
              dash = screenOf("dash"), horizon = screenOf("horizon");
    CHECK(tach == 0 && g > 0 && perf > 0 && dash > 0 && horizon > 0, "race: home %d, screens %d %d %d %d", tach, g,
          perf, dash, horizon);
    CHECK(!UI._watchEnabled && UI._lamps.strip() && !UI._lamps.popups(), "race: watchdog %d, strip %d, cards %d",
          UI._watchEnabled, UI._lamps.strip(), UI._lamps.popups());
    run(800);
    shot("race_rpm");

    // The car's own faults are the regular round's: nothing moves, no lamp, no card.
    car.set(METRIC_ID_COOLANT_TEMP, 109);
    car.set(METRIC_ID_ATF_TEMP, 118);
    car.set(METRIC_ID_SSM_ROUGH_C1, 18);
    car.set(METRIC_ID_SSM_FINE_KNOCK, -4.0f);
    car.set(METRIC_ID_SEATBELT, 1);
    run(6000);
    CHECK((int)UI._active == 0 && !alertShown() && !lampOn("coolant_hot") && !lampOn("seatbelt"),
          "race: a fault moved it to %zu, card %d", UI._active, alertShown());
    car.set(METRIC_ID_COOLANT_TEMP, 91);
    car.set(METRIC_ID_ATF_TEMP, 58);
    car.set(METRIC_ID_SSM_ROUGH_C1, 0);
    car.set(METRIC_ID_SSM_FINE_KNOCK, 0);
    car.set(METRIC_ID_SEATBELT, 0);

    car.set(METRIC_ID_RPM, 6300);                          // RPM is home: SHIFT, then OVER-REV
    run(800);
    CHECK((int)UI._active == 0 && lampOn("custom_1") && !lampOn("custom_2"), "race: SHIFT at 6300");
    car.set(METRIC_ID_RPM, 6600);
    run(800);
    CHECK((int)UI._active == 0 && lampOn("custom_2") && !alertShown(), "race: OVER-REV on the strip, no card");
    car.set(METRIC_ID_RPM, 3000);

    // Sharp G: an everyday corner (0.4 g) brings up nothing, 0.5 g does, and so
    // does braking at 0.5 g; speeding up is the launch's.
    car.set(METRIC_ID_LAT_ACCEL, 0.40f);
    run(1500);
    CHECK((int)UI._active == 0, "race: a 0.4 g corner moved it to %zu", UI._active);
    car.set(METRIC_ID_LAT_ACCEL, -0.5f);
    run(500);
    CHECK((int)UI._active == g, "race: 0.5 g across, on %zu, want the G-meter %d", UI._active, g);
    shot("race_corner");
    car.set(METRIC_ID_LAT_ACCEL, 0.05f);
    run(5600);
    CHECK((int)UI._active == 0, "race: 5.6 s after the corner, on %zu", UI._active);
    car.set(METRIC_ID_LON_ACCEL, -0.5f);
    run(500);
    CHECK((int)UI._active == g, "race: braking at 0.5 g, on %zu, want the G-meter %d", UI._active, g);
    car.set(METRIC_ID_LON_ACCEL, 0.02f);
    run(5600);
    CHECK((int)UI._active == 0, "race: 5.6 s after braking, on %zu", UI._active);

    // A launch: the throttle 70 % open standing still - the timers, kept while
    // the car pulls 0.4 g and for 25 s after it passed 10 km/h.
    car.set(METRIC_ID_SPEED, 0);
    car.set(METRIC_ID_RPM, 2200);
    car.set(METRIC_ID_THROTTLE, 18);
    run(1500);
    car.set(METRIC_ID_THROTTLE, 70);
    run(300);
    CHECK((int)UI._active == perf, "race: a launch, on %zu, want the timers %d", UI._active, perf);
    car.set(METRIC_ID_LON_ACCEL, 0.4f);
    for (int v = 10; v <= 100; v += 10) {
        car.set(METRIC_ID_SPEED, (float)v);
        car.set(METRIC_ID_RPM, 5800);
        run(1100);
    }
    CHECK((int)UI._active == perf, "race: speeding up, on %zu, want the timers still", UI._active);
    shot("race_launch");
    car.set(METRIC_ID_LON_ACCEL, 0.02f);
    car.set(METRIC_ID_THROTTLE, 18);
    car.set(METRIC_ID_RPM, 2500);
    run(16000);
    CHECK((int)UI._active == 0, "race: 25 s after the launch, on %zu, want the tach", UI._active);

    // A steep road: the attitude after 3 s at 10 %, not before.
    car.set(METRIC_ID_ROAD_GRADE, -11);
    car.set(METRIC_ID_ROAD_PITCH, -6.3f);                 // atan(-0.11)
    run(2000);
    CHECK((int)UI._active == 0, "race: the attitude before its 3 s (%zu)", UI._active);
    run(1500);
    CHECK((int)UI._active == horizon, "race: 11 %% down, on %zu, want the attitude %d", UI._active, horizon);
    shot("race_steep");
    car.set(METRIC_ID_ROAD_GRADE, 2);
    car.set(METRIC_ID_ROAD_PITCH, 1.1f);
    run(5800);
    CHECK((int)UI._active == 0, "race: level again, on %zu", UI._active);

    // The manual gate: the race dash (gear, arrows, shift light) while M is used.
    car.set(METRIC_ID_GEAR_MANUAL, 3);
    car.set(METRIC_ID_SHIFT_UP_OK, 1);
    car.set(METRIC_ID_GEAR_LEVER, 'M');
    run(800);
    CHECK((int)UI._active == dash, "race: in M, on %zu, want the race dash %d", UI._active, dash);
    run(8000);
    CHECK((int)UI._active == dash, "race: the race dash went while still in M (%zu)", UI._active);
    shot("race_manual");
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    run(3800);
    CHECK((int)UI._active == 0, "race: back in D, on %zu, want the tach", UI._active);
    for (auto &l : host::logs) CHECK(l[0] != 'E', "race: error logged: %s", l.c_str());
}
#else
/* The rectangle's race layout, on the console out of the driver's sight: the
 * rest of the information. Its one rule: car info while the car stands in P,
 * the track dash back on driving off; no event of the road or the car moves
 * it and it never puts up a card - the round screens in sight carry those. */
SCENARIO(layout_race) {
    JsonDocument r;
    CHECK(layoutFile("race.json", r), "layouts/race.json does not read");
    cruise();
    layoutBoots("race", r);
    const int info = screenId("info");
    CHECK(screenOf("race_dash") == 0 && info > 0, "race: home %d, car info %d", screenOf("race_dash"), info);
    CHECK(!UI._watchEnabled && UI._lamps.strip() && !UI._lamps.popups(), "race: watchdog %d, strip %d, cards %d",
          UI._watchEnabled, UI._lamps.strip(), UI._lamps.popups());
    for (auto &s : UI._screens) CHECK(s.inSwipe, "race: a screen out of the swipe order");
    int rules = 0;
    for (JsonObject s : r["screens"].as<JsonArray>()) rules += !s["show_when"].isNull();
    CHECK(rules == 1, "race: %d screens come up by themselves, want only car info", rules);
    run(800);
    shot("race_dash");

    auto stays = [](const char *what) {
        CHECK((int)UI._active == 0 && !alertShown(), "race: %s - on %zu, card %d", what, UI._active, alertShown());
    };
    car.set(METRIC_ID_COOLANT_TEMP, 109);
    car.set(METRIC_ID_ATF_TEMP, 118);
    run(4000);
    stays("coolant 109 and CVT fluid 118");
    CHECK(lampOn("coolant_hot") && lampOn("custom_1"), "race: ENGINE HOT and CVT HOT not on the strip");
    shot("race_hot");
    car.set(METRIC_ID_COOLANT_TEMP, 91);
    car.set(METRIC_ID_ATF_TEMP, 58);
    car.set(METRIC_ID_LAT_ACCEL, 0.6f);
    car.set(METRIC_ID_ROAD_GRADE, 14);
    car.set(METRIC_ID_SSM_ROUGH_C1, 18);
    car.set(METRIC_ID_SSM_FINE_KNOCK, -3.0f);              // what the lights on Dec 2 read
    run(4000);
    CHECK(!lampOn("knock"), "race: -3 deg lit KNOCK");
    car.set(METRIC_ID_SSM_FINE_KNOCK, -4.5f);
    run(4000);
    stays("a corner, a steep road, a misfire and knock");
    CHECK(lampOn("knock"), "race: knock not on the strip");
    car.set(METRIC_ID_LAT_ACCEL, 0.05f);
    car.set(METRIC_ID_ROAD_GRADE, 2);
    car.set(METRIC_ID_SSM_ROUGH_C1, 0);
    car.set(METRIC_ID_SSM_FINE_KNOCK, 0);
    car.set(METRIC_ID_GEAR_MANUAL, 2);
    car.set(METRIC_ID_GEAR_LEVER, 'M');
    run(1500);
    stays("the manual gate");
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_SPEED, 0);
    car.set(METRIC_ID_THROTTLE, 70);
    run(1000);
    stays("a launch");
    car.set(METRIC_ID_THROTTLE, 12);
    car.set(METRIC_ID_RPM, 750);
    car.set(METRIC_ID_GEAR_LEVER, 'R');
    run(1000);
    stays("reverse");

    // Standing in P: car info, the track dash back at once in D.
    car.set(METRIC_ID_GEAR_LEVER, 'P');
    run(800);
    CHECK((int)UI._active == 0, "race: car info before its 1 s in P (%zu)", UI._active);
    run(800);
    CHECK((int)UI._active == info, "race: in P, on %zu, want car info %d", UI._active, info);
    shot("race_parked_info");
    run(20000);
    CHECK((int)UI._active == info, "race: car info went while still in P (%zu)", UI._active);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    run(500);
    CHECK((int)UI._active == 0, "race: in D, on %zu, want the track dash", UI._active);
    for (auto &l : host::logs) CHECK(l[0] != 'E', "race: error logged: %s", l.c_str());
}
#endif

#if LCD_WIDTH != LCD_HEIGHT
/* Motorsport themes (Race, Night, Subaru WR Blue, MoTeC Classic, Daylight,
 * Reference Cyan), automatic bus-light Day/Night switching (both CAN SW_LIGHTS
 * and Master nightMode flag), solid warning/critical tile fills, full-width
 * alert banner, and custom user theme CRUD over /api/theme. */
SCENARIO(cluster_themes_and_night) {
    JsonDocument d;
    CHECK(layoutFile("daily.json", d), "layouts/daily.json does not read");
    engineOn();
    car.set(METRIC_ID_RPM, 5850);
    car.set(METRIC_ID_SPEED, 118);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_GEAR, 4);
    car.set(METRIC_ID_COOLANT_TEMP, 91);
    car.set(METRIC_ID_IAT, 28);
    car.set(METRIC_ID_TIMING_ADV, 24.5f);
    car.set(METRIC_ID_THROTTLE, 78);
    car.set(METRIC_ID_ATF_TEMP, 86);
    car.set(METRIC_ID_OIL_TEMP, 99);
    car.set(METRIC_ID_ENGINE_LOAD, 82);
    car.set(METRIC_ID_MAF, 94.2f);
    car.set(METRIC_ID_FUEL_LEVEL, 64);
    car.set(METRIC_ID_TURN_LEFT, 0);
    boot(d);
    run(800);

    CHECK(Themes.active().id == "race", "boot day theme: %s", Themes.active().id.c_str());
    shot("theme_race");

    // Bus light switch (0x2108) turns on -> automatic switch to Night theme!
    car.set(METRIC_ID_SW_LIGHTS, 1);
    run(400);
    CHECK(Themes.active().id == "night", "SW_LIGHTS=1 did not switch to night: %s", Themes.active().id.c_str());
    shot("theme_night");

    // Bus light switch turns off -> automatic return to Race day theme!
    car.set(METRIC_ID_SW_LIGHTS, 0);
    run(400);
    CHECK(Themes.active().id == "race", "SW_LIGHTS=0 did not return to race: %s", Themes.active().id.c_str());

    // Master packet night flag also switches automatically!
    car.night = true;
    car.send();
    run(400);
    CHECK(Themes.active().id == "night", "Master nightMode did not switch to night: %s", Themes.active().id.c_str());
    car.night = false;
    car.send();
    run(400);
    CHECK(Themes.active().id == "race", "Master nightMode=false did not return to race");

    // Showcase shipped themes in pixel-exact simulator screenshots
    UI.showThemePreview("subaru_blue");
    run(250);
    CHECK(Themes.active().id == "subaru_blue" && Themes.active().accentBar, "subaru_blue accentBar");
    shot("theme_subaru_blue");

    UI.showThemePreview("motec");
    run(250);
    CHECK(Themes.active().id == "motec", "motec theme");
    shot("theme_motec");

    UI.showThemePreview("daylight");
    run(250);
    CHECK(Themes.active().id == "daylight", "daylight theme");
    shot("theme_daylight");

    // Trigger CVTF amber warning fill + Coolant critical red fill + full-width alert bar!
    car.set(METRIC_ID_ATF_TEMP, 109);
    car.set(METRIC_ID_COOLANT_TEMP, 117);
    run(800);
    CHECK(alertShown(), "overheat alert banner not shown");
    shot("theme_daylight_alert");

    UI.showThemePreview("race");
    run(250);
    shot("theme_race_alert");

    // REST CRUD: list themes, create custom theme, override built-in, reset & delete
    Config.enterConfigMode();
    Config._server.request(HTTP_GET, "/api/themes");
    CHECK(Config._server.code == 200 && Config._server.body.find("\"subaru_blue\"") != std::string::npos,
          "GET /api/themes failed (%d)", Config._server.code);

    Config._server.request(HTTP_POST, "/api/theme",
        R"({"id":"jdm_gold","name":"JDM Gold","bg":"#08080A","panel":"#141418","text":"#FFE082","accent":"#FFB300"})");
    CHECK(Config._server.code == 200 && hostfs::files.count("/themes/jdm_gold.json"),
          "POST /api/theme custom save failed (%d)", Config._server.code);
    CHECK(Themes.find("jdm_gold") != nullptr && Themes.active().id == "jdm_gold",
          "custom theme not active after save");

    Config._server.request(HTTP_POST, "/api/theme/delete", R"({"id":"jdm_gold"})");
    CHECK(Config._server.code == 200 && Themes.find("jdm_gold") == nullptr,
          "custom theme delete failed (%d)", Config._server.code);
}

/* Automatic unit conversion across tiles, hero readouts, perf trap speed and
 * watchdog alerts when user selects mph, Fahrenheit and psi. */
SCENARIO(cluster_unit_conversions) {
    JsonDocument d;
    CHECK(layoutFile("daily.json", d), "layouts/daily.json does not read");
    d["global"]["units_speed"]    = "mph";
    d["global"]["units_temp"]     = "f";
    d["global"]["units_pressure"] = "psi";
    engineOn();
    car.set(METRIC_ID_SPEED, 100.0f);         // 62.137 mph -> "62"
    car.set(METRIC_ID_COOLANT_TEMP, 100.0f);  // 212 °F -> "212"
    car.set(METRIC_ID_ATF_TEMP, 85.0f);       // 185 °F -> "185"
    car.set(METRIC_ID_OIL_PRESSURE, 2.0f);    // 29.0 psi
    boot(d);
    run(1200);

    const ScreenDef &rs = UI._screens[0];
    bool sawMph = false, sawCoolantF = false, sawCvtfF = false;
    for (const auto &b : rs.bindings) {
        if (b.metricId == METRIC_ID_SPEED && b.unitLabel) {
            sawMph = (b.units == "mph") && (std::string(lv_label_get_text(b.valueLabel)) == "62");
        }
        if (b.metricId == METRIC_ID_COOLANT_TEMP) {
            sawCoolantF = (b.units == "\xC2\xB0" "F") &&
                          (std::string(lv_label_get_text(b.valueLabel)) == "212");
        }
        if (b.metricId == METRIC_ID_ATF_TEMP) {
            sawCvtfF = (b.units == "\xC2\xB0" "F") &&
                       (std::string(lv_label_get_text(b.valueLabel)) == "185");
        }
    }
    CHECK(sawMph, "100 km/h hero did not convert to 62 mph");
    CHECK(sawCoolantF, "100 C coolant tile did not convert to 212 F");
    CHECK(sawCvtfF, "85 C CVTF tile did not convert to 185 F");
    shot("units_imperial_race_dash");

    // Watchdog alert converts 120 C coolant to 248 F!
    car.set(METRIC_ID_COOLANT_TEMP, 120.0f);
    run(600);
    CHECK(alertShown() && alertValue().find("248") != std::string::npos,
          "watchdog alert value not in F: '%s'", alertValue().c_str());
}

/* Custom Canvas page built from 0 (arbitrary widgets, custom text, entrance
 * animations) + modernized dash/bars/quad/diag + direct touch interactions
 * (tile LIVE/MAX/MIN tap, page-dot jump, Diagnostics theme pill tap). */
SCENARIO(cluster_canvas_and_touch) {
    JsonDocument d = shippedLayout();
    engineOn();
    car.set(METRIC_ID_RPM, 5400);
    car.set(METRIC_ID_SPEED, 96);
    car.set(METRIC_ID_GEAR_LEVER, 'D');
    car.set(METRIC_ID_GEAR, 3);
    car.set(METRIC_ID_COOLANT_TEMP, 90);
    car.set(METRIC_ID_ATF_TEMP, 84);
    car.set(METRIC_ID_OIL_TEMP, 98);
    car.set(METRIC_ID_THROTTLE, 68);
    car.set(METRIC_ID_ENGINE_LOAD, 74);
    car.set(METRIC_ID_BATT_VOLTAGE, 14.1f);
    car.set(METRIC_ID_BOOST, 0.45f);
    car.set(METRIC_ID_FUEL_LEVEL, 71);
    boot(d);
    run(800);

    // Capture modernized classic screens
    shot("modern_dash");
    gotoType("canvas");
    run(600);
    CHECK(UI._screens[UI._active].race >= 0, "not on canvas screen");
    shot("custom_canvas");

    gotoType("bars");
    run(500);
    shot("modern_bars");

    gotoType("quad");
    run(500);
    shot("modern_quad");

    // Direct touch on a tile cycles LIVE -> MAX -> MIN -> LIVE!
    gotoType("race_dash");
    run(500);
    car.set(METRIC_ID_COOLANT_TEMP, 102);
    run(500);
    car.set(METRIC_ID_COOLANT_TEMP, 86);
    run(500);

    ScreenDef &rd = UI._screens[UI._active];
    GaugeBinding *coolantTile = nullptr;
    for (auto &b : rd.bindings)
        if (b.metricId == METRIC_ID_COOLANT_TEMP && b.card) { coolantTile = &b; break; }
    CHECK(coolantTile != nullptr, "coolant tile not found on race_dash");
    if (coolantTile) {
        lv_obj_update_layout(rd.root);
        lv_area_t a;
        lv_obj_get_coords(coolantTile->card, &a);
        const int16_t tx = (int16_t)((a.x1 + a.x2) / 2);
        const int16_t ty = (int16_t)((a.y1 + a.y2) / 2);

        UI.onTap(tx, ty);
        run(200);
        CHECK(coolantTile->viewMode == TileMode::Max &&
              std::string(lv_label_get_text(coolantTile->valueLabel)) == "102",
              "tap 1 want MAX 102, got '%s'", lv_label_get_text(coolantTile->valueLabel));

        UI.onTap(tx, ty);
        run(200);
        CHECK(coolantTile->viewMode == TileMode::Min &&
              std::string(lv_label_get_text(coolantTile->valueLabel)) == "86",
              "tap 2 want MIN 86, got '%s'", lv_label_get_text(coolantTile->valueLabel));

        UI.onTap(tx, ty);
        run(200);
        CHECK(coolantTile->viewMode == TileMode::Live, "tap 3 did not return to LIVE");
    }

    // Tapping the Diagnostics theme pill cycles the active theme!
    gotoType("diag");
    run(400);
    shot("modern_diag");
    const String beforeTheme = Themes.active().id;
    lv_obj_update_layout(UI._screens[UI._active].root);
    lv_area_t tb;
    lv_obj_get_coords(UI._diagThemeBtn, &tb);
    UI.onTap((int16_t)((tb.x1 + tb.x2) / 2), (int16_t)((tb.y1 + tb.y2) / 2));
    run(200);
    CHECK(Themes.active().id != beforeTheme, "tapping diag theme pill did not cycle theme");
}
#endif


/* ─────────────────────────────── main ──────────────────────────────────── */

int main(int argc, char **argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    if (argc < 2 || !strcmp(argv[1], "--list")) {
        for (auto &kv : registry()) printf("%s\n", kv.first.c_str());
        return 0;
    }
    host::verbose = env("VERBOSE") == "1";
    auto it = registry().find(argv[1]);
    if (it == registry().end()) { printf("unknown scenario %s\n", argv[1]); return 2; }
    it->second();
    for (auto &f : g_fail) printf("  FAIL %s\n", f.c_str());
    return g_fail.empty() ? 0 : 1;
}
