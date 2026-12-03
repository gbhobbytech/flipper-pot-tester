#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <notification/notification.h>
#include <notification/notification_messages.h>
#include <stdio.h>
#include <storage/storage.h>
#include "entech_ui.h"

typedef enum {
    PageMenu,
    PageLive,
    PageSweep,
    PageIdentify,
    PageCalibration,
    PageEndpoints,
    PageIdentifyResult,
    PageCalibrationResult
} PotPage;

typedef struct {
    FuriMutex* mutex;
    FuriMessageQueue* queue;
    uint16_t raw;
    uint16_t raw_min;
    uint16_t raw_max;
    uint16_t first_endpoint;
    bool first_captured;
    bool identifying;
    uint16_t midpoint;
    uint32_t pullup_ohms;
    uint8_t reference_index;
    uint8_t cal_count;
    uint8_t cal_next;
    uint16_t cal_samples[8];
    uint16_t cal_average;
    bool cal_stable;
    bool cal_saved;
    PotPage page;
    uint8_t menu_index;
} PotTester;

static const char* const menu_items[] = {
    "LIVE TEST",
    "SWEEP ANALYSIS",
    "IDENTIFY POT",
    "CALIBRATION"
};

#define MENU_COUNT 4

static void draw_menu(Canvas* canvas, uint8_t selected) {
    canvas_set_color(canvas, ColorBlack);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10, "POT TESTER");
    canvas_draw_line(canvas, 4, 13, 123, 13);

    canvas_set_font(canvas, FontSecondary);

    for(uint8_t i = 0; i < MENU_COUNT; i++) {
        int32_t baseline = 23 + i * 10;

        if(i == selected) {
            canvas_draw_rbox(
                canvas, 2, baseline - 9, 124, 11, 1);
            canvas_set_color(canvas, ColorWhite);
        }

        canvas_draw_str(
            canvas, 5, baseline, menu_items[i]);

        canvas_set_color(canvas, ColorBlack);
    }

    entech_menu_footer(canvas);
}

#define MIN_ADC_SPAN 32
#define ADC_SATURATION 4090

static bool endpoints_valid(uint16_t min, uint16_t max) {
    return max > min &&
           (max - min) >= MIN_ADC_SPAN &&
           max < ADC_SATURATION;
}

// Rounded electrical position; clamp outside the captured range.
static uint8_t pot_position(uint16_t raw, uint16_t min, uint16_t max) {
    if(max <= min || raw <= min) return 0;
    if(raw >= max) return 100;

    uint32_t span = max - min;
    return ((uint32_t)(raw - min) * 100 + span / 2) / span;
}

static void begin_endpoints(PotTester* app, bool identifying) {
    app->identifying = identifying;
    app->midpoint = 0;
    app->first_captured = false;
    app->first_endpoint = 0;
    app->page = PageEndpoints;
}

static void capture_endpoint(PotTester* app) {
    uint16_t raw = app->raw;
    if(raw >= ADC_SATURATION) return;

    if(!app->first_captured) {
        app->first_endpoint = raw;
        app->first_captured = true;
        return;
    }

    uint16_t min = raw < app->first_endpoint ? raw : app->first_endpoint;
    uint16_t max = raw > app->first_endpoint ? raw : app->first_endpoint;

    if(endpoints_valid(min, max)) {
        app->raw_min = min;
        app->raw_max = max;
        app->page = app->identifying ? PageIdentify : PageLive;
    }
}

