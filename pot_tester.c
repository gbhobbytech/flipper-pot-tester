#include <furi.h>
#include <furi_hal.h>
#include <gui/gui.h>
#include <input/input.h>
#include <stdio.h>

typedef struct {
    FuriMutex* mutex;
    FuriMessageQueue* queue;
    uint16_t raw;
} PotTester;

static void draw_callback(Canvas* canvas, void* context) {
    PotTester* app = context;

    furi_mutex_acquire(app->mutex, FuriWaitForever);
    uint16_t raw = app->raw;
    furi_mutex_release(app->mutex);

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
    canvas_draw_str(canvas, 66, 63, "BACK: EXIT");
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
            if(event.key == InputKeyBack &&
               event.type == InputTypeShort) {
                running = false;
            }
        }
    }

    // Release resources on exit.
    view_port_enabled_set(view_port, false);
    gui_remove_view_port(gui, view_port);
    view_port_free(view_port);

    furi_record_close(RECORD_GUI);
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
