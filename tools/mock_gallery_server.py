#!/usr/bin/env python3
# Copyright 2026, The DisplayXR Project and its contributors
# SPDX-License-Identifier: Apache-2.0
"""A local stand-in for the DisplayXR Gallery's camera-drafts API (docs/DESIGN.md "Gallery post").

Python stdlib only. Implements:
  POST /api/camera-drafts                 create a draft  -> 201 {draftId, uploadUrl, uploadToken, claimUrl, expiresAt}
  PUT  /storage/v1/object/upload/sign/camera-drafts/<id>/<name>?token=...   the signed upload (Supabase semantics)
  POST /api/camera-drafts/<id>/complete   -> 200 {draftId, status: "ready", rig} (idempotent: a ready draft
                                          answers 200 again) | 409 not_uploaded (draft kept) | 422 not_ours /
                                          422 invalid {reason: hash_mismatch | size_mismatch | ..., message}
                                          (draft deleted)
  GET  /upload?draft=<id>                 a tiny claim page (the browser lands here)
Test controls (not part of the contract):
  GET  /__state                           the drafts, as JSON
  POST /__mock {"mode": "..."}            normal | rate_limited | disabled | slow_upload (the signed PUT's body
                                          trickles in over SLOW_UPLOAD_S, 20 s by default, whatever its size:
                                          time for a cancel to land) | portrait_refused (complete: 422 invalid
                                          unsupported_aspect: exercises the client's notice only; dxr photos are exempt from the
                                          gallery's aspect rule, floor SBS >= 1.0) |
                                          drop_first_upload (the first PUT is answered 200 but not stored, so
                                          complete says 409 not_uploaded once) |
                                          upload_header (the create answer carries uploadHeaders
                                          {"apikey": <random>} and the PUT is refused 401 without it)

Contract as of displayxr-gallery-pvt#147 (draft). Checks it makes, so a client bug fails loudly: X-DXR-Client present and shaped
"displayxr-camera/<semver> (android)"; JSON body shape; size limits; the PUT's token,
Content-Type, x-upsert: false and length; sha256 of what arrived; that the upload
is a JPEG with an XMP dxr:Version (else not_ours); that it carries NO dxr:Calibration
(else invalid, reason calibration_present: the privacy rule of FORMAT.md 1.6).

  python3 tools/mock_gallery_server.py [--port 3000] [--host 127.0.0.1]
Prints "mock gallery listening on http://HOST:PORT" once ready (port 0 = any free port).
"""

import argparse
import datetime
import hashlib
import json
import re
import secrets
import sys
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, urlsplit

STILL_MAX = 40 * 1024 * 1024   # 41,943,040 (binary, as the gallery)
CLIP_MAX = 100 * 1024 * 1024    # 104,857,600; clips get 415 while video upload is off
CLIENT_RE = re.compile(r"^displayxr-camera/[0-9]+\.[0-9]+\.[0-9]+([-+][0-9A-Za-z.+-]*)? \(android\)$")
DXR_NS = b"http://ns.displayxr.org/stereo/1.0/"

SLOW_UPLOAD_S = 20.0  # slow_upload: how long the PUT body takes to arrive, at least

LOCK = threading.Lock()
DRAFTS = {}
MODE = {"mode": "normal"}


def calibration_present(data: bytes) -> bool:
    """dxr:Calibration in the primary image's XMP (any prefix bound to the dxr URI)."""
    m = re.search(rb"xmlns:([A-Za-z0-9_]+)=[\"']" + re.escape(DXR_NS), data[:200000])
    if not m:
        return False
    p = re.escape(m.group(1))
    return re.search(rb"[\s<]" + p + rb":Calibration\s*(=|>)", data[:200000]) is not None


def baseline_mm(data: bytes):
    m = re.search(rb":BaselineMm=[\"']([0-9.]+)", data[:200000])
    return float(m.group(1)) if m else None