static void draw_endpoints(
    Canvas* canvas, uint16_t raw, bool first_captured, uint16_t first, bool identifying) {
    char text[32];

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10,
        identifying ? (first_captured ? "IDENTIFY 2/3" : "IDENTIFY 1/3") :
                      (first_captured ? "CALIBRATE 2/2" : "CALIBRATE 1/2"));
    canvas_draw_line(canvas, 4, 13, 123, 13);
    canvas_set_font(canvas, FontSecondary);

    canvas_draw_str_aligned(canvas, 64, 25, AlignCenter, AlignBottom,
        first_captured ? "TURN TO OTHER STOP" : "TURN TO FIRST STOP");

    snprintf(text, sizeof(text), "ADC: %u", (unsigned)raw);
    canvas_draw_str_aligned(canvas, 64, 38, AlignCenter, AlignBottom, text);

    uint16_t min = raw < first ? raw : first;
    uint16_t max = raw > first ? raw : first;
    if(raw >= ADC_SATURATION) {
        canvas_draw_str_aligned(canvas, 64, 50, AlignCenter, AlignBottom,
            "ADC LIMIT - CHECK POT");
    } else if(first_captured && !endpoints_valid(min, max)) {
        canvas_draw_str_aligned(canvas, 64, 50, AlignCenter, AlignBottom,
            "MORE RANGE NEEDED");
    } else {
        entech_hint_ok(canvas, 4, 63, "CAPTURE");
    }
    canvas_draw_str(canvas, 102, 63, "BACK");
}

// Effective divider model. Supply and ADC scale remain nominal.
#define IDENTIFY_PULLUP_OHMS 40000U
#define IDENTIFY_SUPPLY_MV 3300U
#define IDENTIFY_ADC_REF_MV 2500U
#define CAL_MIN_PULLUP 15000U
#define CAL_MAX_PULLUP 80000U
#define CAL_MAGIC 0x504F5431U
#define CAL_PATH APP_DATA_PATH("calibration.bin")
#define CAL_SAMPLES 8U
#define CAL_NOISE_COUNTS 6U

static const uint32_t reference_values[] = {4700U, 10000U, 22000U, 47000U};
#define REF_COUNT (sizeof(reference_values) / sizeof(reference_values[0]))

typedef struct {
    uint32_t magic;
    uint32_t pullup_ohms;
} CalibrationRecord;

static bool pullup_valid(uint32_t ohms) {
    return ohms >= CAL_MIN_PULLUP && ohms <= CAL_MAX_PULLUP;
}

static uint32_t calibration_estimate(uint16_t raw, uint32_t reference) {
    if(raw < MIN_ADC_SPAN || raw >= ADC_SATURATION) return 0;
    // Use raw counts directly to avoid rounding the voltage to millivolts.
    uint32_t v = (uint32_t)raw * IDENTIFY_ADC_REF_MV;
    uint32_t supply = 4095U * IDENTIFY_SUPPLY_MV;
    uint64_t result = ((uint64_t)reference * (supply - v) + v / 2U) / v;
    if(result < CAL_MIN_PULLUP || result > CAL_MAX_PULLUP) return 0;
    return (uint32_t)result;
}

static uint32_t resistance_estimate(uint16_t min, uint16_t max, uint32_t pullup) {
    if(!endpoints_valid(min, max) || !pullup_valid(pullup)) return 0;
    uint32_t low_limit = (max - min) / 20U;
    if(low_limit < 8U) low_limit = 8U;
    if(min > low_limit) return 0;
    uint32_t v = (uint32_t)max * IDENTIFY_ADC_REF_MV;
    uint32_t denominator = 4095U * IDENTIFY_SUPPLY_MV - v;
    return (uint32_t)(((uint64_t)pullup * v + denominator / 2U) / denominator);
}

static bool calibration_load(uint32_t* pullup) {
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    CalibrationRecord record = {0};
    bool ok = storage_file_open(file, CAL_PATH, FSAM_READ, FSOM_OPEN_EXISTING);
    if(ok) {
        ok = storage_file_read(file, &record, sizeof(record)) == sizeof(record) &&
             record.magic == CAL_MAGIC && pullup_valid(record.pullup_ohms);
    }
    storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
    if(ok) *pullup = record.pullup_ohms;
    return ok;
}

