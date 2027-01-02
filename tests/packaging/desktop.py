"""A private X server, a loopback website and a Rill window on them, for checking a packaged Rill as a user would.

Keys and clicks go through the X server. What the window shows is read from its framebuffer: each page of the
website carries an image of one plain color, so the color on screen says which text is on screen.
Needs Xvfb and xdotool. Everything lives in a temporary directory and nothing leaves the machine.
"""
import array
import os
import signal
import sqlite3
import struct
import subprocess
import threading
import time
import zlib
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# The library in tests/fixtures/library names this port, so its feeds and saved pages stay reachable.
PORT = 18765
SITE = f'http://127.0.0.1:{PORT}'
WIDTH, HEIGHT = 1280, 800
FEED_COLOR, PAGE_COLOR = 0x00C040, 0xC000C0     # the image in a feed's own text and the one on the full page
POSTS = {'tides': 'Reading the tide tables', 'lamps': 'How the harbor lamps were lit', 'ropes': 'Splicing old rope'}


def png(width, height, rows):
    def chunk(kind, data):
        return struct.pack('>I', len(data)) + kind + data + struct.pack('>I', zlib.crc32(kind + data))
    return (b'\x89PNG\r\n\x1a\n' + chunk(b'IHDR', struct.pack('>IIBBBBB', width, height, 8, 2, 0, 0, 0))
            + chunk(b'IDAT', zlib.compress(rows)) + chunk(b'IEND', b''))


def swatch(color):
    return png(320, 160, (b'\0' + color.to_bytes(3, 'big') * 320) * 160)


def feed(name, slugs):
    items = ''.join(
        f'<item><title>{POSTS[s]}</title><link>{SITE}/post/{s}</link><guid>{name}-{s}</guid>'
        f'<pubDate>Mon, 01 Jan 2024 0{i}:00:00 GMT</pubDate>'
        f'<description>&lt;p&gt;Only the opening of {s}.&lt;/p&gt;&lt;img src="{SITE}/feed.png"&gt;</description></item>'
        for i, s in enumerate(slugs, 1))
    return f'<rss version="2.0"><channel><title>{name}</title><link>{SITE}/</link>{items}</channel></rss>'


def page(slug):
    text = '<p>The keeper wrote every reading of the water in a ledger and compared it with the year before.</p>' * 8
    return (f'<html><head><title>{POSTS[slug]}</title></head><body><nav><a href="/">Home</a></nav><article>'
            f'<h1>{POSTS[slug]}</h1><p><img src="{SITE}/page.png"></p>{text}</article></body></html>')


class Site(BaseHTTPRequestHandler):
    def log_message(self, *args):
        pass

    def do_GET(self):
        body = {'/coast.xml': lambda: (feed('Coast', ['tides', 'lamps']), 'application/rss+xml'),
                '/ropes.xml': lambda: (feed('Ropes', ['ropes']), 'application/rss+xml'),
                '/feed.png': lambda: (swatch(FEED_COLOR), 'image/png'),
                '/page.png': lambda: (swatch(PAGE_COLOR), 'image/png'),
                **{f'/post/{s}': lambda s=s: (page(s), 'text/html; charset=utf-8') for s in POSTS}}.get(self.path)
        data, kind = body() if body else ('Not found', 'text/plain')
        data = data if isinstance(data, bytes) else data.encode()
        self.send_response(200 if body else 404)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(data)))
        self.end_headers()
        self.wfile.write(data)


OPML = (f'<opml version="2.0"><body><outline text="Harbor"><outline text="Coast" xmlUrl="{SITE}/coast.xml"/></outline>'
        f'<outline text="Ropes" xmlUrl="{SITE}/ropes.xml"/></body></opml>')


def until(what, check, timeout=90):
    """Waits for check() to be true: the runner is slow, so only the deadline is generous."""
    deadline = time.monotonic() + timeout
    while True:
        value = check()
        if value:
            return value
        if time.monotonic() > deadline:
            raise AssertionError(f'gave up waiting for {what}')
        time.sleep(0.2)


