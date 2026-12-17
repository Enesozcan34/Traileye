// TrailEye settings: everything you may need to change or calibrate.
#pragma once

// ---- Wi-Fi and server ----
#define WIFI_SSID "Enes\xE2\x80\x99s Apple"  // "Enes’s Apple" with the iPhone's curly apostrophe (UTF-8); a straight ' will not match
#define WIFI_PASS "hotspot-sifresi"            // hotspot password
#define SERVER_IP "172.20.10.6"              // laptop IP: use the one server.py prints at start-up
#define SERVER_PORT 8000                     // server port
#define TRAILEYE_KEY "traileye-demo-key"     // must equal TRAILEYE_KEY on the server
#define DEVICE_NAME "TrailEye-01"            // part of every event id: letters, digits, _ and - only
#define WIFI_TIMEOUT_MS 10000                // give up connecting after this
#define NTP_SERVER "pool.ntp.org"            // needs internet through the hotspot
#define NTP_TIMEOUT_MS 3000                  // max wait for the clock after Wi-Fi is up
#define HTTP_TIMEOUT_MS 10000                // per request
#define MAX_UPLOADS_PER_WAKE 10              // events sent per wake; the rest wait for the next one

// ---- Camera pins: Freenove ESP32-S3 WROOM CAM / ESP32S3_EYE map, check against your board's silkscreen ----
#define CAM_PWDN -1
#define CAM_RESET -1
#define CAM_XCLK 15
#define CAM_SIOD 4
#define CAM_SIOC 5
#define CAM_Y2 11
#define CAM_Y3 9
#define CAM_Y4 8
#define CAM_Y5 10
#define CAM_Y6 12
#define CAM_Y7 18
#define CAM_Y8 17
#define CAM_Y9 16
#define CAM_VSYNC 6
#define CAM_HREF 7
#define CAM_PCLK 13

// ---- microSD (SD_MMC 1-bit), check against your board's silkscreen ----
#define SD_CLK 39
#define SD_CMD 38
#define SD_D0 40

// ---- Other pins (breadboard wiring) ----
#define PIN_PIR 1           // HC-SR505 output; must be an RTC GPIO for ext0 wake
#define PIN_SDA 41          // I2C bus for VL53L0X, BH1750, BMP280, ADS1115
#define PIN_SCL 42
#define PIN_LIDAR_XSHUT 21  // HIGH = VL53L0X on
#define PIN_FLASH 14        // LED MOSFET gate, HIGH = on (100k pull-down keeps it off at reset)
#define PIN_T1 2            // scope probe: rises when the kept photo is taken

// ---- I2C addresses ----
#define BH1750_ADDR 0x23
#define BMP280_ADDR 0x77    // 0x76 if the module's SDO pin is tied to GND
#define ADS1115_ADDR 0x48

// ---- Detection ----
#define CONFIRM_WINDOW_MS 10000  // after wake, time allowed for the second detection
#define PIR_HOLD_MS 200          // PIR must stay HIGH this long
#define LIDAR_DELTA_MM 150       // LiDAR median must differ from background by this much
#define LIDAR_MAX_MM 2000        // readings above this count as out of range (8190)
#define LIDAR_MAX_ERRORS 3       // consecutive LiDAR timeouts before falling back to PIR-only
#define I2C_TRIES 3              // attempts per sensor start (bus errors come and go on the breadboard)
#define DEMO_RESET_CAPTURE 0     // 1: RST / power-on also takes and sends 3 photos (demo without the PIR); 0: PIR only
#define LIDAR_BUDGET_US 33000    // VL53L0X timing budget per reading
#define NIGHT_LUX 10             // below this: night (flash on)
#define DAY_LUX 30               // above this: day; in between the last state is kept
#define PIR_LOW_WAIT_MS 20000    // before sleeping, wait at most this for the PIR to drop: one burst per detection (HC-SR505 holds ~8 s)

// ---- Camera and flash ----
#define CAM_FRAME_SIZE FRAMESIZE_UXGA  // 1600x1200
#define CAM_JPEG_QUALITY 12            // 0-63, lower = better and bigger
#define CAM_VFLIP 0                    // VFLIP + HMIRROR both toggled = 180° turn (photos came out upside down with 1/0)
#define CAM_HMIRROR 1                  // toggle only this one if photos come out mirrored
#define CAM_WARMUP_MS 200              // min time from camera init to the first kept frame (auto exposure settles); adds to T1 if raised
#define BURST_GAP_MS 250               // time between the 3 photos
#define FLASH_LEAD_MS 150              // late burst only: flash on this long before frames are read (the wake burst lights it before the camera starts)
#define FLASH_DISCARD_FRAMES 2         // frames dropped after flash on so exposure adapts to it
#define FLASH_MAX_MS 2000              // hard cap: flash is forced off after this

// ---- Battery ----
#define BATTERY_DIVIDER 2.0f  // 2 x 100k divider on ADS1115 A0
