#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <stdio.h>
#include "entech_ui.h"

typedef enum {
    PageMenu,
    PageLive,
    PageSweep,
    PageIdentify,
    PageCalibration
} PotPage;

typedef struct {
    FuriMutex* mutex;
    FuriMessageQueue* queue;
    uint16_t raw;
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


static void draw_callback(Canvas* canvas, void* context) {
    PotTester* app = context;

        furi_mutex_acquire(app->mutex, FuriWaitForever);

    uint16_t raw = app->raw;
    PotPage page = app->page;
    uint8_t selected = app->menu_index;

    furi_mutex_release(app->mutex);

    canvas_clear(canvas);

    if(page == PageMenu) {
        draw_menu(canvas, selected);
        return;
    }

    if(page != PageLive) {
        canvas_set_font(canvas, FontPrimary);
        canvas_draw_str(
            canvas, 4, 10, menu_items[page - PageLive]);

        canvas_draw_line(canvas, 4, 13, 123, 13);

        canvas_set_font(canvas, FontSecondary);
        canvas_draw_str_aligned(
            canvas, 64, 32,
            AlignCenter, AlignCenter, "COMING SOON");

        entech_menu_footer(canvas);
        return;
    }


    uint32_t mv = (uint32_t)raw * 2500 / 4095;
    char text[32];

    canvas_clear(canvas);

    canvas_set_font(canvas, FontPrimary);
    canvas_draw_str(canvas, 4, 10, "POT TESTER v0.1");
    canvas_draw_line(canvas, 4, 13, 123, 13);

    snprintf(text, sizeof(text), "%lu.%02lu V",
             (unsigned long)(mv / 1000),
             (unsigned long)((mv % 1000) / 10));

    canvas_draw_str_aligned(
        canvas, 64, 29,
        AlignCenter, AlignCenter, text);

    canvas_set_font(canvas, FontSecondary);

    snprintf(text, sizeof(text),
             "ADC: %u / 4095", (unsigned)raw);

    canvas_draw_str_aligned(
        canvas, 64, 42,
        AlignCenter, AlignCenter, text);

    canvas_draw_frame(canvas, 4, 46, 120, 8);
    canvas_draw_box(
        canvas, 6, 48,
        (uint32_t)raw * 116 / 4095, 4);

    canvas_draw_str(canvas, 4, 63, "PC3");
    canvas_draw_str(canvas, 66, 63, "BACK: MENU");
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

    bool running = true;
    InputEvent event;

    while(running) {
        uint16_t raw = furi_hal_adc_read(
            adc, FuriHalAdcChannel4);

        furi_mutex_acquire(app.mutex, FuriWaitForever);
        app.raw = raw;
        furi_mutex_release(app.mutex);

        view_port_update(view_port);

                if(furi_message_queue_get(
               app.queue, &event, 50) == FuriStatusOk) {

            if(event.type == InputTypeShort) {

                furi_mutex_acquire(
                    app.mutex, FuriWaitForever);

                if(app.page == PageMenu) {

                    switch(event.key) {

                    case InputKeyUp:
                        app.menu_index =
                            (app.menu_index + MENU_COUNT - 1)
                            % MENU_COUNT;
                        break;

                    case InputKeyDown:
                        app.menu_index =
                            (app.menu_index + 1)
                            % MENU_COUNT;
                        break;

                    case InputKeyOk:
                        app.page =
                            (PotPage)(PageLive + app.menu_index);
                        break;

                    case InputKeyBack:
                        running = false;
                        break;

                    default:
                        break;
                    }

                } else if(event.key == InputKeyBack) {
                    app.page = PageMenu;
                }

                furi_mutex_release(app.mutex);
            }
        }
    }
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