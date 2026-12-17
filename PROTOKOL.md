# TrailEye protokolü (ESP32 ↔ site)

Sunucu laptopta çalışır, ESP32 ve laptop aynı Wi-Fi'da (ya da telefon hotspot'unda).
Temel adres: `http://<laptop-IP>:8000`. Sunucu açılışta kendi LAN IP'lerini yazar; ESP32'nin `config.h` dosyasına bu IP girilir.

## Kimlik

ESP32'nin yazdığı her istekte başlık: `X-TrailEye-Key: <anahtar>`. Varsayılan anahtar `traileye-demo-key`.
Sunucuda `TRAILEYE_KEY` ortam değişkeniyle, ESP32'de `config.h` ile değişir. Yanlış/eksik anahtar → `401`.

## Olay kimliği

`id = <device>-<seq 6 hane>`, örnek `TrailEye-01-000123`. Sunucu kabul ettiği id'yi şu desenle doğrular:
`^[A-Za-z0-9_]{1,32}(-[A-Za-z0-9_]{1,32})*-\d{6}$` (dosya yolu güvenliği için; uymayan → `400`).

## Uçlar

### 1. `POST /api/events` (ESP32, anahtar gerekir)
`Content-Type: application/json`, en fazla 8 KB. Gövde (birimler alan adında):

```json
{
  "device": "TrailEye-01",
  "seq": 123,
  "captured_at": 1765900000,
  "age_s": 4,
  "night": true,
  "flash": true,
  "lux": 3.2,
  "temp_c": 18.4,
  "pressure_hpa": 1012.6,
  "distance_mm": 1240,
  "background_mm": 8190,
  "trigger": "pir+lidar",
  "battery_v": 3.92,
  "photos": 3,
  "frame_w": 1600,
  "frame_h": 1200,
  "fw": "0.1.0"
}
```

- `captured_at`: Unix saniye, UTC. Saat bilinmiyorsa `0`; sunucu o zaman `received_at - age_s` kullanır ve `time_approx: true` işaretler.
- `distance_mm`: çekim anında VL53L0X 5 ölçümün medyanı; geçersizse `-1`.
- `background_mm`: öğrenilmiş boş sahne mesafesi; menzil dışı `8190`, yoksa `-1`.
- `trigger`: `"pir+lidar"` ya da `"pir-only"` (LiDAR çalışmıyorsa yedek yol).
- Zorunlu alanlar: `device`, `seq`, `captured_at`, `photos`. Diğerleri yoksa `null` sayılır.

Yanıt `200 {"id":"TrailEye-01-000123"}`. Aynı `device`+`seq` tekrar gelirse aynı id ile yine `200` (SD'deki birikmiş kayıtlar yeniden gönderilebilir, kopya oluşmaz; meta güncellenir).

### 2. `POST /api/events/{id}/photos/{n}` (ESP32, anahtar gerekir)
`n` 1, 2 ya da 3. `Content-Type: image/jpeg`, ham gövde, `Content-Length` zorunlu, en fazla 2 MB, `FF D8` ile başlamalı.
Yanıt `200 {"ok":true}`. Olay yoksa `404`. Aynı fotoğraf tekrar gelirse üzerine yazılır.

### 3. `GET /api/events`
`{"events":[...]}`, en yeni en üstte. Her olay: meta alanları + `id`, `received_at`, `time` (geçerli Unix saniye), `time_approx`,
`photos` (gelmiş olanların adresleri, örn. `["/photos/TrailEye-01-000123/1.jpg", ...]`), `analysis` (yoksa `null`).

### 4. `GET /api/events/{id}` → tek olay, aynı biçim.

### 5. `GET /photos/{id}/{n}.jpg` → fotoğraf.

### 6. `GET /api/stream` (Server-Sent Events)
Olay oluşunca, fotoğraf gelince ya da analiz kaydedilince: `data: {"type":"event","id":"<id>"}\n\n`.
Her 15 sn'de bir `: ping` satırı. Tarayıcı mesajı alınca `GET /api/events/{id}` ile olayı yeniden çeker.

### 7. `POST /api/events/{id}/analysis` (tarayıcı, anahtar yok, en fazla 16 KB)

```json
{
  "label": "tabby, tabby cat",
  "species_tr": "Kedi",
  "breed_tr": "Tekir",
  "scientific": "Felis catus",
  "group": "Memeli",
  "confidence": 0.87,
  "photo": 2,
  "bbox": [412, 300, 520, 610],
  "size_cm": {"height": 32, "width": 27},
  "description": "Kısa Türkçe açıklama."
}
```

`bbox` = `[x, y, w, h]` piksel, fotoğrafın kendi çözünürlüğünde; bulunamazsa `null`. `size_cm` hesaplanamazsa `null`.

### 8. `DELETE /api/events/{id}` (tarayıcı, anahtar yok)
Olayın klasörünü (meta, fotoğraflar, analiz) siler → `{"ok": true}`. Olay yoksa 404, kimlik geçersizse 400.
Ardından akışa `data: {"type":"deleted","id":"<id>"}\n\n` gider; sayfa olayı listeden kaldırır.
ESP32 bu ucu kullanmaz; akışı dinleyen bir istemci `type` alanı `event` olmayan mesajları yok sayabilir.

## Boy hesabı (site tarafı)

`boy_cm = 2 × (distance_mm / 10) × tan(VFOV / 2) × (bbox_h / frame_h)`, genişlik aynı formülle HFOV ve `bbox_w / frame_w` ile.
VFOV/HFOV kamera ölçülerek kalibre edilir (README'de adımlar). Başlangıç değerleri OV3660 için yaklaşık HFOV 55°, VFOV 43°.

## SD kart düzeni (ESP32)

```
/events/000123/meta.json   (yukarıdaki gövde)
/events/000123/1.jpg 2.jpg 3.jpg
/events/000123/sent        (boş dosya: başarıyla gönderildi)
```
