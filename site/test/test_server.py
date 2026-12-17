"""Sunucu uç testleri (yalnız stdlib). Çalıştırma, site klasöründe: python test/test_server.py

Sunucuyu geçici bir veri klasörüyle aynı süreçte açar; site/data'ya dokunmaz. ~20 sn sürer (15 sn'lik ping beklenir).
"""
import http.client
import json
import os
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path

SITE = Path(__file__).resolve().parent.parent
TMP = tempfile.TemporaryDirectory()
os.environ["TRAILEYE_DATA"] = TMP.name  # must be set before server is imported
os.environ.pop("TRAILEYE_KEY", None)
sys.path.insert(0, str(SITE))
import server  # noqa: E402

KEY = {"X-TrailEye-Key": "traileye-demo-key"}
JPEG = b"\xff\xd8\xff\xe0" + b"0" * 100 + b"\xff\xd9"  # the server only checks the magic bytes
FIX = "Fix-000001"
ANALYSIS = {
    "label": "tabby, tabby cat", "species_tr": "Kedi", "breed_tr": "Tekir", "scientific": "Felis catus",
    "group": "Memeli", "confidence": 0.87, "photo": 1, "bbox": [412, 300, 520, 610],
    "size_cm": {"height": 32, "width": 27}, "description": "Kısa Türkçe açıklama.",
}


def meta(seq, device="Test-01", **kw):
    return {"device": device, "seq": seq, "captured_at": 1765900000, "photos": 1} | kw


