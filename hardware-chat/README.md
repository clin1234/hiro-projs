# Cortex hardware chat

Use a MechSoul / HIRO with a Raspberry Pi Pico 2 W. The Pico hosts the control panel and talks to an OpenAI-compatible Chat Completions endpoint. The same page on GitHub Pages can connect over Web Bluetooth.

## Prepare one board

Use Python 3.10 or newer, OpenSSL 3 on your PATH and the Python `cryptography` package. Run these commands in `hardware-chat`.

```sh
python3 -m pip install cryptography
python3 prepare.py
```

The first run creates a private `.device` directory with the board identity, hotspot credentials, pairing code and local certificate authority. Keep it private and use a separate copy of this directory for each physical board. Run the script again after editing the HTML. It rebuilds the embedded page and preserves the identity. Use `python3 prepare.py --ca /path/to/provider-ca.pem` to include a private provider CA alongside the system roots.

The generated headers are local build inputs. Keep them and compiled firmware private because they contain device credentials. The settings record resides on the Pico’s flash and is readable to someone with direct flash access.

## Build and upload

Install [Arduino-Pico 6.4.0](https://github.com/earlephilhower/arduino-pico/releases/tag/6.4.0) and these libraries. Use the core’s bundled Servo implementation.

| Library | Build tested with |
| --- | --- |
| ArduinoHttpClient | 0.6.2 |
| ArduinoJson | 7.4.3 |
| [HIRO](https://github.com/TakamoriRobot/HIRO/archive/cb31b596453a7a2838a5e3a7da23a02fc2a27c5a.zip) | 1.0.2 |
| [HIRO Real Time](https://github.com/TakamoriRobot/HIRO_RealTime/archive/08f639042c2c7f6879698f29f8c343f49aa5d44f.zip) | 1.0.0 |

Open [hardware_chat.ino](hardware_chat/hardware_chat.ino) in Arduino IDE. Select **Raspberry Pi Pico 2 W**, **IPv4 + Bluetooth**, **FreeRTOS SMP**, and **4 MB with 256 KB FS**. Upload using the board’s USB connection. The equivalent Arduino CLI build from this directory is

```sh
arduino-cli compile --fqbn rp2040:rp2040:rpipico2w:ipbtstack=ipv4btcble,os=freertos,flash=4194304_262144 hardware_chat
```

Use the GPIO map in [the plan](PLAN.md). Before powering the board, check that Echo on GP22 is compatible with 3.3 V logic. Startup emits ultrasonic trigger pulses and tests the IMU. The sketch initializes an erased filesystem on first boot. An unreadable filesystem stays intact for recovery. Keep the same flash partition layout across uploads.

## Connect and configure

1. Open the local `.device/identity.json` to find the hotspot name, password, hostname and 32-character pairing code.
2. For Wi-Fi, trust the public `.device/ca.crt` from your own build on the client device. Join the hotspot and open [the setup address](https://192.168.42.1/). With a router, use `https://<name>.local/` where `<name>` comes from the identity file. The hotspot switches to `192.168.43.1` if the router uses the setup subnet. USB serial reports the actual addresses.
3. Alternatively, open the [project page](index.html) over HTTPS in a Web Bluetooth browser. Choose **Connect → Bluetooth** and select **Cortex**. Both transports use the pairing code to authenticate and encrypt application messages. Re-enter it when opening a new page.
4. In **Settings → Wi-Fi**, save an existing 2.4 GHz SSID and password. A successful network change restarts the board. Reconnect after it restarts. **Hotspot** controls the separate AP credentials and lets you select the station, hotspot or both.
5. In **Settings → Model**, enter the endpoint URL, optional key and model ID. A bare origin uses `/v1/chat/completions`. A base ending in `/v1` gets `/chat/completions` appended. Full paths are preserved. Use HTTPS for keyed providers. A keyless local server can use HTTP, including a laptop connected directly to the hotspot. Disable tools for a text-only endpoint.

## Check the robot

Open **Hardware** before asking for movement. Check each LED and button, use a known target for the range test and enable AD0 switching only when GP15 can drive that pin. Support the robot and enter each joint’s calibrated minimum, neutral and maximum in degrees. A check commands neutral, a 3° offset and a return to neutral. Confirm the actual joint movement. Checks expire and reset on reboot.

Gaits require all eight joints to pass. The current preset uses 55–72° for the right legs, 108–125° for the left legs and 80–100° for the shoulders. Only use this preset if those positions fit the mechanism. Each command runs one cycle. Stop detaches the servo outputs, which releases holding torque. The browser waits for both hardware and network shutdown before restoring Send.

The controller accepts one active turn across Wi-Fi and BLE. It retains up to three previous exchanges in RAM. The 30-second processing budget pauses during model waits and tool calls. Tool execution is limited to one call per model reply and four calls per turn. A browser heartbeat timeout cancels an active turn after 15 seconds without contact.

See the [acceptance checks](PLAN.md#acceptance-checks) for physical bring-up and fault injection.