class Desktop:
    def __init__(self, work, display=':97'):
        self.work, self.display = work, display
        self.server = ThreadingHTTPServer(('127.0.0.1', PORT), Site)
        threading.Thread(target=self.server.serve_forever, daemon=True).start()
        self.xvfb = subprocess.Popen(['Xvfb', display, '-screen', '0', f'{WIDTH}x{HEIGHT}x24', '-fbdir', work,
                                      '-nolisten', 'tcp'], stderr=subprocess.DEVNULL)
        self.env = {k: v for k, v in os.environ.items()
                    if k not in ('WAYLAND_DISPLAY', 'QT_QPA_PLATFORM', 'OMARCHY_LOOK_SCREENSHOT', 'DBUS_SESSION_BUS_ADDRESS')}
        self.env['DISPLAY'] = display
        # A profile of its own. Feeds are fetched only on request, and read articles stay however old they are.
        for name in ('HOME', 'XDG_CONFIG_HOME', 'XDG_DATA_HOME', 'XDG_CACHE_HOME', 'XDG_STATE_HOME', 'XDG_RUNTIME_DIR'):
            self.env[name] = os.path.join(work, name.lower())
            os.mkdir(self.env[name], 0o700)
        os.mkdir(os.path.join(self.env['XDG_CONFIG_HOME'], 'rill'))
        with open(os.path.join(self.env['XDG_CONFIG_HOME'], 'rill', 'rill.conf'), 'w') as f:
            f.write('[sync]\nrefreshIntervalMinutes=0\nretentionDays=0\n')
        # Chromium's sandbox needs a user namespace, which root and most containers do not get.
        if os.getuid() == 0 or subprocess.run(['unshare', '--user', '--pid', '--fork', 'true'], stderr=subprocess.DEVNULL).returncode:
            self.env['QTWEBENGINE_CHROMIUM_FLAGS'] = '--no-sandbox'
        print('desktop: Chromium runs', 'without' if 'QTWEBENGINE_CHROMIUM_FLAGS' in self.env else 'with', 'its sandbox', flush=True)
        until('the X server', lambda: self.xdotool('getdisplaygeometry', check=False).returncode == 0)

    def close(self):
        self.xvfb.terminate()
        self.xvfb.wait()
        self.server.shutdown()

    def xdotool(self, *args, check=True):
        return subprocess.run(['xdotool', *map(str, args)], env=self.env, capture_output=True, text=True, check=check)

    def key(self, *keys, pause=0.4):
        for k in keys:
            self.xdotool('key', '--clearmodifiers', k)
            time.sleep(pause)

    def window(self, title):
        return self.xdotool('search', '--onlyvisible', '--name', title, check=False).stdout.split()

    def pixels(self):
        with open(os.path.join(self.work, 'Xvfb_screen0'), 'rb') as f:
            data = f.read()
        header = struct.unpack('>25I', data[:100])
        size, stride, colors = header[0], header[12], header[19]
        assert header[11] == 32 and stride == WIDTH * 4, header
        start = size + colors * 12
        return data[start:start + stride * HEIGHT]

    def shows(self, color, atleast=2000):
        values = array.array('I', self.pixels())       # little-endian xRGB
        return values.count(color) + values.count(color | 0xFF000000) >= atleast

    def save_screen(self, path):
        data = self.pixels()
        rgb = bytearray(WIDTH * HEIGHT * 3)
        rgb[0::3], rgb[1::3], rgb[2::3] = data[2::4], data[1::4], data[0::4]
        rows = b''.join(b'\0' + rgb[y * WIDTH * 3:(y + 1) * WIDTH * 3] for y in range(HEIGHT))
        with open(path, 'wb') as f:
            f.write(png(WIDTH, HEIGHT, rows))


class Rill:
    """The packaged app on one library, with its settings and caches in the desktop's directory."""

    def __init__(self, desktop, app, db):
        self.desktop, self.app, self.db = desktop, app, db
        self.window = None

    def run(self, *args):
        p = subprocess.run([self.app, *args, '--db', self.db], env=self.desktop.env, capture_output=True, text=True, timeout=240)
        assert p.returncode == 0, (args, p)
        return p.stdout

    def visible(self):
        return self.desktop.xdotool('search', '--onlyvisible', '--class', 'rill', check=False).stdout.split()

    def open(self):
        self.window = subprocess.Popen([self.app, '--db', self.db], env=self.desktop.env, start_new_session=True)

        def mapped():
            assert self.window.poll() is None, f'Rill exited with {self.window.returncode} instead of opening a window'
            return self.visible()
        found = until('the Rill window', mapped)[-1]
        # There is no window manager to place or focus it.
        self.desktop.xdotool('windowmove', found, 0, 0, 'windowsize', found, WIDTH, HEIGHT, 'windowfocus', found)
        time.sleep(2)

    def close(self):
        """Ends the window as a session logout does, and leaves nothing of it behind."""
        assert self.window.poll() is None, f'Rill exited with {self.window.returncode} while in use'
        os.killpg(self.window.pid, signal.SIGTERM)
        self.window.wait(timeout=60)
        # The AppImage's own process ends before the app it started, and the next open() must not find that window.
        until('the Rill window to go', lambda: not self.visible())
        self.window = None

    def kill(self):
        if self.window and self.window.poll() is None:
            os.killpg(self.window.pid, signal.SIGKILL)
            self.window.wait()

    def query(self, sql, *args):
        db = sqlite3.connect(f'file:{self.db}?mode=ro', uri=True)
        try:
            return db.execute(sql, args).fetchall()
        finally:
            db.close()
