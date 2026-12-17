# TrailEye firmware (ESP32-S3)

`TrailEye/TrailEye.ino` + `TrailEye/config.h`. The rules for talking to the website are in `../PROTOKOL.md` (Turkish).

Summary: deep sleep → the PIR wakes the board → 3 photos (with flash at night) while the LiDAR measures → if the PIR
stayed HIGH for ≥ 200 ms **and** the LiDAR median differs from the background by ≥ 150 mm the event is `pir+lidar`,
otherwise `pir-only` → save to microSD → upload unsent events over Wi-Fi → sleep once the PIR drops.

## 1. Arduino IDE setup

- **File → Preferences → Additional boards manager URLs:** `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
- **Boards Manager:** "esp32 by Espressif Systems", version **3.x** (tested with 3.3.13; not 4.x).
- **Library Manager** (search for the exact names):
  - `VL53L0X` (Pololu)
  - `BH1750` (Christopher Laws)
  - `Adafruit BMP280 Library` (if it asks about dependencies, choose "Install all": Adafruit Unified Sensor, Adafruit BusIO)
  - `Adafruit ADS1X15`
- **Tools menu:**
  - Board: **ESP32S3 Dev Module**
  - USB CDC On Boot: **Disabled** (connect the USB-C port labelled **COM**, the CH343 chip; the serial monitor is on this port)
  - Flash Size: **16MB (128Mb)**
  - Partition Scheme: **16M Flash (3MB APP/9.9MB FATFS)**
  - PSRAM: **OPI PSRAM**
  - Core Debug Level: **None** (important, see the VL53L0X note below)
  - Leave everything else at the default.

## Known issue: this board does not boot ("XMC flash startup fail")

The board's flash chip is an older XMC series (esptool `flash-id`: manufacturer 0x20, device 0x7018). Since ESP-IDF
v4.4.2 the bootloader accepts only the C series of XMC chips (e.g. 0x204018); it treats 0x207018 as faulty and
restarts on every boot (serial output: `E (..) boot.esp32s3: failed when running XMC startup flow, reboot!`).
The problem is not in our code but in the bootloader that ships with the core (3.3.13 = IDF 5.5); the arduino-esp32
2.0.3 bootloader loops the same way.

**Fix (applied, the board boots):** `TrailEye/bootloader.bin` is the 3.3.13 bootloader with the single branch
instruction after the XMC check replaced by a NOP. When Arduino finds `bootloader.bin` in the sketch folder it uploads
that one; no other setting is needed. `python bootloader_yama.py` builds the file (it checks the bytes first; run it
again if the core version changes). The skipped "recovery" step is only meant for C-series chips. The message
`E (25) qio_mode: Failed to set QIE bit, not enabling QIO mode` at start-up is harmless: on this chip the bootloader
continues in DIO mode instead of QIO.

## 2. config.h

- After a fresh clone, first copy `TrailEye/config.example.h` to `TrailEye/config.h` (config.h is not committed
  because it holds the Wi-Fi password).
- `WIFI_PASS`: the iPhone hotspot password. `WIFI_SSID` is already "Enes’s Apple" (with the iPhone's curly
  apostrophe); if the name changes, write it the same way.
- On the iPhone, **Personal Hotspot → "Maximize Compatibility" must be on** (the ESP32 supports only 2.4 GHz).
  Keep that screen open while the board connects.
- `SERVER_IP`: the IP that `server.py` prints on the laptop at start-up (usually `172.20.10.x` on a hotspot). Port 8000.
- `TRAILEYE_KEY`: must match `TRAILEYE_KEY` on the server (if wrong, POST → 401).
- Thresholds and timings (lux, LiDAR difference, flash times) are in the same file, each with a comment.

## 3. Check on the board (do this first)

- **Camera pins** (`CAM_*`) follow the Freenove ESP32-S3 WROOM CAM / ESP32S3_EYE map. Compare them with the labels on
  your board. If the serial monitor shows `camera init failed`, these are the first suspects.
- **microSD pins** CLK 39, CMD 38, D0 40 (1-bit mode). `SD mount failed` → check the pins and that the card is
  formatted as **FAT32**.
- If photos come out upside down or mirrored, change `CAM_VFLIP` / `CAM_HMIRROR`.
- `BMP280 missing` → if the module's SDO pin is tied to GND, the address is 0x76 (`BMP280_ADDR`).
- On the first boot the serial monitor should show `I2C: 0x23 0x29 0x48 0x77` (BH1750, VL53L0X, ADS1115, BMP280).
  A missing address means that module's wiring.
- **Measured VL53L0X quirk:** after the I²C bus has been silent for ≥ ~10 ms, the *first* transfer to the VL53L0X
  fails (Wire status 4); the ones right after it work. So the firmware does a throwaway read before every LiDAR
  reading that follows a pause, and tries each sensor start 3 times. **"Core Debug Level" must stay at None:** with
  error logging on, every error line adds a new ~10 ms silence and the LiDAR stops answering altogether. Do not put
  `Serial.print` between LiDAR readings.
- The model id / status / time in a `VL53L0X try N failed (...)` line tell you what went wrong.
- The camera is turned 180°: `CAM_VFLIP 0`, `CAM_HMIRROR 1` (toggling both together turns the image 180°).
- Order: after waking, the light level is read quickly (~24 ms); at night the flash turns on before the camera, and
  the first photo is taken at ~0.6 s; the LiDAR is read between the photos. Every PIR wake is kept and sent:
  `pir+lidar` if the LiDAR confirms during the burst, otherwise `pir-only` (the site tells them apart, so the empty
  capture rate stays measurable). Each event prints a `timing ms from app start: ...` line on the serial monitor.
- The LiDAR beam is narrow (~25°): for a confirmation the object has to pass **in front of the LiDAR**, not just the
  PIR, at a distance ≥ 15 cm different from the background. The background is learned on every first boot (RST):
  keep the LiDAR's view clear when you press RST.

## 4. Step-by-step test with the serial monitor (115200 baud)

1. **First boot (cold boot):** upload, with the LiDAR's view **clear**. You should see `cold boot`,
   `lux ... -> day/night`, `background ... mm`. If nothing is within 2 m the background is `8190`, which is normal.
   Then `deep sleep`.
2. **Event:** wave a hand in front of the PIR and hold it in front of the LiDAR. Expected: `PIR wake` →
   `event pir+lidar: 3 photos, distance ... mm` → `saved /events/000001` → `Wi-Fi up` → `POST /api/events -> 200` →
   3 × `.../photos/n -> 200` → `uploaded 1 of 1`. The event should appear on the website.
3. **Unconfirmed wake:** trigger the PIR but keep the LiDAR's view clear → `not confirmed yet`, then
   `event pir-only: 3 photos ...`; the event shows up on the site as `pir-only`.
4. **Night:** cover the BH1750 (< 10 lx) → the flash fires, `night`. With light again (> 30 lx) it goes back to `day`.
5. **No network:** turn the hotspot off and trigger an event → `Wi-Fi failed ...`, but `saved` appears. Turn the
   hotspot on and trigger another event → the old one is sent too (oldest first, at most 10 per wake).
6. **Measuring T1:** scope CH1 = PIR output (GPIO1), CH2 = GPIO2. T1 is the time from the PIR rising edge to the
   GPIO2 rising edge (target ≤ 700 ms, by day). GPIO2 goes HIGH while the photo is taken; the real exposure is at
   most ~1 frame away from this edge.

Note: the serial monitor comes through the CH343 (COM) port, so the connection survives deep sleep and the lines
printed on wake-up are not lost. If the other USB-C port (native USB) is used, the port disappears on every sleep;
then select "USB CDC On Boot: Enabled".

From the command line with `arduino-cli`:
`arduino-cli compile --fqbn "esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=default" TrailEye`,
and to upload, the same command with `upload -p COM3` instead of `compile`.

## LiDAR background

- The background (empty-scene distance) is learned only **at first boot / RESET** (median of 5 readings) and is
  kept in RTC memory through deep sleep. So the LiDAR's view must be clear when you power on or press RST. If you
  move the camera somewhere else, press RST.
- The background is not updated on wakes; if the scene changes for good (grass, a branch, a box), press RST.
- Readings beyond 2 m or that cannot be measured count as 8190. If the LiDAR is missing or keeps failing, the system
  runs PIR-only (`trigger: "pir-only"`); if the LiDAR is missing at boot, it stays PIR-only until the next RESET.
- The LiDAR's field of view is narrow (~25°): align it with the centre of what the camera sees, otherwise an animal
  triggers the PIR but the LiDAR misses it and the event is saved as `pir-only`.
