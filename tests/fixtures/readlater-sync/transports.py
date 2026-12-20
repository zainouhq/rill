"""The two transports RILL-56 compares, behind the five operations the sync format needs.

    list(dir)                     names in a directory (temporary and conflict files left out)
    get(path, if_none_match)      (bytes, etag), None when missing, "not-modified" for a matching etag
    create(path, data)            write a new file; False when the name already exists
    replace(path, data, etag)     write over a file only if it is still `etag` (None: only if missing)
    delete(path)

FolderTransport writes into a local directory that a synchronization tool (Syncthing, Nextcloud's
desktop client, Dropbox, iCloud Drive...) copies between devices. WebDavTransport talks to a WebDAV
collection with conditional requests. Neither the format nor the merge depends on which one runs.
"""

from __future__ import annotations

import base64
import http.client
import os
import secrets
import urllib.parse
import xml.etree.ElementTree as ET

from rlsync import AuthError, Conflict, Interrupted, SyncError  # noqa: F401 (errors of this interface)

CONFLICT_MARKERS = (".sync-conflict-", " (conflicted copy", "-conflict-")


class FolderTransport:
    def __init__(self, root: str):
        self.root = root
        self.requests = 0
        self.conflict_copies = []

    def _abs(self, path):
        return os.path.join(self.root, *path.split("/"))

    @staticmethod
    def _etag(st):
        return f"{st.st_mtime_ns:x}-{st.st_size:x}-{st.st_ino:x}"

    def ensure_dir(self, path):
        os.makedirs(self._abs(path), exist_ok=True)

    def list(self, path):
        self.requests += 1
        try:
            names = os.listdir(self._abs(path))
        except FileNotFoundError:
            return {}
        out = {}
        for name in names:
            if name.startswith("."):
                continue          # our own temporary files, and those of the synchronization tool
            if any(m in name for m in CONFLICT_MARKERS):
                self.conflict_copies.append(f"{path}/{name}")
                continue
            try:
                out[name] = self._etag(os.stat(self._abs(f"{path}/{name}")))
            except FileNotFoundError:
                pass
        return out

    def get(self, path, if_none_match=None):
        self.requests += 1
        try:
            with open(self._abs(path), "rb") as f:
                st = os.fstat(f.fileno())
                etag = self._etag(st)
                if if_none_match and if_none_match == etag:
                    return "not-modified"
                return f.read(), etag
        except FileNotFoundError:
            return None

    def _write_temp(self, path, data, interrupt_after_bytes=None):
        final = self._abs(path)
        tmp = os.path.join(os.path.dirname(final), f".{os.path.basename(final)}.{secrets.token_hex(4)}.tmp")
        with open(tmp, "wb") as f:
            if interrupt_after_bytes is not None:
                f.write(data[:interrupt_after_bytes])
                f.flush()
                raise Interrupted(f"stopped after {interrupt_after_bytes} of {len(data)} bytes of {path}")
            f.write(data)
            f.flush()
            os.fsync(f.fileno())
        return tmp, final

    def _sync_dir(self, final):
        fd = os.open(os.path.dirname(final), os.O_RDONLY)
        try:
            os.fsync(fd)
        finally:
            os.close(fd)

    def create(self, path, data, interrupt_after_bytes=None):
        self.requests += 1
        self.ensure_dir(os.path.dirname(path))
        tmp, final = self._write_temp(path, data, interrupt_after_bytes)
        try:
            os.link(tmp, final)          # atomic, and refuses an existing name
            self._sync_dir(final)
            return True
        except FileExistsError:
            return False
        finally:
            os.unlink(tmp)

    def replace(self, path, data, etag):
        self.requests += 1
        final = self._abs(path)
        try:
            current = self._etag(os.stat(final))
        except FileNotFoundError:
            current = None
        if current != etag:
            raise Conflict(f"{path} is {current}, expected {etag}")
        tmp, final = self._write_temp(path, data)
        os.replace(tmp, final)           # atomic on one filesystem
        self._sync_dir(final)
        return self._etag(os.stat(final))

    def delete(self, path):
        self.requests += 1
        try:
            os.unlink(self._abs(path))
        except FileNotFoundError:
            pass

    def remove_partials(self, path):
        try:
            for name in os.listdir(self._abs(path)):
                if name.startswith(".") and name.endswith(".tmp"):
                    os.unlink(self._abs(f"{path}/{name}"))
        except FileNotFoundError:
            pass


