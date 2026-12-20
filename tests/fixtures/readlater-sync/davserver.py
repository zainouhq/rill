"""A small WebDAV server on loopback: the local stand-in for a user's WebDAV location in RILL-56.

It implements what the sync format uses (OPTIONS, PROPFIND Depth 0/1, GET, HEAD, PUT, DELETE,
MKCOL), strong ETags and the If-Match / If-None-Match preconditions, with Basic authentication.
Two switches imitate weaker servers:

    atomic_put=False           a PUT cut short leaves the bytes that arrived at the final name
    honor_preconditions=False  If-Match and If-None-Match are ignored

Real servers (Nextcloud, ownCloud, Apache mod_dav, nginx dav, rclone serve webdav, hosted
services) were not exercised; see the spec for what that leaves unverified.
"""

from __future__ import annotations

import base64
import hashlib
import os
import secrets
import threading
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from xml.sax.saxutils import escape


def etag_of(data: bytes) -> str:
    return '"' + hashlib.sha256(data).hexdigest()[:20] + '"'


class DavServer:
    def __init__(self, root: str, user: str = "rill-test", password: str = "test-only"):
        self.root = root
        self.credentials = "Basic " + base64.b64encode(f"{user}:{password}".encode()).decode()
        self.atomic_put = True
        self.honor_preconditions = True
        self.lock = threading.Lock()
        self.counts = {}
        self.active = 0
        self.idle = threading.Condition()
        os.makedirs(root, exist_ok=True)
        server = self

        class Handler(BaseHTTPRequestHandler):
            protocol_version = "HTTP/1.1"

            def log_message(self, *args):
                pass

            def handle_one_request(self):
                with server.idle:
                    server.active += 1
                try:
                    super().handle_one_request()
                finally:
                    with server.idle:
                        server.active -= 1
                        server.idle.notify_all()

            def _fs(self):
                path = urllib.parse.unquote(urllib.parse.urlsplit(self.path).path)
                parts = [p for p in path.split("/") if p]
                if any(p in (".", "..") for p in parts):
                    return None
                return os.path.join(server.root, *parts)

            def _reply(self, status, body=b"", headers=None):
                self.send_response(status)
                for k, v in (headers or {}).items():
                    self.send_header(k, v)
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                if self.command != "HEAD":
                    self.wfile.write(body)

            def _authorized(self):
                server.counts[self.command] = server.counts.get(self.command, 0) + 1
                if self.headers.get("Authorization") != server.credentials:
                    self._drain()
                    self._reply(401, headers={"WWW-Authenticate": 'Basic realm="rill-test"'})
                    return False
                return True

            def _drain(self):
                n = int(self.headers.get("Content-Length") or 0)
                if n:
                    self.rfile.read(n)

            def _current_etag(self, fs):
                try:
                    with open(fs, "rb") as f:
                        return etag_of(f.read())
                except (FileNotFoundError, IsADirectoryError):
                    return None

            def _precondition_failed(self, fs):
                if not server.honor_preconditions:
                    return False
                current = self._current_etag(fs)
                if_match = self.headers.get("If-Match")
                if_none = self.headers.get("If-None-Match")
                if if_match is not None and (current is None or (if_match != "*" and if_match != current)):
                    return True
                if if_none == "*" and current is not None:
                    return True
                return False

            def do_OPTIONS(self):
                if self._authorized():
                    self._reply(200, headers={"DAV": "1", "Allow": "OPTIONS, PROPFIND, GET, HEAD, PUT, DELETE, MKCOL"})

            def do_MKCOL(self):
                if not self._authorized():
                    return
                self._drain()
                fs = self._fs()
                if fs is None:
                    return self._reply(403)
                with server.lock:
                    if os.path.exists(fs):
                        return self._reply(405)
                    if not os.path.isdir(os.path.dirname(fs)):
                        return self._reply(409)
                    os.mkdir(fs)
                self._reply(201)

            def do_PROPFIND(self):
                if not self._authorized():
                    return
                self._drain()
                fs = self._fs()
                if fs is None or not os.path.exists(fs):
                    return self._reply(404)
                depth = self.headers.get("Depth", "1")
                base = urllib.parse.urlsplit(self.path).path
                entries = [(base, fs)]
                if os.path.isdir(fs) and depth != "0":
                    prefix = base if base.endswith("/") else base + "/"
                    for name in sorted(os.listdir(fs)):
                        entries.append((prefix + urllib.parse.quote(name), os.path.join(fs, name)))
                parts = ['<?xml version="1.0" encoding="utf-8"?><d:multistatus xmlns:d="DAV:">']
                for href, path in entries:
                    if os.path.isdir(path):
                        prop = "<d:resourcetype><d:collection/></d:resourcetype>"
                    else:
                        prop = f"<d:resourcetype/><d:getetag>{escape(self._current_etag(path) or '')}</d:getetag>" \
                               f"<d:getcontentlength>{os.path.getsize(path)}</d:getcontentlength>"
                    parts.append(f"<d:response><d:href>{escape(href)}</d:href><d:propstat><d:prop>{prop}</d:prop>"
                                 f"<d:status>HTTP/1.1 200 OK</d:status></d:propstat></d:response>")
                parts.append("</d:multistatus>")
                self._reply(207, "".join(parts).encode(), {"Content-Type": "application/xml; charset=utf-8"})

            def do_GET(self):
                if not self._authorized():
                    return
                fs = self._fs()
                if fs is None or not os.path.isfile(fs):
                    return self._reply(404)
                with open(fs, "rb") as f:
                    data = f.read()
                tag = etag_of(data)
                if self.headers.get("If-None-Match") == tag:
                    return self._reply(304, headers={"ETag": tag})
                self._reply(200, data, {"ETag": tag, "Content-Type": "application/json"})

            do_HEAD = do_GET

            def do_PUT(self):
                if not self._authorized():
                    return
                fs = self._fs()
                if fs is None or not os.path.isdir(os.path.dirname(fs)):
                    self._drain()
                    return self._reply(409)
                expected = int(self.headers.get("Content-Length") or 0)
                if server.atomic_put:
                    data = self.rfile.read(expected)
                    if len(data) < expected:
                        self.close_connection = True
                        return          # the client went away: nothing is stored
                    with server.lock:
                        if self._precondition_failed(fs):
                            return self._reply(412)
                        existed = os.path.exists(fs)
                        tmp = f"{fs}.{secrets.token_hex(4)}.upload"
                        with open(tmp, "wb") as f:
                            f.write(data)
                        os.replace(tmp, fs)
                else:
                    with server.lock:
                        if self._precondition_failed(fs):
                            self._drain()
                            return self._reply(412)
                        existed = os.path.exists(fs)
                        with open(fs, "wb") as f:       # streams into place, as a naive server would
                            remaining = expected
                            while remaining:
                                chunk = self.rfile.read(min(remaining, 4096))
                                if not chunk:
                                    break
                                f.write(chunk)
                                remaining -= len(chunk)
                    if remaining:
                        self.close_connection = True
                        return
                    with open(fs, "rb") as f:
                        data = f.read()
                self._reply(204 if existed else 201, headers={"ETag": etag_of(data)})

            def do_DELETE(self):
                if not self._authorized():
                    return
                self._drain()
                fs = self._fs()
                if fs is None or not os.path.exists(fs):
                    return self._reply(404)
                with server.lock:
                    if self._precondition_failed(fs):
                        return self._reply(412)
                    os.unlink(fs)
                self._reply(204)

        self.httpd = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        self.httpd.daemon_threads = True
        self.port = self.httpd.server_address[1]
        self.url = f"http://127.0.0.1:{self.port}/dav"
        os.makedirs(os.path.join(root, "dav"), exist_ok=True)
        self.thread = threading.Thread(target=self.httpd.serve_forever, daemon=True)

    def wait_for_file(self, path: str, size: int, timeout: float = 5.0):
        """Waits until a request thread has stored `size` bytes at `path` and gone idle."""
        fs = os.path.join(self.root, *path.strip("/").split("/"))
        with self.idle:
            ok = self.idle.wait_for(lambda: self.active == 0 and os.path.isfile(fs) and os.path.getsize(fs) == size,
                                    timeout)
        if not ok:
            raise TimeoutError(f"{path} did not reach {size} bytes")

    def __enter__(self):
        self.thread.start()
        return self

    def __exit__(self, *exc):
        self.httpd.shutdown()
        self.httpd.server_close()