static bool calibration_save(uint32_t pullup) {
    Storage* storage = furi_record_open(RECORD_STORAGE);
    File* file = storage_file_alloc(storage);
    CalibrationRecord record = {CAL_MAGIC, pullup};
    bool ok = storage_file_open(file, CAL_PATH, FSAM_WRITE, FSOM_CREATE_ALWAYS);
    if(ok) ok = storage_file_write(file, &record, sizeof(record)) == sizeof(record);
    bool closed = storage_file_close(file);
    storage_file_free(file);
    furi_record_close(RECORD_STORAGE);
    return ok && closed;
}

static void begin_calibration(PotTester* app) {
    app->cal_count = 0;
    app->cal_average = app->raw;
    app->cal_next = 0;
    app->cal_stable = false;
    app->page = PageCalibration;
}

static void calibration_sample(PotTester* app, uint16_t raw) {
    app->cal_samples[app->cal_next] = raw;
    app->cal_next = (app->cal_next + 1U) % CAL_SAMPLES;
    if(app->cal_count < CAL_SAMPLES) app->cal_count++;
    uint32_t sum = 0;
    uint16_t min = 4095, max = 0;
    for(uint8_t i = 0; i < app->cal_count; i++) {
        uint16_t sample = app->cal_samples[i];
        sum += sample;
        if(sample < min) min = sample;
        if(sample > max) max = sample;
    }
    app->cal_average = (sum + app->cal_count / 2U) / app->cal_count;
    app->cal_stable = app->cal_count == CAL_SAMPLES &&
        (uint32_t)(max - min) <= CAL_NOISE_COUNTS && max < ADC_SATURATION;
}

static void draw_calibration(Canvas* canvas, uint32_t reference, uint16_t raw, bool stable) {
    char text[32];
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10, "CALIBRATION");
    canvas_draw_line(canvas, 4, 13, 123, 13);
    canvas_set_font(canvas, FontSecondary);
    entech_draw_up(canvas, 7, 20);
    entech_draw_down(canvas, 14, 20);
    snprintf(text, sizeof(text), "REF: %lu.%lu kOhm",
        (unsigned long)(reference / 1000U), (unsigned long)(reference % 1000U / 100U));
    canvas_draw_str(canvas, 20, 24, text);
    canvas_draw_str_aligned(canvas, 64, 35, AlignCenter, AlignBottom, "6+7 -> R -> 8");
    snprintf(text, sizeof(text), "ADC: %u", (unsigned)raw);
    canvas_draw_str_aligned(canvas, 64, 46, AlignCenter, AlignBottom, text);
    if(stable && calibration_estimate(raw, reference)) {
        entech_hint_ok(canvas, 4, 63, "CAPTURE");
    } else {
        canvas_draw_str(canvas, 4, 63, stable ? "CHECK REF" : "WAIT / SETTLE");
    }
    canvas_draw_str(canvas, 102, 63, "BACK");
}

static void draw_calibration_result(Canvas* canvas, uint32_t pullup, bool saved) {
    char text[32];
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10, "CAL RESULT");
    canvas_draw_line(canvas, 4, 13, 123, 13);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 25, AlignCenter, AlignBottom, "EFFECTIVE PULL-UP");
    uint32_t tenths = (pullup + 50U) / 100U;
    snprintf(text, sizeof(text), "%lu.%lu kOhm",
        (unsigned long)(tenths / 10U), (unsigned long)(tenths % 10U));
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str_aligned(canvas, 64, 39, AlignCenter, AlignBottom, text);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 51, AlignCenter, AlignBottom,
        saved ? "SAVED - ACTIVE" : "ACTIVE - NOT SAVED");
    entech_hint_ok(canvas, 4, 63, "RETEST");
    canvas_draw_str(canvas, 102, 63, "BACK");
}

static const char* taper_estimate(uint8_t midpoint) {
    if(midpoint <= 2 || midpoint >= 98) return "UNCLEAR - CHECK MID";
    if(midpoint >= 40 && midpoint <= 60) return "LINEAR-LIKE";
    if(midpoint <= 25 || midpoint >= 75) return "LOG-LIKE";
    return "TAPER UNCLEAR";
}

