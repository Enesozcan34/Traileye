"""TrailEye server: receives ESP32 events, writes them to disk and streams them live to the page.

Contract: ../PROTOKOL.md. Python standard library only.
Usage: python server.py [port]     (default 8000)
"""
import hmac
import json
import os
import queue
import re
import shutil
import socket
import sys
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

HERE = Path(__file__).resolve().parent
STATIC = HERE / "static"
EVENTS = Path(os.environ.get("TRAILEYE_DATA") or HERE / "data") / "events"
KEY = os.environ.get("TRAILEYE_KEY", "traileye-demo-key").encode()
ID_RE = re.compile(r"^[A-Za-z0-9_]{1,32}(-[A-Za-z0-9_]{1,32})*-\d{6}$")  # always fullmatch: "$" alone lets "\n" through
META_MAX, PHOTO_MAX, ANALYSIS_MAX = 8 * 1024, 2 * 1024 * 1024, 16 * 1024
CLOCK_VALID = 1_577_836_800  # 2020-01-01; protocol sends 0 for "unknown", an unsynced RTC would send a tiny number
TYPES = {".html": "text/html; charset=utf-8", ".js": "text/javascript; charset=utf-8", ".css": "text/css; charset=utf-8"}

# Windows refuses to replace/read a file another thread is writing, so all file I/O goes through one lock.
LOCK = threading.Lock()
CLIENTS = set()  # one queue per open /api/stream
CLIENTS_LOCK = threading.Lock()

META_FIELDS = {
    "device": str, "seq": int, "captured_at": float, "age_s": float, "night": bool, "flash": bool,
    "lux": float, "temp_c": float, "pressure_hpa": float, "distance_mm": float, "background_mm": float,
    "trigger": str, "battery_v": float, "photos": int, "frame_w": int, "frame_h": int, "fw": str,
}
REQUIRED = ("device", "seq", "captured_at", "photos")
ANALYSIS_TEXT = ("label", "species_tr", "breed_tr", "scientific", "group", "description")


class HTTPError(Exception):
    def __init__(self, code, msg):
        super().__init__(msg)
        self.code, self.msg = code, msg


def is_num(v):
    return isinstance(v, (int, float)) and not isinstance(v, bool)


def ok_type(v, t):
    if v is None:
        return True
    if t is bool:
        return isinstance(v, bool)
    if t is str:
        return isinstance(v, str) and len(v) <= 64
    return isinstance(v, int) and not isinstance(v, bool) if t is int else is_num(v)


def clean_meta(d):
    """Validated meta (known fields only, missing ones None) and its id; ValueError on bad input."""
    if not isinstance(d, dict):
        raise ValueError("body must be a JSON object")
    m = {k: d.get(k) for k in META_FIELDS}
    bad = [k for k, t in META_FIELDS.items() if not ok_type(m[k], t)]
    if bad:
        raise ValueError("wrong field type: " + ", ".join(bad))
    missing = [k for k in REQUIRED if m[k] is None]
    if missing:
        raise ValueError("eksik alan: " + ", ".join(missing))
    if not 0 <= m["seq"] <= 999999 or not 0 <= m["photos"] <= 3 or m["captured_at"] < 0:
        raise ValueError("seq must be 0..999999, photos 0..3, captured_at >= 0")
    eid = f"{m['device']}-{m['seq']:06d}"
    if not ID_RE.fullmatch(eid):
        raise ValueError("device may contain only letters, digits, _ and -")
    return eid, m


def clean_analysis(d):
    if not isinstance(d, dict):
        raise ValueError("body must be a JSON object")
    a = {k: d.get(k) for k in ANALYSIS_TEXT}
    if not all(v is None or (isinstance(v, str) and len(v) <= 1000) for v in a.values()):
        raise ValueError("text fields must be at most 1000 characters")
    conf, photo, bbox, size = (d.get(k) for k in ("confidence", "photo", "bbox", "size_cm"))
    if not (conf is None or (is_num(conf) and 0 <= conf <= 1)):
        raise ValueError("confidence must be 0..1")
    if not (photo is None or (ok_type(photo, int) and 1 <= photo <= 3)):
        raise ValueError("photo must be 1..3")
    if not (bbox is None or (isinstance(bbox, list) and len(bbox) == 4 and all(is_num(x) and 0 <= x <= 1e5 for x in bbox))):
        raise ValueError("bbox must be [x, y, w, h] or null")
    if size is not None:
        if not isinstance(size, dict):
            raise ValueError("size_cm must be an object or null")
        size = {k: size.get(k) for k in ("height", "width")}
        if not all(v is None or (is_num(v) and 0 <= v <= 1e5) for v in size.values()):
            raise ValueError("size_cm values must be numbers")
    return a | {"confidence": conf, "photo": photo, "bbox": bbox, "size_cm": size}


