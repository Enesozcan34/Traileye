# TrailEye: wildlife camera trap with PIR–LiDAR fusion

EEE 309 Software–Hardware Integration Project, Fall 2026.
Team: İrem Nur Karahan, Enes Özcan, Arda Bülbül.

TrailEye is a camera trap built on an ESP32-S3. A PIR sensor wakes the board from deep sleep, a VL53L0X laser
range sensor checks whether something really moved in front of the camera, and the board takes three photos, with a
white LED flash at night. Each event is saved to microSD and then uploaded over Wi-Fi to a small web server on a
laptop. The web page shows new events live, with the sensor readings and a species and size estimate made in the browser.

```mermaid
flowchart LR
  PIR[PIR motion] -->|deep-sleep wake| ESP[ESP32-S3]
  ESP --> CAM[OV3660: 3 photos<br/>LED flash at night]
  ESP --> LID[VL53L0X distance<br/>vs. learned background]
  CAM --> SD[(microSD queue)]
  SD -->|Wi-Fi, HTTP| SRV[Laptop server<br/>Python standard library]
  SRV -->|Server-Sent Events| WEB[Browser page<br/>species + size estimate]
```

## How one detection works

1. The PIR output (GPIO1, an RTC pin) wakes the ESP32-S3 from deep sleep.
2. The BH1750 light sensor is read in about 24 ms. Below 10 lx it is night and the flash turns on before the camera
   starts, so the exposure settles under the flash. Above 30 lx it is day; in between, the last state is kept.
3. The OV3660 takes a burst of 3 JPEG photos at 1600×1200. On the bench the first photo is taken about 0.65 s after
   the program starts. The LiDAR measures distance between the frames.
4. If the PIR stayed HIGH for at least 200 ms and the median LiDAR distance differs from the empty-scene background by
   at least 15 cm, the event is marked `pir+lidar`; otherwise it is marked `pir-only`. Both are kept, so the share of
   unconfirmed (possibly empty) captures can be measured on the site.
5. Temperature and air pressure (BMP280) and the battery voltage (ADS1115) are added. The event is written to microSD
   first; only then does the board join Wi-Fi and upload every unsent event, oldest first (at most 10 per wake).
   If the network is down nothing is lost: the events wait on the card for the next wake.
6. The board waits for the PIR output to drop (one burst per detection) and goes back to deep sleep.

On the laptop, `site/server.py` accepts the event and its photos (requests carry a shared key), stores them under
`site/data/events/`, and notifies every open page. The page runs TensorFlow.js in the browser: MobileNet guesses the
species and COCO-SSD finds the animal's bounding box. The size is computed from the LiDAR distance, the camera's field
of view and the box size in pixels. The result is saved back to the server once and shown on the event card next to
the photos, time, day/night state, temperature, pressure, distance, trigger type and battery voltage.

## Hardware

| Part | Role | Connection |
|---|---|---|
| ESP32-S3-WROOM-1 N16R8 CAM board | Controller, 16 MB flash, 8 MB PSRAM | |
| OV3660 camera | Photos | Board camera pins |
| microSD (onboard slot) | Event queue | SD_MMC 1-bit: CLK 39, CMD 38, D0 40 |
| HC-SR505 PIR | Motion trigger, deep-sleep wake (ext0) | GPIO1 |
| VL53L0X time-of-flight sensor | Distance confirmation, size estimate | I²C 0x29, XSHUT GPIO21 |
| BH1750 | Day/night decision | I²C 0x23 |
| BMP280 | Temperature, pressure | I²C 0x77 |
| ADS1115 ADC | Battery voltage (2 × 100 kΩ divider on A0) | I²C 0x48 |
| White LEDs + AOD4184 MOSFET module | Night flash | GPIO14 (100 kΩ pull-down keeps it off at reset) |
| Test point | Goes HIGH when the kept photo is taken (scope probe for T1) | GPIO2 |

The I²C bus uses SDA GPIO41 and SCL GPIO42. All pins and thresholds are set in
`firmware/TrailEye/config.example.h`. Compared with the progress report, the PIR is an HC-SR505 and the
environment sensor is a BMP280 without humidity.

## Repository layout