static bool midpoint_valid(uint16_t raw, uint16_t min, uint16_t max) {
    return endpoints_valid(min, max) && raw >= min && raw <= max;
}

static void draw_identify_mid(Canvas* canvas, uint16_t raw, uint16_t min, uint16_t max) {
    char text[32];
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10, "IDENTIFY 3/3");
    canvas_draw_line(canvas, 4, 13, 123, 13);
    canvas_set_font(canvas, FontSecondary);
    canvas_draw_str_aligned(canvas, 64, 25, AlignCenter, AlignBottom, "TURN SHAFT HALFWAY");
    canvas_draw_str_aligned(canvas, 64, 36, AlignCenter, AlignBottom, "PHYSICAL MIDPOINT");
    snprintf(text, sizeof(text), "ADC: %u", (unsigned)raw);
    canvas_draw_str_aligned(canvas, 64, 48, AlignCenter, AlignBottom, text);
    if(midpoint_valid(raw, min, max)) {
        entech_hint_ok(canvas, 4, 63, "CAPTURE");
    } else {
        canvas_draw_str(canvas, 4, 63, "CHECK RANGE");
    }
    canvas_draw_str(canvas, 102, 63, "BACK");
}

static void draw_identify_result(Canvas* canvas, uint16_t min, uint16_t max, uint16_t mid, uint32_t pullup) {
    char text[32];
    uint32_t ohms = resistance_estimate(min, max, pullup);
    uint8_t percent = pot_position(mid, min, max);
    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10, "IDENTIFY RESULT");
    canvas_draw_line(canvas, 4, 13, 123, 13);
    if(ohms == 0) {
        snprintf(text, sizeof(text), "CHECK GND / ENDS");
        canvas_set_font(canvas, FontSecondary);
    } else if(ohms < 1000U) {
        snprintf(text, sizeof(text), "~%lu Ohm", (unsigned long)ohms);
    } else {
        uint32_t tenths = (ohms + 50U) / 100U;
        snprintf(text, sizeof(text), "~%lu.%lu kOhm",
            (unsigned long)(tenths / 10U), (unsigned long)(tenths % 10U));
    }
    canvas_draw_str_aligned(canvas, 64, 28, AlignCenter, AlignBottom, text);
    canvas_set_font(canvas, FontSecondary);
    snprintf(text, sizeof(text), "MIDPOINT: %u%%", (unsigned)percent);
    canvas_draw_str_aligned(canvas, 64, 40, AlignCenter, AlignBottom, text);
    canvas_draw_str_aligned(canvas, 64, 51, AlignCenter, AlignBottom,
        ohms ? taper_estimate(percent) : "RETEST WIRING");
    entech_hint_ok(canvas, 4, 63, "RETEST");
    canvas_draw_str(canvas, 102, 63, "BACK");
}

