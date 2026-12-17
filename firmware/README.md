# TrailEye firmware (ESP32-S3)

`TrailEye/TrailEye.ino` + `TrailEye/config.h`. Siteyle konuşma kuralları: `../PROTOKOL.md`.

Çalışma özeti: derin uyku → PIR uyandırır → 3 fotoğraf (gece flaşlı), LiDAR çekim boyunca ölçer → PIR ≥ 200 ms HIGH **ve** LiDAR medyanı arka plandan ≥ 150 mm farklıysa olay `pir+lidar`, değilse `pir-only` → microSD'ye kaydet → Wi-Fi ile gönderilmemiş olayları yükle → PIR düşünce uyku.

## 1. Arduino IDE kurulumu

- **File → Preferences → Additional boards manager URLs:** `https://espressif.github.io/arduino-esp32/package_esp32_index.json`
- **Boards Manager:** "esp32 by Espressif Systems", **3.x** sürümü (derleme 3.3.13 ile denendi; 4.x değil).
- **Library Manager** (tam adlarla ara):
  - `VL53L0X` (Pololu)
  - `BH1750` (Christopher Laws)
  - `Adafruit BMP280 Library` (bağımlılıkları sorarsa "Install all": Adafruit Unified Sensor, Adafruit BusIO)
  - `Adafruit ADS1X15`
