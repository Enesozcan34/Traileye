"""Sends a demo event instead of the ESP32: first the record (meta JSON), then 1-3 JPEGs, as in PROTOKOL.md.

Usage: python demo_gonder.py foto1.jpg [foto2.jpg foto3.jpg] [--gece] [--sunucu http://localhost:8000]
"""
import argparse
import json
import os
import random
import sys
import time
import urllib.error
import urllib.request

DEVICE = "TrailEye-Demo"  # not the camera's own name, so demo seq numbers never collide with real events


def post(url, data, ctype, key):
    req = urllib.request.Request(url, data=data, method="POST", headers={"Content-Type": ctype, "X-TrailEye-Key": key})
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.load(r)


def main():
    p = argparse.ArgumentParser(description="Sends a TrailEye demo event (instead of the ESP32).")
    p.add_argument("fotolar", nargs="+", help="1-3 JPEG files")
    p.add_argument("--gece", action="store_true", help="night shot: flash on, low light")
    p.add_argument("--sunucu", default=os.environ.get("TRAILEYE_URL", "http://localhost:8000"))
    a = p.parse_args()
    if len(a.fotolar) > 3:
        p.error("at most 3 photos")
    photos = []
    for f in a.fotolar:
        with open(f, "rb") as fh:
            data = fh.read()
        if not data.startswith(b"\xff\xd8"):
            p.error(f"{f} is not a JPEG")
        if len(data) > 2 * 1024 * 1024:
            p.error(f"{f} is larger than 2 MB (the ESP32 sends at most 2 MB too)")
        photos.append(data)

    key = os.environ.get("TRAILEYE_KEY", "traileye-demo-key")
    base = a.sunucu.rstrip("/")
    try:
        with urllib.request.urlopen(base + "/api/events", timeout=10) as r:
            seqs = [e["seq"] for e in json.load(r)["events"] if e["device"] == DEVICE]
        night = a.gece
        meta = {
            "device": DEVICE,
            "seq": max(seqs, default=0) + 1,
            "captured_at": int(time.time()),
            "age_s": 0,
            "night": night,
            "flash": night,
            "lux": round(random.uniform(0.5, 5), 1) if night else round(random.uniform(300, 20000)),
            "temp_c": round(random.uniform(6, 14) if night else random.uniform(14, 26), 1),
            "pressure_hpa": round(random.uniform(1005, 1022), 1),
            # VL53L0X reaches ~2 m and sends -1 out of range; 1 in 5 shows the page's "no size" path
            "distance_mm": -1 if random.random() < 0.2 else random.randint(500, 1900),
            "background_mm": 8190,
            "trigger": "pir+lidar",
            "battery_v": round(random.uniform(3.7, 4.1), 2),
            "photos": len(photos),
            "frame_w": 1600,  # OV3660 UXGA; the page measures the real JPEG size itself
            "frame_h": 1200,
            "fw": "demo",
        }
        eid = post(base + "/api/events", json.dumps(meta).encode(), "application/json", key)["id"]
        dist = f"{meta['distance_mm']} mm" if meta["distance_mm"] > 0 else "yok (-1)"
        print(f"Event created: {eid}  (distance {dist}, {'night' if night else 'day'})")
        for n, data in enumerate(photos, 1):
            time.sleep(1)  # the ESP32 uploads one photo at a time; lets the page show them filling in
            post(f"{base}/api/events/{eid}/photos/{n}", data, "image/jpeg", key)
            print(f"  photo {n}/{len(photos)} sent")
    except urllib.error.HTTPError as e:
        sys.exit(f"Sunucu reddetti: {e.code} {e.read().decode('utf-8', 'replace')}")
    except urllib.error.URLError as e:
        sys.exit(f"Could not reach the server ({e.reason}). Is server.py running? Address: {base}")


if __name__ == "__main__":
    main()