static void draw_live(
    Canvas* canvas, uint16_t raw,
    uint16_t min, uint16_t max) {

    char text[32];
    uint8_t position = pot_position(raw, min, max);
    uint32_t eq_cv = ((uint32_t)position * 330 + 50) / 100;

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10, "LIVE TEST");
    canvas_draw_line(canvas, 4, 13, 123, 13);

    // Semicircular dial coordinates.
    static const int8_t dx[] = {
        -22, -21, -18, -13, -7, 0,
        7, 13, 18, 21, 22
    };

    static const int8_t dy[] = {
        0, -7, -13, -18, -21, -22,
        -21, -18, -13, -7, 0
    };

    const int32_t cx = 31;
    const int32_t cy = 43;

    // Draw the dial arc.
    for(uint8_t i = 0; i < 10; i++) {
        canvas_draw_line(
            canvas,
            cx + dx[i], cy + dy[i],
            cx + dx[i + 1], cy + dy[i + 1]);
    }

    // Draw scale markings.
    for(uint8_t i = 0; i <= 10; i++) {
        canvas_draw_line(
            canvas,
            cx + dx[i], cy + dy[i],
            cx + dx[i] * 18 / 22,
            cy + dy[i] * 18 / 22);
    }

    // Interpolate the needle position.
    uint8_t index = position / 10;
    uint8_t remainder = position % 10;

    int32_t nx = dx[index];
    int32_t ny = dy[index];

    if(index < 10) {
        nx += (dx[index + 1] - dx[index]) *
              remainder / 10;
        ny += (dy[index + 1] - dy[index]) *
              remainder / 10;
    }

    int32_t needle_y = ny * 17 / 22;
    // A non-endpoint reading must not look like a horizontal endpoint.
    if(position > 0 && position < 100 && needle_y == 0) needle_y = -1;
    canvas_draw_line(canvas, cx, cy, cx + nx * 17 / 22, cy + needle_y);

    canvas_draw_disc(canvas, cx, cy, 2);

    // Numerical position.
    snprintf(text, sizeof(text),
        "%u%%", (unsigned)position);

    canvas_draw_str_aligned(
        canvas, 94, 29,
        AlignCenter, AlignCenter, text);

    canvas_set_font(canvas, FontSecondary);

    // Equivalent output for a 3.3 V supply, not measured ADC voltage.
    snprintf(text, sizeof(text), "%lu.%02lu V EQ",
        (unsigned long)(eq_cv / 100),
        (unsigned long)(eq_cv % 100));

    canvas_draw_str_aligned(
        canvas, 94, 43,
        AlignCenter, AlignCenter, text);

    canvas_draw_str(canvas, 7, 54, "0");
    canvas_draw_str(canvas, 44, 54, "100");

    snprintf(text, sizeof(text), "ADC:%u", (unsigned)raw);
    canvas_draw_str_aligned(canvas, 94, 54, AlignCenter, AlignBottom, text);
    entech_hint_hold(canvas, 4, 63, "RECAL");
    canvas_draw_str(canvas, 102, 63, "BACK");
}

static void draw_callback(Canvas* canvas, void* context) {
    PotTester* app = context;

    furi_mutex_acquire(app->mutex, FuriWaitForever);

    uint16_t raw = app->raw;
    uint16_t min = app->raw_min;
    uint16_t max = app->raw_max;
    uint16_t first = app->first_endpoint;
    bool first_captured = app->first_captured;
    bool identifying = app->identifying;
    uint16_t midpoint = app->midpoint;
    uint32_t pullup = app->pullup_ohms;
    uint32_t reference = reference_values[app->reference_index];
    uint16_t cal_average = app->cal_average;
    bool cal_stable = app->cal_stable;
    bool cal_saved = app->cal_saved;
    PotPage page = app->page;
    uint8_t selected = app->menu_index;

    furi_mutex_release(app->mutex);

    canvas_clear(canvas);
    canvas_set_color(canvas, ColorBlack);

    switch(page) {

    case PageMenu:
        draw_menu(canvas, selected);
        break;

    case PageEndpoints:
        draw_endpoints(canvas, raw, first_captured, first, identifying);
        break;

    case PageLive:
        draw_live(canvas, raw, min, max);
        break;

    case PageIdentify:
        draw_identify_mid(canvas, raw, min, max);
        break;

    case PageIdentifyResult:
        draw_identify_result(canvas, min, max, midpoint, pullup);
        break;

    case PageCalibration:
        draw_calibration(canvas, reference, cal_average, cal_stable);
        break;

    case PageCalibrationResult:
        draw_calibration_result(canvas, pullup, cal_saved);
        break;

    default:
        canvas_set_font(canvas, FontPrimary);

        canvas_draw_str(
            canvas, 4, 10,
            menu_items[page - PageLive]);

        canvas_draw_line(canvas, 4, 13, 123, 13);

        canvas_set_font(canvas, FontSecondary);

        canvas_draw_str_aligned(
            canvas, 64, 32,
            AlignCenter, AlignCenter, "COMING SOON");

        canvas_draw_str(canvas, 102, 63, "BACK");
        break;
    }
}