class WebDavTransport:
    """WebDAV class 1 with conditional requests: PROPFIND Depth 1, GET, PUT with If-Match or
    If-None-Match: *, DELETE and MKCOL. Basic authentication; TLS in production (plain HTTP only on
    loopback, as Rill already requires for Miniflux)."""

    def __init__(self, base_url: str, user: str, password: str):
        u = urllib.parse.urlsplit(base_url)
        if u.scheme != "https" and u.hostname not in ("127.0.0.1", "::1", "localhost"):
            raise SyncError("WebDAV needs https except on loopback")
        self.host, self.port, self.base = u.hostname, u.port, u.path.rstrip("/")
        self.https = u.scheme == "https"
        self.auth = "Basic " + base64.b64encode(f"{user}:{password}".encode()).decode()
        self.requests = 0
        self.conflict_copies = []
        self.made = set()           # collections known to exist

    def _url(self, path):
        return self.base + "/" + urllib.parse.quote(path)

    def _request(self, method, path, body=None, headers=None, interrupt_after_bytes=None):
        self.requests += 1
        cls = http.client.HTTPSConnection if self.https else http.client.HTTPConnection
        conn = cls(self.host, self.port, timeout=10)
        h = {"Authorization": self.auth, **(headers or {})}
        try:
            if interrupt_after_bytes is not None:
                conn.putrequest(method, self._url(path))
                for k, v in {**h, "Content-Length": str(len(body))}.items():
                    conn.putheader(k, v)
                conn.endheaders()
                conn.send(body[:interrupt_after_bytes])
                conn.sock.close()           # the connection drops mid-upload
                raise Interrupted(f"stopped after {interrupt_after_bytes} of {len(body)} bytes of {path}")
            conn.request(method, self._url(path), body=body, headers=h)
            resp = conn.getresponse()
            data = resp.read()
        except (OSError, http.client.HTTPException) as e:
            raise SyncError(f"{method} {path}: {e}") from None
        finally:
            conn.close()
        if resp.status == 401:
            raise AuthError(f"{method} {path}: unauthorized")
        return resp.status, resp.getheader("ETag"), data

    def ensure_dir(self, path):
        parts = path.split("/")
        for i in range(1, len(parts) + 1):
            sub = "/".join(parts[:i])
            if sub in self.made:
                continue
            status, _, _ = self._request("MKCOL", sub + "/")
            if status not in (201, 405):
                raise SyncError(f"MKCOL {path}: {status}")
            self.made.add(sub)

    def list(self, path):
        status, _, data = self._request("PROPFIND", path + "/", b'<?xml version="1.0"?><propfind xmlns="DAV:"><prop>'
                                        b'<getetag/><resourcetype/></prop></propfind>',
                                        {"Depth": "1", "Content-Type": "application/xml"})
        if status == 404:
            return {}
        if status != 207:
            raise SyncError(f"PROPFIND {path}: {status}")
        prefix = self._url(path).rstrip("/") + "/"
        out = {}
        try:
            responses = ET.fromstring(data).findall("{DAV:}response")
        except ET.ParseError as e:
            raise SyncError(f"PROPFIND {path}: not a multistatus body ({e})") from None
        for resp in responses:
            href = resp.findtext("{DAV:}href") or ""
            href = urllib.parse.urlsplit(href).path
            if not href.startswith(prefix):
                continue
            name = urllib.parse.unquote(href[len(prefix):].rstrip("/"))
            if not name or "/" in name or name.startswith("."):
                continue
            if any(m in name for m in CONFLICT_MARKERS):
                self.conflict_copies.append(f"{path}/{name}")
                continue
            out[name] = resp.findtext(".//{DAV:}getetag") or ""
        return out

    def get(self, path, if_none_match=None):
        status, etag, data = self._request("GET", path, headers={"If-None-Match": if_none_match} if if_none_match else None)
        if status == 304:
            return "not-modified"
        if status == 404:
            return None
        if status != 200:
            raise SyncError(f"GET {path}: {status}")
        return data, etag

    def create(self, path, data, interrupt_after_bytes=None):
        status, _, _ = self._request("PUT", path, data, {"If-None-Match": "*"}, interrupt_after_bytes)
        if status == 412:
            return False
        if status not in (200, 201, 204):
            raise SyncError(f"PUT {path}: {status}")
        return True

    def replace(self, path, data, etag):
        status, new_etag, _ = self._request("PUT", path, data, {"If-Match": etag} if etag else {"If-None-Match": "*"})
        if status == 412:
            raise Conflict(f"PUT {path}: precondition failed")
        if status not in (200, 201, 204):
            raise SyncError(f"PUT {path}: {status}")
        return new_etag

    def delete(self, path):
        status, _, _ = self._request("DELETE", path)
        if status not in (200, 204, 404):
            raise SyncError(f"DELETE {path}: {status}")

    def remove_partials(self, path):
        pass          # a PUT is all or nothing on an atomic server; a truncated one is replaced on retry