class Handler(BaseHTTPRequestHandler):
    server_version = "mock-gallery/1"

    def log_message(self, fmt, *args):
        sys.stderr.write("mock-gallery: " + (fmt % args) + "\n")

    # -- helpers
    def send_json(self, status, obj, headers=()):
        body = json.dumps(obj).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        for k, v in headers:
            self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def error(self, status, code, reason=None, headers=(), message=None):
        o = {"error": code, "message": message or reason or code}  # the gallery always sends a message
        if reason:
            o["reason"] = reason
        self.send_json(status, o, headers)

    def origin(self):
        return "http://" + (self.headers.get("Host") or "%s:%d" % self.server.server_address[:2])

    def read_body(self, limit, slow=False):
        n = int(self.headers.get("Content-Length") or 0)
        if n > limit:
            return None
        # slow (the PUT in slow_upload mode): 100 pieces, paced so the whole body takes
        # SLOW_UPLOAD_S. A client that cancels drops the connection: the read ends short.
        piece = max(1, n // 100) if slow else 65536
        pause = SLOW_UPLOAD_S / 100.0 if slow else 0.0
        out = bytearray()
        while len(out) < n:
            chunk = self.rfile.read(min(piece, n - len(out)))
            if not chunk:
                break
            out += chunk
            if pause:
                time.sleep(pause)
        return bytes(out)

    def client_ok(self):
        c = self.headers.get("X-DXR-Client") or ""
        if not CLIENT_RE.match(c):
            self.error(400, "bad_request", "X-DXR-Client missing or malformed: %r" % c)
            return False
        return True

    # -- routes
    def do_GET(self):
        u = urlsplit(self.path)
        if u.path == "/__state":
            with LOCK:
                self.send_json(200, {k: {kk: vv for kk, vv in d.items() if kk not in ("data", "apikey")} for k, d in DRAFTS.items()})
            return
        if u.path == "/upload":
            q = parse_qs(u.query)
            draft = (q.get("draft") or [""])[0]
            with LOCK:
                d = DRAFTS.get(draft)
            body = ("<!doctype html><meta name=viewport content='width=device-width'><title>Mock gallery</title>"
                    "<h1>Mock gallery: draft %s</h1><p>status: %s</p><p>The claim token is in the URL fragment; "
                    "it never reaches this server.</p>" % (draft, d["status"] if d else "unknown")).encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        self.error(404, "not_found")

    def do_POST(self):
        u = urlsplit(self.path)
        if u.path == "/__mock":
            body = self.read_body(4096) or b"{}"
            MODE.update(json.loads(body))
            self.send_json(200, MODE)
            return
        if u.path == "/api/camera-drafts":
            return self.create()
        m = re.match(r"^/api/camera-drafts/([0-9a-f-]{36})/complete$", u.path)
        if m:
            return self.complete(m.group(1))
        self.error(404, "not_found")

    def create(self):
        if not self.client_ok():
            return
        if MODE["mode"] == "disabled":
            return self.error(503, "disabled")
        if MODE["mode"] == "rate_limited":
            return self.error(429, "rate_limited", headers=[("Retry-After", "120")])
        if not (self.headers.get("Content-Type") or "").startswith("application/json"):
            return self.error(400, "bad_request", "Content-Type must be application/json")
        raw = self.read_body(16384)
        try:
            b = json.loads(raw or b"")
        except ValueError:
            return self.error(400, "bad_request", "not JSON")
        if not isinstance(b, dict) or set(b) != {"kind", "contentType", "bytes", "sha256", "fileName"}:
            return self.error(400, "bad_request", "fields")
        kind, ct, n, sha, name = b["kind"], b["contentType"], b["bytes"], b["sha256"], b["fileName"]
        if kind == "clip":
            return self.error(415, "unsupported_kind", "video upload is off")
        if kind != "still" or ct != "image/jpeg":
            return self.error(415, "unsupported_kind")
        if not isinstance(n, int) or n <= 0 or not isinstance(sha, str) or not re.match(r"^[0-9a-f]{64}$", sha) \
                or not isinstance(name, str) or not name:
            return self.error(400, "bad_request", "values")
        if n > STILL_MAX:
            return self.error(413, "too_large")
        draft = str(uuid.uuid4())
        token, claim = secrets.token_urlsafe(24), secrets.token_urlsafe(24)
        safe = re.sub(r"[^A-Za-z0-9._-]", "_", name)
        path = "camera-drafts/%s/%s" % (draft, safe)
        expires = (datetime.datetime.now(datetime.timezone.utc) + datetime.timedelta(hours=24)).isoformat()
        with LOCK:
            DRAFTS[draft] = {"status": "created", "bytes": n, "sha256": sha, "contentType": ct, "path": path,
                             "token": token, "claim": claim, "fileName": name, "client": self.headers.get("X-DXR-Client")}
        o = self.origin()
        answer = {
            "draftId": draft,
            "uploadUrl": "%s/storage/v1/object/upload/sign/%s?token=%s" % (o, path, token),
            "uploadToken": token,
            "claimUrl": "%s/upload?draft=%s#claim=%s" % (o, draft, claim),
            "expiresAt": expires,
        }
        if MODE["mode"] == "upload_header":
            key = "mock-anon-" + secrets.token_urlsafe(12)
            with LOCK:
                DRAFTS[draft]["apikey"] = key
            answer["uploadHeaders"] = {"apikey": key}
        self.send_json(201, answer)

    def do_PUT(self):
        u = urlsplit(self.path)
        m = re.match(r"^/storage/v1/object/upload/sign/(camera-drafts/([0-9a-f-]{36})/[^/]+)$", u.path)
        if not m:
            return self.error(404, "not_found")
        path, draft = m.group(1), m.group(2)
        token = (parse_qs(u.query).get("token") or [""])[0]
        with LOCK:
            d = DRAFTS.get(draft)
        if not d or d["path"] != path or token != d["token"]:
            return self.error(403, "invalid_signature")
        if d.get("apikey") is not None:  # the gateway, before storage sees the request
            if self.headers.get("apikey") != d["apikey"]:
                return self.error(401, "unauthorized", message="apikey header missing or wrong")
            with LOCK:
                d["apikeyChecked"] = True
        if d["status"] != "created":
            return self.error(409, "duplicate")  # x-upsert: false
        if (self.headers.get("x-upsert") or "") != "false":
            return self.error(400, "bad_request", "x-upsert must be false")
        if (self.headers.get("Content-Type") or "") != d["contentType"]:
            return self.error(400, "bad_request", "Content-Type")
        n = int(self.headers.get("Content-Length") or 0)
        if n != d["bytes"]:
            return self.error(400, "bad_request", "length %d, the draft said %d" % (n, d["bytes"]))
        if MODE["mode"] == "slow_upload":
            self.log_message("slow_upload: receiving %d B over %.0f s", n, SLOW_UPLOAD_S)
        try:
            data = self.read_body(STILL_MAX + 1, slow=MODE["mode"] == "slow_upload")
        except (ConnectionError, OSError):
            self.log_message("PUT %s: the client dropped the connection (cancelled)", draft)
            return
        if data is not None and len(data) < n:
            self.log_message("PUT %s: %d of %d B before the client went away (cancelled)", draft, len(data), n)
            return
        if data is None or len(data) != n:
            return self.error(400, "bad_request", "short body")
        if MODE["mode"] == "drop_first_upload" and not d.get("dropped"):
            with LOCK:
                d["dropped"] = True
            return self.send_json(200, {"Key": "camera-drafts/" + path})
        with LOCK:
            d["data"] = data
            d["status"] = "uploaded"
            d["received"] = len(data)
        self.send_json(200, {"Key": "camera-drafts/" + path})

    def complete(self, draft):
        if not self.client_ok():
            return
        with LOCK:
            d = DRAFTS.get(draft)
        if not d:
            return self.error(404, "not_found")
        data = d.get("data")
        with LOCK:
            d["completes"] = d.get("completes", 0) + 1
        if d["status"] == "ready":  # idempotent
            return self.send_json(200, {"draftId": draft, "status": "ready", "rig": {"baselineMm": baseline_mm(data)}})

        def reject(code, reason=None, message=None):
            with LOCK:
                DRAFTS.pop(draft, None)  # the draft is deleted on failure
            self.error(422, code, reason, message=message)

        if data is None:
            return self.error(409, "not_uploaded")  # the draft stays: PUT, then complete again
        if len(data) != d["bytes"]:
            return reject("invalid", "size_mismatch", "got %d bytes, the draft said %d" % (len(data), d["bytes"]))
        if hashlib.sha256(data).hexdigest() != d["sha256"]:
            return reject("invalid", "hash_mismatch", "sha256 of the object differs from the draft's")
        if not data.startswith(b"\xff\xd8") or DXR_NS not in data[:200000]:
            return reject("not_ours")
        if calibration_present(data):
            # Not a gallery reason: the mock enforces the camera's own privacy rule (FORMAT.md 1.6).
            return reject("invalid", "calibration_present", "dxr:Calibration must not be uploaded")
        if MODE["mode"] == "portrait_refused":
            return reject("invalid", "unsupported_aspect", "side-by-side aspect below the floor")
        with LOCK:
            d["status"] = "ready"
        self.send_json(200, {"draftId": draft, "status": "ready", "rig": {"baselineMm": baseline_mm(data)}})


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=3000)
    ap.add_argument("--slow-upload-s", type=float, default=SLOW_UPLOAD_S, help="slow_upload: PUT body duration")
    a = ap.parse_args()
    globals()["SLOW_UPLOAD_S"] = a.slow_upload_s
    srv = ThreadingHTTPServer((a.host, a.port), Handler)
    print("mock gallery listening on http://%s:%d" % (a.host, srv.server_address[1]), flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass


if __name__ == "__main__":
    main()
