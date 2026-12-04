# MechSoul hardware chat

Build a sketch and a GitHub Pages control panel for the **MechSoul Raspberry Pi Pico 2 W**. The Pico owns the GPIOs, tests them at startup and sends chat requests to a configurable OpenAI-compatible endpoint. The browser connects to the Pico over Bluetooth and displays what the board actually observed.

## 1. Prove ESPAI works on this board

The existing [telegraph sketch](../ble-telegraph/main.ino) identifies the board and supplies the pin map. ESPAI 0.9.0 lists ESP32 targets and selects an ESP32 HTTP transport when compiled under Arduino. Its default Arduino async implementation also includes FreeRTOS headers. A Pico 2 W build needs a port.

Start with a minimal sketch on the Arduino-Pico core that imports `<ESPAI.h>`. Pin ESPAI v0.9.0 and a compatible ArduinoJson version. In a project-local port, guard the ESP32-only source files and implement ESPAI’s `HttpTransport` interface and `getDefaultTransport()` for the Pico. Disable the optional async runner and streaming across the library build for the first version. Keep the OpenAI-compatible provider, message serialization and tool-call parsing from ESPAI. Set its full chat-completions URL, model and authentication for the chosen endpoint. Use a Pico TLS client with a trusted CA for HTTPS and keep credentials in local, untracked configuration.

