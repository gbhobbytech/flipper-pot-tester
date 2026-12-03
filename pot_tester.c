#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <notification/notification.h>
#include <notification/notification_messages.h>
#include <stdio.h>
#include "entech_ui.h"

typedef enum {
    PageMenu,
    PageLive,
    PageSweep,
    PageIdentify,
    PageCalibration,
    PageEndpoints,
    PageIdentifyResult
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

// Nominal divider model; replace with instrument calibration later.
#define IDENTIFY_PULLUP_OHMS 40000U
#define IDENTIFY_SUPPLY_MV 3300U
#define IDENTIFY_ADC_REF_MV 2500U

static uint32_t resistance_estimate(uint16_t min, uint16_t max) {
    if(!endpoints_valid(min, max)) return 0;
    // A grounded endpoint should be near zero; reject obviously wrong wiring.
    uint32_t low_limit = (max - min) / 20U;
    if(low_limit < 8U) low_limit = 8U;
    if(min > low_limit) return 0;
    uint32_t mv = ((uint32_t)max * IDENTIFY_ADC_REF_MV + 2047U) / 4095U;
    if(mv == 0 || mv >= IDENTIFY_SUPPLY_MV) return 0;
    uint32_t denominator = IDENTIFY_SUPPLY_MV - mv;
    return (IDENTIFY_PULLUP_OHMS * mv + denominator / 2U) / denominator;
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

static void draw_identify_result(Canvas* canvas, uint16_t min, uint16_t max, uint16_t mid) {
    char text[32];
    uint32_t ohms = resistance_estimate(min, max);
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
        draw_identify_result(canvas, min, max, midpoint);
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

    if(page == PageLive || page == PageEndpoints || page == PageIdentify) {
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
        furi_mutex_release(app.mutex);

        view_port_update(view_port);

        bool button_activity = false;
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
                }
            } else if(event.type == InputTypeLong &&
                      event.key == InputKeyOk && app.page == PageLive) {
                begin_endpoints(&app, false);
            }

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
