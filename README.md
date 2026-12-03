# Pot Tester

An Enlighten Tech Flipper Zero application for testing passive potentiometers using three GPIO connections. Designed for classroom use and practical electronics diagnosis.

## Connection guide

Disconnect the potentiometer from its circuit and any external power before connecting it to the Flipper.

| Flipper physical pin | GPIO | Potentiometer terminal |
| --- | --- | --- |
| 6 | PB2 | Outer terminal / VCC side |
| 7 | PC3 | Wiper / D1, if marked as the analogue wiper |
| 8 | GND | Other outer terminal / GND |

VCC and D1 are example terminal labels found on some modules, not universal pin names. Verify the module pinout before connecting. This application is intended for passive resistive potentiometers, not powered or digital-output modules. PB2 is a weak pull-up excitation point, not a power supply rail. Do not connect external voltage or the Flipper's 3.3 V or 5 V power pins to this circuit.

Double-press OK on the main menu to open Help. Use Left and Right to navigate the connection, operating instructions and About pages; Back returns to the menu.

## Modes

- **Live Test:** Capture both physical end stops, then view electrical position, raw ADC counts and an equivalent 0-3.3 V output. Hold OK to recalibrate.
- **Sweep Analysis:** Perform three guided sweeps to look for electrical irregularities. A summary, per-pass details and electrical region map are available. Rotate steadily over 3-5 seconds per sweep.
- **Identify Pot:** Capture both ends and the mechanical midpoint to estimate total resistance and suggest a taper type.
- **Calibration:** Use a known 4.7, 10, 22 or 47 kOhm reference resistor to estimate the effective internal pull-up resistance. Join pins 6 and 7 to one resistor terminal and pin 8 to the other. Select the matching reference value and capture a stable reading. Calibration is saved to application data on the SD card.

The display is kept awake during activity and returns to normal automatic backlight control after 60 seconds without significant input. The application does not change the saved system backlight settings.

## Measurement method

PB2 is configured as an input with its internal pull-up enabled. The pull-up and potentiometer form a resistive voltage divider. PC3 measures the wiper using the ADC's 2.5 V scale. This allows a useful measurement range without an external excitation circuit for suitable potentiometers.

PWM excitation was investigated during development but is not used in the current implementation. The internal pull-up method replaced it after hardware testing showed improved coverage for the tested potentiometer.

Endpoint calibration normalises the electrical reading between the two captured limits. The displayed **V EQ** is an equivalent voltage scaled to 0-3.3 V, not the actual voltage at PC3 or PB2. Raw ADC counts are retained for measurement and diagnosis.

Resistance estimation uses the voltage divider relationship:

    Rpot = Rpullup * Vmax / (3.3 - Vmax)

Without instrument calibration, the nominal pull-up estimate is 40 kOhm. With a known reference resistor, the application estimates the effective pull-up:

    Rpullup = Rref * (3.3 - Vref) / Vref

These calculations assume a nominal 3.3 V rail and ADC voltage scale. Calibration improves the estimate but does not eliminate measurement uncertainty.

## Limitations

- Low-resistance potentiometers may have too little ADC span; high-resistance potentiometers may saturate the ADC. Endpoint calibration cannot recover clipped measurements.
- Resistance readings are estimates, not a substitute for a calibrated multimeter.
- A single mechanical midpoint measurement suggests taper but does not prove the complete response curve.
- Sweep Analysis detects suspicious electrical behaviour. Without independent shaft-angle measurement, it cannot reliably distinguish all contact faults from irregular hand motion. A good result does not guarantee a fault-free potentiometer.

## Build

From the application repository, with uFBT installed:

```sh
ufbt
ufbt launch
```

The shared drawing helpers follow the [Enlighten Tech Flipper Zero UI standard](https://github.com/gbhobbytech/enlighten-ui/tree/master/flipper-zero), derived from A/C Master. See ENTECH_UI_LICENSE for the shared library's licence notice.