def read_json(path):
    try:
        return json.loads(path.read_text("utf-8"))
    except (OSError, ValueError):
        return None


def load_event(eid):
    """Event in the GET shape of the protocol; caller holds LOCK. None if missing/corrupt."""
    d = EVENTS / eid
    meta = read_json(d / "meta.json")
    if not meta:
        return None
    approx = meta["captured_at"] < CLOCK_VALID
    return meta | {
        "id": eid,
        "photos_expected": meta["photos"],  # extra field: "photos" becomes the URL list below
        "time": int(meta["received_at"] - (meta["age_s"] or 0) if approx else meta["captured_at"]),
        "time_approx": approx,
        "photos": [f"/photos/{eid}/{n}.jpg" for n in (1, 2, 3) if (d / f"{n}.jpg").is_file()],
        "analysis": read_json(d / "analysis.json"),
    }


def broadcast(eid, kind="event"):
    msg = json.dumps({"type": kind, "id": eid}, separators=(",", ":"))
    with CLIENTS_LOCK:
        for q in list(CLIENTS):
            try:
                q.put_nowait(msg)
            except queue.Full:  # client stopped reading; its handler sees this and closes
                CLIENTS.discard(q)


def reject_constant(c):
    raise ValueError(f"{c} is not valid")


class Handler(BaseHTTPRequestHandler):
    timeout = 60  # a half-sent request must not hold a thread forever

    def do_GET(self):
        self.run(self.get)

    def do_POST(self):
        self.run(self.post)

    def do_DELETE(self):
        self.run(self.delete)

    def run(self, fn):
        try:
            fn(urlsplit(self.path).path)
        except HTTPError as e:
            self.send_json(e.code, {"error": e.msg})
        except FileNotFoundError:  # the event folder was deleted while this request was running
            self.send_json(404, {"error": "olay yok"})

    # --- GET ---
    def get(self, path):
        if path == "/api/events":
            with LOCK:
                ids = [p.name for p in EVENTS.iterdir() if ID_RE.fullmatch(p.name)]
                events = [e for e in map(load_event, ids) if e]  # shortcut: reads every meta per call, paginate past a few thousand events
            events.sort(key=lambda e: (e["time"], e["received_at"], e["id"]), reverse=True)
            return self.send_json(200, {"events": events})
        if m := re.fullmatch(r"/api/events/([^/]+)", path):
            self.event_dir(m[1])
            with LOCK:
                event = load_event(m[1])
            if not event:
                raise HTTPError(404, "event could not be read")
            return self.send_json(200, event)
        if m := re.fullmatch(r"/photos/([^/]+)/([123])\.jpg", path):
            d = self.event_dir(m[1])
            try:
                with LOCK:
                    data = (d / f"{m[2]}.jpg").read_bytes()
            except FileNotFoundError:
                raise HTTPError(404, "no such photo")
            return self.send_body(200, data, "image/jpeg")
        if path == "/api/stream":
            return self.stream()
        name = "index.html" if path == "/" else path[1:]
        if re.fullmatch(r"[a-z]+\.(html|js|css)", name) and (STATIC / name).is_file():
            return self.send_body(200, (STATIC / name).read_bytes(), TYPES[name[name.rindex("."):]])
        raise HTTPError(404, "not found")

    def stream(self):
        q = queue.Queue(maxsize=100)
        with CLIENTS_LOCK:
            CLIENTS.add(q)
        try:
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream; charset=utf-8")
            self.send_header("Cache-Control", "no-cache")
            self.end_headers()
            self.wfile.write(b"retry: 2000\n\n")
            while q in CLIENTS:  # dropped by broadcast -> close, the browser reconnects and reloads the list
                try:
                    msg = f"data: {q.get(timeout=15)}\n\n"
                except queue.Empty:
                    msg = ": ping\n\n"  # also how a dead client is noticed: the write fails
                self.wfile.write(msg.encode())
        except OSError:
            pass
        finally:
            with CLIENTS_LOCK:
                CLIENTS.discard(q)

    # --- POST ---
    def post(self, path):
        if path == "/api/events":
            self.need_key()
            try:
                eid, meta = clean_meta(self.json_body(META_MAX))
            except ValueError as e:
                raise HTTPError(400, str(e))
            meta["received_at"] = int(time.time())  # renewed on re-send: age_s is relative to this request
            with LOCK:
                (EVENTS / eid).mkdir(exist_ok=True)
                (EVENTS / eid / "meta.json").write_text(json.dumps(meta), "utf-8")
            broadcast(eid)
            return self.send_json(200, {"id": eid})
        if m := re.fullmatch(r"/api/events/([^/]+)/photos/([^/]+)", path):
            self.need_key()
            if m[2] not in ("1", "2", "3"):
                raise HTTPError(400, "n must be 1, 2 or 3")
            d = self.event_dir(m[1])
            data = self.body(PHOTO_MAX)
            if not data.startswith(b"\xff\xd8"):
                raise HTTPError(400, "not a JPEG (must start with FF D8)")
            with LOCK:
                (d / f"{m[2]}.jpg").write_bytes(data)
            broadcast(m[1])
            return self.send_json(200, {"ok": True})
        if m := re.fullmatch(r"/api/events/([^/]+)/analysis", path):
            d = self.event_dir(m[1])
            try:
                analysis = clean_analysis(self.json_body(ANALYSIS_MAX))
            except ValueError as e:
                raise HTTPError(400, str(e))
            with LOCK:
                (d / "analysis.json").write_text(json.dumps(analysis, ensure_ascii=False), "utf-8")
            broadcast(m[1])
            return self.send_json(200, {"ok": True})
        raise HTTPError(404, "not found")

    # --- DELETE (browser, no key: same trust as the analysis POST) ---
    def delete(self, path):
        if m := re.fullmatch(r"/api/events/([^/]+)", path):
            d = self.event_dir(m[1])
            with LOCK:
                (d / "meta.json").unlink()  # first: the event is gone even if a photo is held open (OneDrive, antivirus)
                shutil.rmtree(d, ignore_errors=True)
            broadcast(m[1], "deleted")
            return self.send_json(200, {"ok": True})
        raise HTTPError(404, "not found")

    # --- helpers ---
    def need_key(self):
        if not hmac.compare_digest(self.headers.get("X-TrailEye-Key", "").encode(), KEY):
            raise HTTPError(401, "key missing or wrong")

    def event_dir(self, eid):
        if not ID_RE.fullmatch(eid):  # the only thing that keeps request paths inside data/
            raise HTTPError(400, "invalid event id")
        d = EVENTS / eid
        if not (d / "meta.json").is_file():
            raise HTTPError(404, "olay yok")
        return d

    def body(self, limit):
        try:
            n = int(self.headers["Content-Length"])
        except (TypeError, ValueError):
            raise HTTPError(411, "Content-Length gerekli")
        if not 0 <= n <= limit:
            raise HTTPError(413, f"body must be at most {limit} bytes")
        data = self.rfile.read(n)
        if len(data) != n:
            raise HTTPError(400, "body arrived incomplete")
        return data

    def json_body(self, limit):
        try:
            return json.loads(self.body(limit), parse_constant=reject_constant)
        except ValueError:
            raise HTTPError(400, "invalid JSON")

    def send_body(self, code, data, ctype):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(data)))
        self.end_headers()
        self.wfile.write(data)

    def send_json(self, code, obj):
        self.send_body(code, json.dumps(obj, ensure_ascii=False).encode(), "application/json; charset=utf-8")