class ServerTest(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        server.EVENTS.mkdir(parents=True, exist_ok=True)
        cls.srv = server.Server(("127.0.0.1", 0), server.Handler)
        cls.port = cls.srv.server_address[1]
        threading.Thread(target=cls.srv.serve_forever, daemon=True).start()
        cls.req(cls, "POST", "/api/events", meta(1, device="Fix"), KEY)

    @classmethod
    def tearDownClass(cls):
        cls.srv.shutdown()
        cls.srv.server_close()

    def req(self, method, path, body=None, headers=None):
        headers = dict(headers or {})
        if isinstance(body, dict):
            body, headers["Content-Type"] = json.dumps(body).encode(), "application/json"
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        c.request(method, path, body, headers)
        r = c.getresponse()
        data = r.read()
        c.close()
        return r.status, json.loads(data) if r.headers.get_content_type() == "application/json" else data

    def raw(self, path, headers):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=10)
        c.putrequest("POST", path)
        for k, v in headers.items():
            c.putheader(k, v)
        c.endheaders()
        status = c.getresponse().status
        c.close()
        return status

    def test_event_photo_analysis_and_idempotent_resend(self):
        self.assertEqual(self.req("POST", "/api/events", meta(1, photos=2), KEY), (200, {"id": "Test-01-000001"}))
        self.assertEqual(self.req("POST", "/api/events/Test-01-000001/photos/1", JPEG, KEY), (200, {"ok": True}))
        _, ev = self.req("GET", "/api/events/Test-01-000001")
        self.assertEqual(ev["photos"], ["/photos/Test-01-000001/1.jpg"])
        self.assertEqual((ev["photos_expected"], ev["time"], ev["time_approx"], ev["analysis"], ev["temp_c"]),
                         (2, 1765900000, False, None, None))
        self.assertIsInstance(ev["received_at"], int)
        self.assertEqual(self.req("GET", "/photos/Test-01-000001/1.jpg"), (200, JPEG))

        # same device+seq again: same id, meta updated, no copy, photo kept
        self.assertEqual(self.req("POST", "/api/events", meta(1, photos=2, temp_c=18.4), KEY), (200, {"id": "Test-01-000001"}))
        _, body = self.req("GET", "/api/events")
        same = [e for e in body["events"] if e["id"] == "Test-01-000001"]
        self.assertEqual(len(same), 1)
        self.assertEqual((same[0]["temp_c"], len(same[0]["photos"])), (18.4, 1))

        self.assertEqual(self.req("POST", "/api/events/Test-01-000001/analysis", ANALYSIS), (200, {"ok": True}))
        self.assertEqual(self.req("GET", "/api/events/Test-01-000001")[1]["analysis"], ANALYSIS)

    def test_delete(self):
        self.req("POST", "/api/events", meta(1, device="Del"), KEY)
        self.req("POST", "/api/events/Del-000001/photos/1", JPEG, KEY)
        self.req("POST", "/api/events/Del-000001/analysis", ANALYSIS)
        self.assertEqual(self.req("DELETE", "/api/events/Del-000001"), (200, {"ok": True}))
        self.assertFalse((server.EVENTS / "Del-000001").exists())
        self.assertNotIn("Del-000001", [e["id"] for e in self.req("GET", "/api/events")[1]["events"]])
        cases = [
            ("DELETE", "/api/events/Del-000001", None, 404),
            ("DELETE", "/api/events/Nope-000001", None, 404),
            ("DELETE", "/api/events/..", None, 400),
            ("DELETE", "/api/events/..%2F..%2Fserver", None, 400),
            ("DELETE", "/api/events/..%5C..%5Cdata", None, 400),
            ("DELETE", f"/api/events/{FIX}%0A", None, 400),
            ("DELETE", "/api/events", None, 404),
            ("POST", "/api/events/Del-000001/analysis", ANALYSIS, 404),  # late analysis from a tab
            ("GET", "/photos/Del-000001/1.jpg", None, 404),
        ]
        for method, path, body, want in cases:
            with self.subTest(method=method, path=path):
                self.assertEqual(self.req(method, path, body)[0], want)
        self.assertTrue((server.EVENTS / FIX / "meta.json").is_file())
        self.assertFalse((server.EVENTS / "Del-000001").exists())

    def test_list_newest_first_and_approx_time(self):
        self.req("POST", "/api/events", meta(2, device="Ord", captured_at=1765900100), KEY)
        self.req("POST", "/api/events", meta(1, device="Ord", captured_at=1765900200), KEY)
        self.req("POST", "/api/events", meta(3, device="Ord", captured_at=0, age_s=4), KEY)
        status, body = self.req("GET", "/api/events")
        self.assertEqual(status, 200)
        ids = [e["id"] for e in body["events"] if e["device"] == "Ord"]
        self.assertEqual(ids, ["Ord-000003", "Ord-000001", "Ord-000002"])
        approx = body["events"][[e["id"] for e in body["events"]].index("Ord-000003")]
        self.assertTrue(approx["time_approx"])
        self.assertEqual(approx["time"], approx["received_at"] - 4)

    def test_rejections(self):
        nan = b'{"device":"T","seq":1,"captured_at":NaN,"photos":1}'
        cases = [
            ("POST", "/api/events", meta(9), {}, 401),
            ("POST", "/api/events", meta(9), {"X-TrailEye-Key": "yanlis"}, 401),
            ("POST", f"/api/events/{FIX}/photos/1", JPEG, {}, 401),
            ("POST", "/api/events", meta(9, device="../../x"), KEY, 400),
            ("POST", "/api/events", meta(9, device="a\nb"), KEY, 400),
            ("POST", "/api/events", meta("9"), KEY, 400),
            ("POST", "/api/events", meta(1_000_000), KEY, 400),
            ("POST", "/api/events", meta(9, photos=4), KEY, 400),
            ("POST", "/api/events", meta(9, night="evet"), KEY, 400),
            ("POST", "/api/events", {"device": "Test-01"}, KEY, 400),
            ("POST", "/api/events", b"json degil", KEY, 400),
            ("POST", "/api/events", nan, KEY, 400),
            ("POST", "/api/events", b"[1,2]", KEY, 400),
            ("GET", "/api/events/..%2F..%2Fserver", None, {}, 400),
            ("GET", "/api/events/Fix-000001%0A", None, {}, 400),
            ("GET", "/photos/..%5C..%5Cserver/1.jpg", None, {}, 400),
            ("GET", "/photos/Fix-000001/../../server.py", None, {}, 404),
            ("GET", "/..%2Fserver.py", None, {}, 404),
            ("GET", "/server.py", None, {}, 404),
            ("POST", f"/api/events/{FIX}/photos/4", JPEG, KEY, 400),
            ("POST", f"/api/events/{FIX}/photos/..%2F1", JPEG, KEY, 400),
            ("POST", "/api/events/..%2Fx-000001/photos/1", JPEG, KEY, 400),
            ("POST", f"/api/events/{FIX}/photos/1", b"GIF89a....", KEY, 400),
            ("GET", "/api/events/Nope-000001", None, {}, 404),
            ("GET", f"/photos/{FIX}/3.jpg", None, {}, 404),
            ("POST", "/api/events/Nope-000001/photos/1", JPEG, KEY, 404),
            ("POST", "/api/events/Nope-000001/analysis", ANALYSIS, {}, 404),
            ("POST", f"/api/events/{FIX}/analysis", ANALYSIS | {"bbox": [1, 2, 3]}, {}, 400),
            ("POST", f"/api/events/{FIX}/analysis", ANALYSIS | {"confidence": 7}, {}, 400),
            ("POST", f"/api/events/{FIX}/analysis", ANALYSIS | {"size_cm": "32"}, {}, 400),
        ]
        for method, path, body, headers, want in cases:
            with self.subTest(path=path, body=str(body)[:60], headers=headers):
                self.assertEqual(self.req(method, path, body, headers)[0], want)
        self.assertEqual(self.raw("/api/events", KEY), 411)
        self.assertEqual(self.raw("/api/events", KEY | {"Content-Length": "9000"}), 413)
        self.assertEqual(self.raw(f"/api/events/{FIX}/photos/1", KEY | {"Content-Length": str(2 * 1024 * 1024 + 1)}), 413)
        self.assertEqual(self.raw(f"/api/events/{FIX}/analysis", {"Content-Length": str(16 * 1024 + 1)}), 413)
        self.assertNotIn("Test-01-000009", str(self.req("GET", "/api/events")[1]))

    def test_stream_message_ping_and_dead_client(self):
        c = http.client.HTTPConnection("127.0.0.1", self.port, timeout=20)
        c.request("GET", "/api/stream")
        r = c.getresponse()
        self.assertEqual(r.headers.get_content_type(), "text/event-stream")
        self.assertEqual(r.readline() + r.readline(), b"retry: 2000\n\n")
        self.req("POST", "/api/events", meta(7), KEY)
        self.assertEqual(r.readline(), b'data: {"type":"event","id":"Test-01-000007"}\n')
        self.req("POST", "/api/events/Test-01-000007/photos/1", JPEG, KEY)
        self.assertEqual(r.readline() + r.readline(), b'\ndata: {"type":"event","id":"Test-01-000007"}\n')
        self.assertEqual(self.req("DELETE", "/api/events/Test-01-000007")[0], 200)
        self.assertEqual(r.readline() + r.readline(), b'\ndata: {"type":"deleted","id":"Test-01-000007"}\n')
        r.readline()
        t0 = time.time()
        self.assertEqual(r.readline(), b": ping\n")  # heartbeat after 15 s of silence
        self.assertGreater(time.time() - t0, 13)

        self.assertEqual(len(server.CLIENTS), 1)
        r.close()
        c.close()
        for _ in range(20):  # writes to the closed socket fail and the queue is dropped
            self.req("POST", "/api/events", meta(7), KEY)
            if not server.CLIENTS:
                break
            time.sleep(0.2)
        self.assertEqual(len(server.CLIENTS), 0)

    def test_demo_script(self):
        jpg = Path(TMP.name) / "demo.jpg"
        jpg.write_bytes(JPEG)
        url = f"http://127.0.0.1:{self.port}"
        for _ in range(2):
            p = subprocess.run([sys.executable, str(SITE / "demo_gonder.py"), str(jpg), "--gece", "--sunucu", url],
                               capture_output=True, text=True, timeout=30)
            self.assertEqual(p.returncode, 0, p.stderr)
        demo = [e for e in self.req("GET", "/api/events")[1]["events"] if e["device"] == "TrailEye-Demo"]
        self.assertEqual([e["seq"] for e in demo], [2, 1])
        self.assertEqual((demo[0]["night"], demo[0]["flash"], demo[0]["photos"]),
                         (True, True, ["/photos/TrailEye-Demo-000002/1.jpg"]))
        bad = subprocess.run([sys.executable, str(SITE / "demo_gonder.py"), str(SITE / "server.py"), "--sunucu", url],
                             capture_output=True, text=True, timeout=30)
        self.assertNotEqual(bad.returncode, 0)

    def test_static(self):
        status, body = self.req("GET", "/")
        self.assertEqual(status, 200)
        self.assertIn(b"<html", body)
        for name in ("app.js", "hesap.js", "turler.js", "style.css"):
            self.assertEqual(self.req("GET", "/" + name)[0], 200, name)


if __name__ == "__main__":
    unittest.main(verbosity=2)