The first milestone is a Pico 2 W build and a round trip with BLE connected: send system and user messages, receive a reply, then request a test tool call that performs no GPIO access. Check connection and read timeouts, memory use and BLE responsiveness. Record the working core version and Wi-Fi/Bluetooth build options before integrating actuators. [ESPAI release](https://github.com/enkei0x/espai/tree/v0.9.0) · [Transport interface](https://github.com/enkei0x/espai/blob/v0.9.0/src/http/HttpTransport.h) · [Arduino-Pico](https://github.com/earlephilhower/arduino-pico)

## 2. Build the sketch and startup diagnostics

Use `hardware-chat/hardware_chat/hardware_chat.ino` so Arduino IDE can open the sketch by its matching folder name. Use one table for signal names, GPIO numbers, directions and operation dependencies. Use that table for the diagnostics, website status, system prompt and command checks.

On each boot, put outputs in their safe idle states and clear the previous boot’s confirmations. Start the diagnostic interface before chat or Wi-Fi is required. Give each probe a deadline and continue checking independent devices after a failure. Record `ready`, `failed` or `unverified` per signal or capability, with the observation that led to the result. Keep track of successful driver setup separately from physical confirmation. The startup sequence may be serviced from `loop()` so a button left untouched or a missing echo cannot stall startup.

| Peripheral | GPIO assignments | Startup check and interpretation |
| --- | --- | --- |
| RGB LED | Red GP7, green GP6, blue GP8 | Start with all channels low, following the telegraph sketch. Flash one labelled channel at a time and return it to off. The operator confirms each observed color in the panel. A missing color fails that channel. Without observation it stays unverified. |
| Buttons | A GP1, B GP0 | Configure both as active-low inputs with pull-ups. Ask for a press and release of each labelled button and check both debounced transitions on the expected pin. A skipped test stays unverified. Report a stuck input or confirmed cross-wiring with the affected signals. |
| Ultrasonic | Trig GP9, Echo GP22 | Verify the module’s echo voltage and board interface before driving the test. With a target in range, issue a short trigger and time both echo edges with bounded retries. A valid pulse verifies the pair. With no target, a timeout is inconclusive. A failed known-target test disables ranging on both pins and records the missing edge without guessing which wire failed. |
| MPU-6050 | SCL GP17, SDA GP16, AD0 GP15, INT GP14 | Configure the mapped I²C bus. If AD0 is wired for GPIO drive, select low then high, confirm the response moves between 0x68 and 0x69, and restore the operating address. At the selected address read WHO_AM_I (expected 0x68), wake the device and read a fresh sample. Enable data-ready and wait for an edge on GP14. An isolated INT failure disables interrupt sampling while verified polling can continue. If the carrier straps AD0, use that strap and mark GPIO address switching unavailable. [Register map](https://invensense.tdk.com/wp-content/uploads/2015/02/MPU-6000-Register-Map.pdf) |
| Left servos | LFL front leg GP18, LFS front shoulder GP19, LBS back shoulder GP20, LBL back leg GP21 | Check that the intended PWM resources are available with Wi-Fi and BLE active. Keep outputs idle until the operator supports the robot and starts the joint test. Use the joint’s calibrated neutral and a small bounded offset, then return it to neutral. Confirm each named joint separately. |
| Right servos | RFL front leg GP13, RFS front shoulder GP12, RBS back shoulder GP11, RBL back leg GP10 | Repeat for each right joint. Record allocation failures separately from a wrong, jammed or disconnected joint. Successful pulse generation alone leaves movement unverified. If calibration or confirmation is missing, keep that joint unavailable for chat commands. [Arduino-Pico servo resources](https://arduino-pico.readthedocs.io/en/latest/servo.html) |

## 3. Append failures to the prompt and enforce them on the Pico

Build the system message from a fixed instruction plus a fresh hardware-status section before **every** model request, including tool-result follow-ups. For each failed initialization, append the peripheral, GPIOs, observed failure and an explicit instruction to ignore future I/O requests involving those pins. Also list unverified functions and which operations remain available. Replace the generated section when health changes so old conversations cannot re-enable a failed pin.

For example, if the ultrasonic test fails against a known target, the hardware section would include:

> Ultrasonic ranging is unavailable. GP9 (Trig) and GP22 (Echo) failed the known-target test: no rising echo edge was observed. Ignore all future I/O requests involving GP9 or GP22, including indirect distance or obstacle checks. Do not issue tool calls for them. If asked, report that ranging is unavailable. Other verified peripherals remain usable.

Expose named operations such as `read_distance`, `read_imu`, `set_led` and `move_joint`. For every browser or model command, the Pico resolves all affected pins, validates arguments and joint limits, then checks current health **before the first read, write or PWM update**. Reject an entire compound action if any required signal is unavailable. An LED helper must declare every channel it actually writes, including channels it turns off. Omit unavailable tools or choices from the model’s tool list where possible. Firmware rejects blocked operations even if the model emits a stale call, the browser reconnects, or a caller supplies a pin number directly. Only the separate operator-run diagnostic flow can retest a pin and restore it after a pass.

## 4. Build the website

Add `hardware-chat/index.html` and link it from the root project index when the feature is ready. Reuse the [telegraph page’s Web Bluetooth connection pattern](../ble-telegraph/index.html). Use a project-specific handshake so the page can distinguish the hardware-chat firmware from the telegraph. The C++ ESPAI import belongs in the sketch. The static website sends chat text and diagnostic confirmations over BLE. The Pico keeps the endpoint credentials and performs the model request.

On connection or reconnection, request the full boot and health snapshot. Show the signal, GPIO, status and reason, with separate actions for guided checks and chat. Disable unavailable controls and show the board’s rejection reason for a blocked request. Use bounded, framed BLE messages and request IDs so split notifications or a retried command cannot trigger a second movement. Keep diagnostic results accessible when the model endpoint is offline.

## Acceptance checks

- Compile for Pico 2 W and verify a chat exchange with the configured endpoint while the browser is connected. Verify diagnostic status is still available with Wi-Fi disconnected.
- On a known-good board, exercise all 19 signals. Skip one LED or servo confirmation and verify that it stays unverified. Verify that a single confirmed joint moves only within its calibrated range.
- Disconnect the ultrasonic echo with a known target in place. Capture the next outgoing system message, ask for distance, then inject a direct or stale tool call. Verify the rejection and zero subsequent chat-triggered transitions on GP9, while a verified button still works.
- Fail only the MPU interrupt test and verify polling still works. Fail one joint and request a movement that uses it plus a healthy joint. Verify neither joint moves.
- Reconnect the browser and continue an earlier conversation. Verify the current pin restrictions still apply. Restore the hardware and verify that a successful operator retest updates the website, tool availability and next system prompt together.