```
firmware/
  TrailEye/TrailEye.ino       firmware (Arduino-ESP32, C++)
  TrailEye/config.example.h   settings template: copy to config.h
  TrailEye/bootloader.bin     patched bootloader for this board's flash chip
  bootloader_yama.py          builds bootloader.bin
site/
  server.py                   HTTP + Server-Sent Events server (Python standard library only)
  static/                     web page (HTML, CSS, JavaScript, TensorFlow.js)
  demo_gonder.py              sends a test event without the hardware
  ornek/                      CC0 sample animal photos
  test/                       server and size-calculation tests
PROTOKOL.md                   ESP32 ↔ server API contract
```

## Running it

### Web server (laptop)

Needs Python 3.12 or newer; there are no packages to install.

```
cd site
python server.py
```

Open http://localhost:8000. At start-up the server prints the laptop's network addresses; the ESP32 needs that address
in `SERVER_IP`. Windows must allow inbound TCP port 8000 on private networks (steps in `site/README.md`).

To see the page work without the camera trap, send a sample event from a second terminal:

```
python demo_gonder.py ornek/kedi.jpg
python demo_gonder.py ornek/kirpi.jpg --gece
```

The species models download from a CDN (about 20 MB) on the first analysis. Without internet access the page still
works, but no species or size estimate is made.

### Firmware (ESP32-S3)

1. Install the Arduino IDE or `arduino-cli`, the esp32 core 3.x by Espressif (tested with 3.3.13), and the libraries
   VL53L0X (Pololu), BH1750 (Christopher Laws), Adafruit BMP280 Library and Adafruit ADS1X15.
2. Copy `firmware/TrailEye/config.example.h` to `config.h` in the same folder and fill in `WIFI_SSID`, `WIFI_PASS`
   and `SERVER_IP`. `TRAILEYE_KEY` must match the server's key (default `traileye-demo-key`).
   `config.h` is ignored by git, so the Wi-Fi password never ends up in the repository.
3. Board settings: ESP32S3 Dev Module, Flash Size 16MB, Partition Scheme "16M Flash (3MB APP/9.9MB FATFS)",
   PSRAM "OPI PSRAM", USB CDC On Boot "Disabled", Core Debug Level "None". With `arduino-cli`:

   ```
   arduino-cli compile --fqbn "esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=default" firmware/TrailEye
   arduino-cli upload -p COM3 --fqbn "esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=default" firmware/TrailEye
   ```

4. Keep the LiDAR's view clear when you power the board on or press RST: it learns the empty-scene distance then.
   The serial monitor (115200 baud) should list the I²C devices `0x23 0x29 0x48 0x77`.

With an iPhone hotspot, turn on "Maximize Compatibility" so the network is on 2.4 GHz, which the ESP32 needs.

### Tests

```
cd site
python test/test_server.py
node test/hesap.test.mjs
```

## Problems solved during bring-up

- **Boot loop ("XMC flash startup fail").** This board's flash chip (XMC, ID 0x207018) is rejected by every
  ESP-IDF bootloader since 4.4.2. `bootloader_yama.py` replaces the single branch after that check in the 3.3.13
  bootloader with a no-op; Arduino uploads `TrailEye/bootloader.bin` from the sketch folder automatically.
- **VL53L0X dropping requests.** After about 10 ms of silence on the I²C bus, the first transfer to the sensor
  fails. The firmware does a throwaway read before each measurement that follows a pause and retries each sensor
  start 3 times. This is also why Core Debug Level must stay at None: each log line adds such a pause.
- **Photos showing what woke the board.** The flash turns on before the camera starts and the LiDAR is sampled
  between frames, so the confirmation and the photos describe the same moment.
- **SD card not mounting.** The current event is then sent straight from PSRAM instead of being lost.

## Status and known limitations

- Tested end to end on the bench: PIR wake → 3 photos → microSD → Wi-Fi upload → live page.
- Target T1 (PIR edge to exposure ≤ 700 ms) still needs a scope measurement between GPIO1 and GPIO2.
- The LiDAR beam (about 25°) is much narrower than the PIR's field of view, so many events are `pir-only`. Point the
  LiDAR at the centre of the camera view.
- On the breadboard the battery and boost-converter path could not hold 5 V under camera and Wi-Fi load, so the
  demo ran from USB-C power.
- The breadboard I²C bus has intermittent errors; sensors are retried, and the firmware falls back to `pir-only`
  if the LiDAR keeps failing.
- The camera field-of-view values used for the size estimate (55° × 43°) are estimates; `site/README.md`
  explains how to calibrate them.

Detailed firmware setup and troubleshooting: `firmware/README.md`. The website notes (`site/README.md`) and the
API contract (`PROTOKOL.md`) are in Turkish.
