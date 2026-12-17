# TrailEye sitesi

Laptopta çalışan küçük sunucu: ESP32 fotokapanın gönderdiği olayları (3 fotoğraf + künye) alır ve sayfada canlı gösterir.
Sözleşme: `../PROTOKOL.md`. Gerekenler: Python 3.12+ (yalnız standart kütüphane). Kurulacak paket yok.

## Başlatma

- `baslat.bat` dosyasına çift tıklayın. Sunucu açılır, 2 sn sonra tarayıcıda http://localhost:8000 açılır.
  Elle başlatmak için: `python server.py` (başka port için `python server.py 8080`).
- Pencerede laptopun ağ adresleri yazar. iPhone hotspot'a bağlıysanız `172.20.10.x` adresi ayrıca gösterilir:
  `>>> ESP32 config.h SERVER_IP için: 172.20.10.x`. Bu adresi ESP32'nin `config.h` dosyasına yazın.
- Telefondan izlemek için aynı ağda `http://<o adres>:8000` açın.
- Anahtar varsayılan olarak `traileye-demo-key`. Değiştirmek için sunucudan önce `set TRAILEYE_KEY=yeni-anahtar` yazın;
  ESP32'nin `config.h` dosyasına da aynısını yazın.
- Durdurmak için pencerede Ctrl+C.

## Windows güvenlik duvarı

ESP32 ve telefon, laptopun 8000 numaralı portuna dışarıdan bağlanır, bu yüzden Windows'un buna izin vermesi gerekir.

1. İlk çalıştırmada Windows "Python'a izin verilsin mi?" diye sorarsa **Özel ağlar** kutusunu işaretleyip **İzin ver** deyin.
2. Ağ profili **Özel** olmalı: Ayarlar > Ağ ve İnternet > Wi-Fi > bağlı ağ > Ağ profili türü: **Özel**.
   Windows iPhone hotspot'unu çoğu zaman **Ortak** sayar. O zaman izin işe yaramaz.
3. Soru çıkmadıysa ya da ESP32 yine bağlanamıyorsa, PowerShell'i **yönetici olarak** açıp şunu çalıştırın:
   `New-NetFirewallRule -DisplayName "TrailEye 8000" -Direction Inbound -Protocol TCP -LocalPort 8000 -Action Allow -Profile Private`
4. Deneme: telefondan `http://<laptop IP>:8000` açılıyorsa ESP32 de ulaşır.

## Demo olay (donanım olmadan)

`demo_gonder.py` ESP32 ile aynı şeyi yapar: önce künyeyi, sonra 1-3 JPEG'i anahtarla gönderir. Sensör değerleri sahtedir.
Sunucu açıkken ikinci bir pencerede:

```
python demo_gonder.py ornek\kedi.jpg
python demo_gonder.py ornek\kirpi.jpg --gece
python demo_gonder.py ornek\tilki.jpg ornek\kedi.jpg ornek\kirpi.jpg
```

Başka bir bilgisayardaki sunucuya göndermek için `--sunucu http://172.20.10.6:8000` ekleyin. `ornek\` klasöründeki
fotoğraflar CC0 lisanslıdır (kaynaklar `ornek\KAYNAK.txt` içinde).

Sayfa açıkken yeni olay 1-2 sn içinde en üstte belirir. Tür ve boy analizini tarayıcı yapar (TensorFlow.js: MobileNet + COCO-SSD).
Modeller ilk analizde internetten iner (~20 MB). İnternet yoksa sayfa yine çalışır, yalnız analiz yapılamaz; sayfa
1 dk sonra yeniden dener. Sonuç sunucuya bir kez kaydedilir ve açık olan tüm sayfalara gider.

## Veriler

`data\events\<olay-id>\` klasöründe `meta.json` (künye), `1.jpg`-`3.jpg` ve `analysis.json` durur. Bir olayın analizini
yeniden yaptırmak için `analysis.json` dosyasını silip sayfayı yenileyin. Her şeyi silmek için sunucu kapalıyken `data` klasörünü silin.

## Kamera görüş açısı (FOV) kalibrasyonu

Boy hesabı: `boy_cm = 2 × (mesafe_cm) × tan(VFOV / 2) × (kutu_yüksekliği_px / fotoğraf_yüksekliği_px)`.
Genişlik de aynı formülle HFOV ve piksel genişlikleriyle hesaplanır. Başlangıç değerleri OV3660 için tahmindir (HFOV 55°, VFOV 43°).
Doğru boy için açıları kendi kameranızda ölçün:

1. Boyu bilinen dik bir cismi (ör. H = 50 cm'lik bir kutu) kameranın tam karşısına, **görüntünün ortasına** koyun.
   LiDAR orta noktayı ölçer, bu yüzden cisim ortada durmalı.
2. ESP32 ile bir olay çekin. Kartta görünen **Mesafe** değeri d olur (ör. 1,24 m = 124 cm).
3. Fotoğrafı açın (ör. Paint), cismin üst ve alt kenarının y koordinatlarını okuyun. Farkları kutu yüksekliği `bbox_h` olur
   (piksel cinsinden). `frame_h` fotoğrafın yüksekliğidir (ör. 1200).
4. `VFOV = 2 · atan(H · frame_h / (2 · d · bbox_h))`. H ile d aynı birimde olmalı (cm).
   Örnek: H = 50, d = 124, frame_h = 1200, bbox_h = 610 → 2 · atan(60000 / 151280) = 2 · 21,6° ≈ **43,3°**.
5. Aynısını genişlikle yapın: `HFOV = 2 · atan(W · frame_w / (2 · d · bbox_w))`.
6. Değerleri **`static\hesap.js` dosyasının başındaki `HFOV_DEG` ve `VFOV_DEG`** satırlarına yazın. Sayfayı Ctrl+F5 ile yenileyin.
   Eski olaylar kendiliğinden yeniden hesaplanmaz. Bunun için `analysis.json` dosyasını silin.

## Testler

```
python test\test_server.py      (sunucu uçları; geçici klasör kullanır, ~20 sn)
node test\hesap.test.mjs        (tür eşleme, boy formülü, Türkçe biçimleme)
```