- **Tools menüsü:**
  - Board: **ESP32S3 Dev Module**
  - USB CDC On Boot: **Disabled** (kartı **COM** yazan USB-C'den bağla, CH343 çipi; seri ekran bu portta)
  - Flash Size: **16MB (128Mb)**
  - Partition Scheme: **16M Flash (3MB APP/9.9MB FATFS)**
  - PSRAM: **OPI PSRAM**
  - Core Debug Level: **None** (önemli, aşağıdaki VL53L0X notuna bak)
  - Diğerleri varsayılan kalsın.

## Bilinen sorun: bu kart "XMC flash startup fail" ile açılmıyor

Kartın flaş çipi XMC'nin eski serisi (esptool `flash-id`: üretici 0x20, cihaz 0x7018). ESP-IDF v4.4.2'den beri önyükleyici XMC çiplerinden yalnız C serisini (örn. 0x204018) kabul ediyor; 0x207018'i "bozuk" sanıp her açılışta yeniden başlatıyor (seri ekranda `E (..) boot.esp32s3: failed when running XMC startup flow, reboot!`). Sorun bizim kodda değil, çekirdekle gelen önyükleyicide (3.3.13 = IDF 5.5); arduino-esp32 2.0.3'ün önyükleyicisi de aynı döngüye giriyor.

**Çözüm (uygulandı, kart açılıyor):** `TrailEye/bootloader.bin` = 3.3.13 önyükleyicisinde XMC kontrolünden sonraki tek dallanma komutu NOP yapılmış hali. Arduino, sketch klasöründe `bootloader.bin` görünce yüklemede onu kullanır; başka ayar gerekmez. Dosyayı `python bootloader_yama.py` üretir (önce baytları kontrol eder; çekirdek sürümü değişirse yeniden çalıştır). Atlanan "kurtarma" adımı yalnız C serisi çipler içindir. Açılışta görülen `E (25) qio_mode: Failed to set QIE bit, not enabling QIO mode` zararsız: bu çipte önyükleyici QIO yerine DIO ile devam eder.

## 2. config.h

- Repodan yeni indirdiysen önce `TrailEye/config.example.h` dosyasını `TrailEye/config.h` adıyla kopyala (config.h şifre içerdiği için git'e gönderilmez).
- `WIFI_PASS`: iPhone hotspot parolası. `WIFI_SSID` zaten "Enes’s Apple" (iPhone'un kıvrık kesme işareti ile); adı değişirse aynı biçimde yaz.
- iPhone'da **Kişisel Erişim Noktası → "Uyumluluğu En Üst Düzeye Çıkar" açık** olmalı (ESP32 yalnız 2.4 GHz). Bağlanırken o ekran açık kalsın.
- `SERVER_IP`: laptopta `server.py` açılışta yazdığı IP (hotspot'ta genelde `172.20.10.x`). Port 8000.
- `TRAILEYE_KEY`: sunucudaki `TRAILEYE_KEY` ile aynı olmalı (yanlışsa POST → 401).
- Eşik ve süreler (lüks, LiDAR farkı, flaş süreleri) aynı dosyada, her birinin yanında açıklaması var.

## 3. Kartta kontrol et (önce bunu yap)

- **Kamera pinleri** (`CAM_*`) Freenove ESP32-S3 WROOM CAM / ESP32S3_EYE haritası. Kartın üstündeki yazılarla karşılaştır. Seri ekranda `camera init failed` görürsen ilk şüpheli bunlar.
- **microSD pinleri** CLK 39, CMD 38, D0 40 (1-bit mod). `SD mount failed` → pinleri ve kartın **FAT32** biçimli olduğunu kontrol et.
- Fotoğraf ters ya da aynalı çıkarsa `CAM_VFLIP` / `CAM_HMIRROR` değiştir.
- `BMP280 missing` → modülün SDO bacağı GND'deyse adres 0x76'dır (`BMP280_ADDR`).
- İlk açılışta seri ekranda `I2C: 0x23 0x29 0x48 0x77` görünmeli (BH1750, VL53L0X, ADS1115, BMP280). Eksik adres = o modülün kablosu.
- **VL53L0X ölçülmüş tuhaflığı:** I²C hattı ≥ ~10 ms sessiz kalınca VL53L0X'e giden *ilk* işlem düşer (Wire status 4), hemen sonrakiler çalışır. Firmware bu yüzden duraklamadan sonraki her LiDAR okumasından önce bir boş okuma yapar ve sensör başlatmalarını 3 kez dener. **"Core Debug Level" None kalmalı:** hata kaydı açıkken her hata satırı ~10 ms'lik yeni bir sessizlik yaratır ve LiDAR hiç cevap vermez hale gelir. LiDAR okumaları arasına `Serial.print` koyma.
- `VL53L0X try N failed (...)` satırındaki model id / status / süre neyin bozulduğunu söyler.
- Kamera 180° döndürüldü: `CAM_VFLIP 0`, `CAM_HMIRROR 1` (ikisini birlikte değiştirmek 180° döndürür).
- Sıra: uyanınca ışık hızlı ölçülür (~24 ms), gece ise flaş kameradan önce yanar, ilk fotoğraf ~0,6 s'de çekilir; LiDAR fotoğraflar arasında ölçülür. Her PIR uyanması saklanır ve gönderilir: LiDAR çekim sırasında doğrularsa `pir+lidar`, doğrulamazsa `pir-only` (site ikisini ayırır, boş çekim oranı ölçülebilir kalır). Seri ekranda her olayda `timing ms from app start: ...` satırı vardır.
- LiDAR'ın ışını dar (~25°): doğrulama için nesne PIR'ın önünden değil, **LiDAR'ın önünden** ve arka plandan ≥ 15 cm farklı mesafeden geçmeli. Arka plan her ilk açılışta (RST) öğrenilir: RST'ye basarken LiDAR'ın önü boş olsun.

## 4. Seri ekranla adım adım test (115200 baud)

1. **İlk açılış (cold boot):** Yükle, LiDAR'ın önü **boş** olsun. Görmen gereken: `cold boot`, `lux ... -> day/night`, `background ... mm`. 2 m içinde bir şey yoksa arka plan `8190` olur, bu normal. Sonra `deep sleep`.
2. **Olay:** PIR'ın önünde el salla, eli LiDAR'ın önünde tut. Beklenen: `PIR wake` → `event pir+lidar: 3 photos, distance ... mm` → `saved /events/000001` → `Wi-Fi up` → `POST /api/events -> 200` → 3 kez `.../photos/n -> 200` → `uploaded 1 of 1`. Site sayfasında olay görünmeli.
3. **Onaysız uyanma:** PIR tetiklensin ama LiDAR'ın önüne bir şey koyma → `not confirmed yet`, sonra `event pir-only: 3 photos ...`; olay sitede `pir-only` olarak görünür.
4. **Gece:** BH1750'nin üstünü kapat (< 10 lx) → flaş yanar, `night`. Aydınlatınca (> 30 lx) tekrar `day`.
5. **Ağ yokken:** Hotspot'u kapat, olay üret → `Wi-Fi failed ...` ama `saved` görünür. Hotspot'u aç, bir olay daha üret → eski olay da gönderilir (en eski önce, uyanma başına en fazla 10).
6. **T1 ölçümü:** Osiloskop CH1 = PIR çıkışı (GPIO1), CH2 = GPIO2. PIR yükselen kenarı → GPIO2 yükselen kenarı arası T1 (hedef ≤ 700 ms, gündüz). GPIO2 fotoğraf alınırken HIGH olur; gerçek pozlama bu kenardan en fazla ~1 kare uzaktadır.

Not: Seri ekran CH343 (COM) portundan geldiği için derin uykuda bağlantı kopmaz, uyanıştaki satırlar kaybolmaz. Diğer USB-C girişi (doğrudan USB) kullanılırsa her uykuda port kaybolur; o zaman "USB CDC On Boot: Enabled" seçilmeli.

Komut satırından (arduino-cli kurulu: `C:\Users\ENES\tools\arduino-cli`):
`arduino-cli compile --fqbn "esp32:esp32:esp32s3:PSRAM=opi,FlashSize=16M,PartitionScheme=app3M_fat9M_16MB,CDCOnBoot=default" TrailEye` ve yüklemek için aynı komutta `compile` yerine `upload -p COM3`.

## LiDAR arka planı

- Arka plan (boş sahne mesafesi) yalnız **ilk açılışta / RESET'te** öğrenilir (5 ölçümün medyanı) ve derin uyku boyunca RTC belleğinde kalır. Bu yüzden açarken ya da RST'ye basarken LiDAR'ın önü boş olmalı. Kamerayı başka yere taşıdıysan RST'ye bas.
- Uyanmalarda arka plan güncellenmez; sahne kalıcı olarak değiştiyse (ot, dal, kutu) RST'ye bas.
- 2 m'den uzak ya da ölçülemeyen okuma 8190 sayılır. LiDAR yoksa veya sürekli hata verirse sistem PIR-only çalışır (`trigger: "pir-only"`); açılışta LiDAR yoksa bir sonraki RESET'e kadar PIR-only kalır.
- LiDAR'ın görüş açısı dar (~25°): kameranın baktığı yerin ortasına hizala, yoksa hayvan PIR'ı tetikler ama LiDAR görmez ve olay `pir-only` kaydedilir.
