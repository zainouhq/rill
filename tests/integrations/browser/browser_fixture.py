"""What the browser tests share: a throwaway HOME and library, a local web server, and Rill's host
registered with install.sh as a user would, but against this build of Rill and that library."""
import json
import os
import shutil
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import unquote, urlsplit

SKIP = 77
CHROMIUM_ID = 'defnchfghchileojeakfgljbkcclmgco'
FIREFOX_ID = 'save-tab@rill.zainouhq'

ARTICLE = ('<html><head><title>{title}</title></head><body><article><h1>{title}</h1>'
           + '<p>{title}: the reader kept this paragraph about tidal patterns along the northern coast.</p>' * 12
           + '</article></body></html>')


def processes_naming(text):
    """The command lines on this computer that contain `text`, as any user can list them with ps."""
    found = []
    for path in Path('/proc').glob('[0-9]*/cmdline'):
        try:
            arguments = path.read_bytes().replace(b'\0', b' ').decode(errors='replace').strip()
        except OSError:   # it ended meanwhile
            continue
        if text in arguments:
            found.append(arguments)
    return found


class Handler(BaseHTTPRequestHandler):
    delays = {}
    listed = {}   # path: the command lines that named it while the page was being fetched

    def log_message(self, *args):
        pass

    def do_GET(self):
        path = unquote(urlsplit(self.path).path)
        if path in self.delays:   # a page only this test asks for, and Rill's fetch of it
            self.listed.setdefault(path, []).append(processes_naming(f':{self.server.server_port}{path}'))
        time.sleep(self.delays.get(path, 0))
        missing = path == '/missing'   # a page without text to extract
        body = b'' if missing else ARTICLE.format(title=path.strip('/') or 'Home').encode()
        self.send_response(404 if missing else 200)
        self.send_header('Content-Type', 'text/html; charset=utf-8')
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        self.wfile.write(body)


class Fixture:
    def __init__(self, source, rill, host):
        self.source, self.rill, self.host = Path(source), Path(rill), Path(host)
        # Short, under /tmp: Rill's lock socket lives beside the library.
        self.root = Path(tempfile.mkdtemp(prefix='rill-browser-', dir='/tmp'))
        self.home = self.root / 'home'
        self.env = {k: v for k, v in os.environ.items()
                    if k not in ('DISPLAY', 'WAYLAND_DISPLAY', 'QT_QPA_PLATFORM', 'QT_QPA_PLATFORMTHEME', 'APPIMAGE')}
        self.env.update(HOME=str(self.home), XDG_CONFIG_HOME=str(self.home / '.config'),
                        XDG_DATA_HOME=str(self.home / '.local/share'), XDG_CACHE_HOME=str(self.home / '.cache'),
                        XDG_RUNTIME_DIR=str(self.root / 'run'))
        (self.root / 'run').mkdir(mode=0o700, parents=True)
        self.home.mkdir()
        self.db = self.root / 'library.db'
        self.launches = self.root / 'launches'
        self.server = None
        self.start_server()

    # The library, as `rill --import` creates it: Local and an empty Read Later.
    def create_library(self):
        opml = self.source / 'tests/fixtures/opml/nested.opml'
        subprocess.run([self.rill, '--db', self.db, '--import', opml], env=self.env, check=True,
                       stdout=subprocess.DEVNULL, timeout=120)

    def start_server(self, port=0):
        self.server = ThreadingHTTPServer(('127.0.0.1', port), Handler)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.port = self.server.server_port

    def stop_server(self):
        self.server.shutdown()
        self.server.server_close()

    def url(self, path, host='127.0.0.1'):
        return f'http://{host}:{self.port}{path}'

    # Registers the host with install.sh. The host is wrapped so that every launch is counted.
    def install(self, browser, rill=None, host=None):
        counting = self.root / 'counting-host'
        counting.write_text(f'#!/bin/sh\necho launched >> "{self.launches}"\nexec "{self.host}" "$@"\n')
        counting.chmod(0o755)
        counting = host or counting
        script = self.source / 'integrations/browser/host/install.sh'
        subprocess.run(['bash', script, '--host', counting, '--rill', rill or self.rill, '--db', self.db,
                        '--browser', browser], env=self.env, check=True, stdout=subprocess.DEVNULL)

    def uninstall(self):
        script = self.source / 'integrations/browser/host/install.sh'
        subprocess.run(['bash', script, '--uninstall'], env=self.env, check=True, stdout=subprocess.DEVNULL)

    def launch_count(self):
        return len(self.launches.read_text().splitlines()) if self.launches.exists() else 0

    # Read Later as Rill's command line lists it, and the stored addresses, which it leaves out.
    def saved(self):
        out = subprocess.run([self.rill, 'articles', '--scope', 'read-later', '--db', self.db, '--json'],
                             env=self.env, check=True, capture_output=True, timeout=60).stdout
        return json.loads(out)['items']

    def saved_urls(self):
        db = sqlite3.connect(f'file:{self.db}?mode=ro', uri=True)
        try:
            return {row[0]: row[1] for row in db.execute(
                "SELECT a.id, a.guid FROM articles a JOIN feeds f ON f.id = a.feed_id "
                "JOIN accounts c ON c.id = f.account_id WHERE c.kind = 'readlater'")}
        finally:
            db.close()

    def article(self, article_id):
        out = subprocess.run([self.rill, 'article', str(article_id), '--db', self.db, '--json'],
                             env=self.env, check=True, capture_output=True, timeout=60).stdout
        return json.loads(out)['item']

    def close(self):
        try:
            self.stop_server()
        except Exception:
            pass
        shutil.rmtree(self.root, ignore_errors=True)


def system_hosts(*paths):
    """Rill's package registers its host for all users. A browser then finds it whenever a user has none, so
    the tests cannot show a missing host, and must not start that installed host and Rill."""
    return [p for p in paths if Path(p, 'org.rill.browser_host.json').exists()]


class Checks:
    def __init__(self):
        self.failed = 0

    def skip(self, name, reason):
        print(f'SKIP {name}: {reason}', flush=True)

    def check(self, name, condition, detail=''):
        print(('PASS ' if condition else 'FAIL ') + name + ('' if condition else f': {detail}'), flush=True)
        if not condition:
            self.failed += 1
        return condition

    def done(self):
        print(f'DONE {self.failed} failed', flush=True)
        sys.exit(1 if self.failed else 0)


def wait_for(predicate, timeout, interval=0.25):
    deadline = time.monotonic() + timeout
    while True:
        value = predicate()
        if value or time.monotonic() > deadline:
            return value
        time.sleep(interval)