class Server(ThreadingHTTPServer):
    allow_reuse_address = os.name != "nt"  # on Windows SO_REUSEADDR lets a second server silently share the port


def lan_ips():
    ips = {ai[4][0] for ai in socket.getaddrinfo(socket.gethostname(), None, socket.AF_INET)}
    try:  # the interface of the default route; UDP connect sends no packet
        with socket.socket(socket.AF_INET, socket.SOCK_DGRAM) as s:
            s.connect(("8.8.8.8", 80))
            ips.add(s.getsockname()[0])
    except OSError:
        pass
    return sorted(ip for ip in ips if not ip.startswith(("127.", "169.254.")))


def main():
    port = int(sys.argv[1]) if len(sys.argv) > 1 else 8000
    EVENTS.mkdir(parents=True, exist_ok=True)
    try:
        srv = Server(("0.0.0.0", port), Handler)
    except OSError as e:
        sys.exit(f"Could not open port {port} ({e}). The server may already be running.")
    ips = lan_ips()
    hotspot = [ip for ip in ips if ip.startswith("172.20.10.")]  # iPhone hotspot subnet
    print(f"TrailEye server running: http://localhost:{port}")
    print("This laptop's network addresses:")
    for ip in ips:
        print(f"  http://{ip}:{port}" + ("   <-- iPhone hotspot" if ip in hotspot else ""))
    if hotspot:
        print(f"\n>>> For ESP32 config.h SERVER_IP: {hotspot[0]}\n")
    else:
        print("\nNo iPhone hotspot address (172.20.10.x); if the laptop is on the hotspot, use one of the addresses above.\n")
    print(f"Data folder: {EVENTS}\nPress Ctrl+C to stop.", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