// App-local inactivity timeout. No changes to system settings.
#define BACKLIGHT_TIMEOUT_MS 60000U
#define WAKE_ADC_THRESHOLD 6U

typedef struct {
    bool held;
    uint32_t last_activity;
    uint16_t adc_reference;
    PotPage previous_page;
} PotBacklight;

static void backlight_release(NotificationApp* notifications, PotBacklight* state) {
    if(state->held) {
        notification_message_block(notifications, &sequence_display_backlight_enforce_auto);
        state->held = false;
    }
}

static void backlight_update(
    NotificationApp* notifications, PotBacklight* state,
    PotPage page, uint16_t raw, bool activity) {
    uint32_t now = furi_get_tick();

    // Ignore stale readings when entering a different screen.
    if(page != state->previous_page) {
        state->adc_reference = raw;
        state->previous_page = page;
    }

    if(page == PageLive || page == PageEndpoints || page == PageIdentify ||
       page == PageCalibration) {
        uint16_t change = raw >= state->adc_reference ?
            raw - state->adc_reference : state->adc_reference - raw;
        if(change >= WAKE_ADC_THRESHOLD) {
            state->adc_reference = raw;
            activity = true;
        }
    }

    if(activity) {
        state->last_activity = now;
        // The firmware uses a reference-counted lock. Acquire only once.
        if(!state->held) {
            notification_message_block(notifications, &sequence_display_backlight_enforce_on);
            state->held = true;
        }
    } else if(state->held &&
              (uint32_t)(now - state->last_activity) >=
                  furi_ms_to_ticks(BACKLIGHT_TIMEOUT_MS)) {
        backlight_release(notifications, state);
    }
}

static void input_callback(InputEvent* event, void* context) {
    PotTester* app = context;
    furi_message_queue_put(app->queue, event, 0);
}

int32_t pot_tester_app(void* p) {
    UNUSED(p);

    PotTester app = {0};
    app.pullup_ohms = IDENTIFY_PULLUP_OHMS;
    app.reference_index = 1; // 10 kOhm default.
    app.cal_saved = calibration_load(&app.pullup_ohms);

    app.mutex = furi_mutex_alloc(FuriMutexTypeNormal);
    app.queue = furi_message_queue_alloc(
        8, sizeof(InputEvent));

    // Configure PC3 as an analogue input.
    furi_hal_gpio_init(
        &gpio_ext_pc3,
        GpioModeAnalog,
        GpioPullNo,
        GpioSpeedLow);

    // Excite potentiometer using internal pull-up resistor.
    furi_hal_gpio_init(
        &gpio_ext_pb2,
        GpioModeInput,
        GpioPullUp,
        GpioSpeedLow);

    // Acquire and configure the ADC.
    FuriHalAdcHandle* adc = furi_hal_adc_acquire();

    furi_hal_adc_configure_ex(
        adc,
        FuriHalAdcScale2500,
        FuriHalAdcClockSync64,
        FuriHalAdcOversample16,
        FuriHalAdcSamplingtime247_5);

    // Set up the display.
    ViewPort* view_port = view_port_alloc();

    view_port_draw_callback_set(
        view_port, draw_callback, &app);

    view_port_input_callback_set(
        view_port, input_callback, &app);

    Gui* gui = furi_record_open(RECORD_GUI);
    gui_add_view_port(gui, view_port, GuiLayerFullscreen);

    NotificationApp* notifications = furi_record_open(RECORD_NOTIFICATION);
    PotBacklight backlight = {0};
    backlight_update(notifications, &backlight, PageMenu, 0, true);

    bool running = true;
    InputEvent event;

    while(running) {
        uint16_t raw = furi_hal_adc_read(adc, FuriHalAdcChannel4);

        furi_mutex_acquire(app.mutex, FuriWaitForever);
        app.raw = raw;
        if(app.page == PageCalibration) calibration_sample(&app, raw);
        furi_mutex_release(app.mutex);

        view_port_update(view_port);

        bool button_activity = false;
        uint32_t pending_calibration = 0;
        if(furi_message_queue_get(app.queue, &event, 50) == FuriStatusOk) {
            button_activity = event.type != InputTypeRelease;
            furi_mutex_acquire(app.mutex, FuriWaitForever);

            if(event.type == InputTypeShort) {
                if(app.page == PageMenu) {
                    switch(event.key) {
                    case InputKeyUp:
                        app.menu_index = (app.menu_index + MENU_COUNT - 1) % MENU_COUNT;
                        break;
                    case InputKeyDown:
                        app.menu_index = (app.menu_index + 1) % MENU_COUNT;
                        break;
                    case InputKeyOk:
                        if(app.menu_index == 0) {
                            begin_endpoints(&app, false);
                        } else if(app.menu_index == 2) {
                            begin_endpoints(&app, true);
                        } else if(app.menu_index == 3) {
                            begin_calibration(&app);
                        } else {
                            app.page = (PotPage)(PageLive + app.menu_index);
                        }
                        break;
                    case InputKeyBack:
                        running = false;
                        break;
                    default:
                        break;
                    }
                } else if(event.key == InputKeyBack) {
                    app.page = PageMenu;
                } else if(app.page == PageEndpoints && event.key == InputKeyOk) {
                    capture_endpoint(&app);
                } else if(app.page == PageIdentify && event.key == InputKeyOk) {
                    if(midpoint_valid(app.raw, app.raw_min, app.raw_max)) {
                        app.midpoint = app.raw;
                        app.page = PageIdentifyResult;
                    }
                } else if(app.page == PageIdentifyResult && event.key == InputKeyOk) {
                    begin_endpoints(&app, true);
                } else if(app.page == PageCalibration) {
                    if(event.key == InputKeyUp) {
                        app.reference_index = (app.reference_index + REF_COUNT - 1U) % REF_COUNT;
                        begin_calibration(&app);
                    } else if(event.key == InputKeyDown) {
                        app.reference_index = (app.reference_index + 1U) % REF_COUNT;
                        begin_calibration(&app);
                    } else if(event.key == InputKeyOk && app.cal_stable) {
                        pending_calibration = calibration_estimate(
                            app.cal_average, reference_values[app.reference_index]);
                    }
                } else if(app.page == PageCalibrationResult && event.key == InputKeyOk) {
                    begin_calibration(&app);
                }
            } else if(event.type == InputTypeLong &&
                      event.key == InputKeyOk && app.page == PageLive) {
                begin_endpoints(&app, false);
            }

            furi_mutex_release(app.mutex);
        }

        // Storage I/O and notifications must run outside the GUI state mutex.
        if(pending_calibration) {
            bool saved = calibration_save(pending_calibration);
            furi_mutex_acquire(app.mutex, FuriWaitForever);
            app.pullup_ohms = pending_calibration;
            app.cal_saved = saved;
            app.page = PageCalibrationResult;
            furi_mutex_release(app.mutex);
        }

        // Notification calls must run outside the GUI state mutex.
        if(running) {
            backlight_update(notifications, &backlight, app.page, raw, button_activity);
        }
    }

    // Return the backlight to automatic control even when exiting early.
    backlight_release(notifications, &backlight);
    furi_record_close(RECORD_NOTIFICATION);

    // Release resources on exit.
    view_port_enabled_set(view_port, false);
    gui_remove_view_port(gui, view_port);
    view_port_free(view_port);

    furi_record_close(RECORD_GUI);
    furi_hal_adc_release(adc);
    // Disable excitation on exit.
    furi_hal_gpio_init(
        &gpio_ext_pb2,
        GpioModeAnalog,
        GpioPullNo,
        GpioSpeedLow);

    furi_message_queue_free(app.queue);
    furi_mutex_free(app.mutex);

    return 0;
}
