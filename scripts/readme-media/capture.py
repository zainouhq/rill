#!/usr/bin/env python3
"""Takes the pictures and the recording for the README: capture.py RILL OUT_DIR [NAME...], in the container that
scripts/readme-media.sh starts.

Rill runs under Hyprland, as on Omarchy, on an output that exists only in memory. Keys go through Hyprland's virtual
keyboard. The library, the FreshRSS accounts and the pages come from site_content.py.
"""
import io
import json
import os
import shutil
import signal
import subprocess
import sys
import tempfile
import threading
import time
from concurrent.futures import ThreadPoolExecutor

from PIL import Image, ImageDraw, ImageFont

import site_content as site

TOKYO_NIGHT = '''mode = "dark"
accent = "#7aa2f7"
background = "#1a1b26"
dark_background = "#13141c"
darker_background = "#0e0e14"
lighter_background = "#24283b"
foreground = "#a9b1d6"
dark_foreground = "#565f89"
light_foreground = "#b4bee6"
bright_foreground = "#c0caf5"
red = "#f7768e"
yellow = "#e0af68"
green = "#9ece6a"
blue = "#7aa2f7"
'''
FLEXOKI_LIGHT = '''mode = "light"
accent = "#205EA6"
background = "#FFFCF0"
dark_background = "#f2efe4"
darker_background = "#e5e2d8"
lighter_background = "#E6E4D9"
foreground = "#100F0F"
dark_foreground = "#878580"
light_foreground = "#403E3C"
bright_foreground = "#100F0F"
red = "#D14D41"
yellow = "#D0A215"
green = "#879A39"
blue = "#205EA6"
'''
HYPRLAND = '''
hl.monitor({{ output = "WAYLAND-1", mode = "preferred", position = "4000x0", scale = 1 }})
hl.monitor({{ output = "SAMPLE", mode = "{pixels}@60", position = "0x0", scale = {scale} }})
hl.config({{
    general = {{ gaps_in = 0, gaps_out = 0, border_size = {border}, col = {{ active_border = "rgb(7aa2f7)", inactive_border = "rgb(414868)" }} }},
    decoration = {{ rounding = {border} * 4, shadow = {{ enabled = {border} > 0, range = 24 }}, blur = {{ enabled = false }} }},
    animations = {{ enabled = false }},
    cursor = {{ invisible = true }},
    misc = {{ disable_watchdog_warning = true, disable_hyprland_logo = true, focus_on_activate = true, disable_splash_rendering = true, background_color = "rgb(2b3047)" }},
    ecosystem = {{ no_update_news = true, no_donation_nag = true }},
}})
hl.window_rule({{ name = "reader", match = {{ class = "^(rill)$" }}, {rule} }})
'''


def until(what, check, timeout=15):
    deadline = time.monotonic() + timeout
    while not (value := check()):
        if time.monotonic() > deadline:
            raise AssertionError(f'gave up waiting for {what}: {value!r}')
        time.sleep(0.1)
    return value


class Desktop:
    """A profile of its own, copied from `profile` if given, and a Hyprland with one output of `size` at `scale`."""

    def __init__(self, work, app, theme, size, scale, rule='float = false', border=0, text=12, profile=None):
        self.work, self.app, self.size = work, app, size
        self.home = os.path.join(work, 'home')
        if profile:
            shutil.copytree(profile, self.home)
        runtime = tempfile.mkdtemp()      # Hyprland's socket in it has a long name, and a socket's path has a limit
        self.env = {'PATH': '/usr/bin', 'LANG': 'C.UTF-8', 'TZ': 'UTC', 'HOME': self.home, 'XDG_RUNTIME_DIR': runtime,
                    'XDG_CURRENT_DESKTOP': 'Hyprland', 'XDG_SESSION_TYPE': 'wayland', 'QT_FORCE_STDERR_LOGGING': '1'}
        # Chromium's sandbox needs a user namespace, which most containers do not get.
        if subprocess.run(['unshare', '--user', '--pid', '--fork', 'true'], stderr=subprocess.DEVNULL).returncode:
            self.env['QTWEBENGINE_CHROMIUM_FLAGS'] = '--no-sandbox'
        self.write('.local/state/omarchy/current/theme/colors.toml', theme)
        self.write('.local/state/omarchy/current/theme/shell.toml', f'[font]\nbase-size = {text}\n')
        self.write('.config/mimeapps.list', '[Default Applications]\nx-scheme-handler/http=chromium.desktop\n')
        self.write('.config/chromium-flags.conf', '--no-first-run\n--no-default-browser-check\n--password-store=basic\n--ozone-platform=wayland\n'
                   '--disable-sync\n' + ('--no-sandbox\n--test-type\n' if 'QTWEBENGINE_CHROMIUM_FLAGS' in self.env else ''))
        self.write('hyprland.lua', HYPRLAND.format(pixels=f'{round(size[0] * scale)}x{round(size[1] * scale)}', scale=scale, border=border, rule=rule))
        self.log = open(os.path.join(work, 'log'), 'w')
        self.processes = []
        # Hyprland needs a Wayland session or a graphics card of its own to start in: a Mutter without a monitor is the former.
        self.start('dbus-run-session', '--', 'mutter', '--headless', '--wayland', '--no-x11', '--virtual-monitor', '1280x800', '--wayland-display', 'outer')
        until('Mutter', lambda: os.path.exists(os.path.join(runtime, 'outer')))
        self.start('Hyprland', '-c', os.path.join(self.home, 'hyprland.lua'), WAYLAND_DISPLAY='outer')
        until('Hyprland', lambda: os.path.isdir(os.path.join(runtime, 'hypr')) and os.listdir(os.path.join(runtime, 'hypr')))
        self.env['HYPRLAND_INSTANCE_SIGNATURE'], = os.listdir(os.path.join(runtime, 'hypr'))
        self.env['WAYLAND_DISPLAY'] = until('its display', lambda: next((n for n in os.listdir(runtime) if n.startswith('wayland-') and '.' not in n), None))
        until('its socket', lambda: self.call('hyprctl', 'monitors', check=False).returncode == 0)
        self.call('hyprctl', 'output', 'create', 'headless', 'SAMPLE')
        until('the output', lambda: any(m['name'] == 'SAMPLE' for m in json.loads(self.call('hyprctl', '-j', 'monitors').stdout)))
        self.call('hyprctl', 'dispatch', 'hl.dsp.focus({ monitor = "SAMPLE" })')
        # Without a keyboard that stays, the window would lose the focus after every key.
        self.start('wtype', '-s', '3600000')
        errors = self.call('hyprctl', 'configerrors').stdout.strip()
        assert not errors or 'no errors' in errors.lower(), errors

    def write(self, name, text):
        path = os.path.join(self.home, name)
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, 'w') as f:
            f.write(text)

    def start(self, *args, **env):
        self.processes.append(subprocess.Popen(args, env=self.env | env, stdout=self.log, stderr=self.log, cwd='/', start_new_session=True))
        return self.processes[-1]

    def call(self, *args, check=True):
        return subprocess.run(args, env=self.env, capture_output=True, text=True, check=check, cwd='/')

    def rill(self, *args):
        return self.call(self.app, *args, '--db', os.path.join(self.home, 'sample.db')).stdout

    def open(self):
        self.start(self.app, '--db', os.path.join(self.home, 'sample.db'))
        until('the reader window', lambda: self.clients('rill'))
        time.sleep(3)

    def clients(self, name):
        return [c for c in json.loads(self.call('hyprctl', '-j', 'clients').stdout) if name in c['class'].lower()]

    def focused(self):
        return json.loads(self.call('hyprctl', '-j', 'activewindow').stdout or '{}').get('class', '')

    def key(self, *keys, pause=0.5):
        for key in keys:
            *held, name = key.split('+') if len(key) > 1 else [key]
            self.call('wtype', *(a for h in held for a in ('-M', h)), '-k', name, *(a for h in held for a in ('-m', h)))
            time.sleep(pause)

    def type(self, text):
        self.call('wtype', '-d', '15', text)
        time.sleep(0.2)

    def grab(self):
        data = subprocess.run(['grim', '-o', 'SAMPLE', '-t', 'ppm', '-'], env=self.env, capture_output=True, check=True).stdout
        return Image.open(io.BytesIO(data)).convert('RGB')

    def close(self):
        for p in reversed(self.processes):
            if p.poll() is None:
                os.killpg(p.pid, signal.SIGTERM)
        for p in self.processes:
            try:
                p.wait(5)
            except subprocess.TimeoutExpired:
                os.killpg(p.pid, signal.SIGKILL)
        self.log.close()


def sample_library(work, app):
    """A profile with the local feeds, two FreshRSS accounts and a few starred articles. Returns its folder."""
    d = Desktop(work, app, TOKYO_NIGHT, (1280, 800), 1)
    try:
        # Feeds are fetched when asked, and the list shows read articles too.
        d.write('.config/rill/rill.conf', '[sync]\nrefreshIntervalMinutes=0\nretentionDays=0\n\n[ui]\nviewMode=0\n')
        d.open()
        d.key('Tab', 'Tab', 'Return')                # Connect account, on the first screen
        for number, (host, (name, user, password, _)) in enumerate(site.FRESHRSS.items(), 1):
            if number > 1:
                d.key('Tab', 'Tab', 'Tab', 'Return')  # Add another account, in Settings
            d.key('Return')                          # FreshRSS
            d.key('shift+Tab')
            d.type(name)
            for value in (f'http://{host}', user, password):
                d.key('Tab', 'ctrl+a')
                d.type(value)
            d.key('Return', pause=2)                 # Test, then save
            d.key('Return', pause=3)
            accounts = json.loads(d.rill('accounts', '--json'))['items']
            assert [a['name'] for a in accounts if a['kind'] == 'freshrss'] == [f[0] for f in site.FRESHRSS.values()][:number], accounts
        d.write('feeds.opml', site.opml())
        d.rill('import', os.path.join(d.home, 'feeds.opml'))
        d.rill('refresh')
        articles = json.loads(d.rill('articles', '--json'))['items']
        ids = {a['title']: a['id'] for a in articles if a['publishedAt'] < time.time() - site.DAY}
        d.rill('read', *ids.values())
        d.rill('star', ids['Notes from the owl hour'], ids['Plum cake, the unhurried version'])
        d.key('Escape', pause=2)
    finally:
        d.close()
    return d.home


def light(work, app, out, profile):
    d = Desktop(work, app, FLEXOKI_LIGHT, (1240, 820), 2, text=13, profile=profile)
    try:
        d.open()
        d.key('j', 't', pause=2)
        save(d.grab(), out, 'light')
    finally:
        d.close()


def dark(work, app, out, profile):
    d = Desktop(work, app, TOKYO_NIGHT, (1240, 820), 2, text=13, profile=profile)
    try:
        d.open()
        d.key('j', 'j', 'j', 't', pause=2)     # the boardwalk
        d.key('Left', 'Left', pause=1)
        save(d.grab(), out, 'dark')
    finally:
        d.close()


def narrow(work, app, out, profile):
    """The two panes of a narrow window side by side: the list, then the article."""
    d = Desktop(work, app, TOKYO_NIGHT, (480, 800), 2, profile=profile)
    try:
        d.open()
        d.key('j', pause=2)
        d.key('t', pause=2)
        article = d.grab()
        d.key('Escape', pause=2)
        panes, gap = (d.grab(), article), 48
        both = Image.new('RGBA', (sum(p.width for p in panes) + gap, article.height), (0, 0, 0, 0))
        both.paste(panes[0], (0, 0))
        both.paste(panes[1], (panes[0].width + gap, 0))
        save(both, out, 'narrow')
    finally:
        d.close()


def save(image, out, name):
    image.save(os.path.join(out, name + '.webp'), quality=88, method=6)


BAND = 104      # height of the caption under the recording


def recording(work, app, out, profile):
    """Every key on camera goes to the window. What the screen shows is grabbed all along, with the caption of the moment."""
    size, scale = (1120, 688), 1.25
    d = Desktop(work, app, TOKYO_NIGHT, size, scale, border=2, text=14, profile=profile,
                rule='float = true, size = {940, 630}, move = {24, 46}')      # below the browser's tabs
    frames, caption, stop = [], [('', '')], threading.Event()

    def film():
        while not stop.is_set():
            at = time.monotonic()
            frames.append((at, d.grab(), caption[0]))
            time.sleep(max(0, 1 / 15 - (time.monotonic() - at)))
    camera = threading.Thread(target=film)

    def step(key, text, seconds, press=True):
        caption[0] = (key, text)
        time.sleep(0.6)      # read the key before it acts
        if press:
            d.key({'→': 'Right', '←': 'Left'}.get(key, key.lower()), pause=0)
        time.sleep(seconds)
    try:
        # The browser is open already, on another page, as it usually is.
        d.start('xdg-open', 'http://quillport.example/small-server')
        until('the browser', lambda: d.clients('chrom'))
        time.sleep(3)
        d.open()
        camera.start()
        step('', 'Reading feeds without the mouse', 1.6, press=False)
        step('J', 'Next article', 1.2)
        step('J', 'And the one after it', 1.2)
        step('K', 'Previous article', 1.6)
        step('T', 'Reader View: the full article', 3)
        step('→', 'The article’s web page, inside Rill', 3)
        step('←', 'Back to the article', 1)
        step('L', 'Save it to Read Later', 2.4)
        step('B', 'Open it in the browser behind Rill', 3.6)
        assert d.focused() == 'rill', d.focused()
        step('J', 'Rill still has the keyboard', 2.4)
        stop.set()
        camera.join()
    finally:
        stop.set()
        d.close()
    print('recorded', time.strftime('%T'), flush=True)
    pack(frames, os.path.join(out, 'workflow.webp'), work)


def pack(frames, path, work):
    """One picture per change of the screen or caption, each shown for as long as it lasted."""
    big = ImageFont.truetype('/usr/share/fonts/liberation/LiberationSans-Bold.ttf', 44)
    small = ImageFont.truetype('/usr/share/fonts/liberation/LiberationSans-Regular.ttf', 44)
    kept = []
    for at, screen, (key, text) in frames:
        content = (screen.tobytes(), key, text)
        if not kept or kept[-1][1] != content:
            kept.append((at, content, screen))
    print(f'{len(kept)} pictures from {len(frames)} grabs, {frames[-1][0] - frames[0][0]:.1f} s', flush=True)
    command = ['img2webp', '-loop', '0']
    for i, (at, (_, key, text), screen) in enumerate(kept):
        width, height = screen.size
        picture = Image.new('RGB', (width, height + BAND), '#0e0e14')
        picture.paste(screen, (0, 0))
        draw = ImageDraw.Draw(picture)
        x, middle = 32, height + BAND // 2
        if key:
            draw.rounded_rectangle((x, middle - 34, x + 68, middle + 34), 12, '#24283b', '#7aa2f7', 3)
            if key in '→←':     # drawn, so that it does not depend on a font
                tip, tail = (x + 52, x + 16) if key == '→' else (x + 16, x + 52)
                back = tip + (-14 if key == '→' else 14)
                draw.line((tail, middle, tip, middle), '#ffffff', 6)
                draw.line((back, middle - 14, tip, middle, back, middle + 14), '#ffffff', 6, joint='curve')
            else:
                draw.text((x + 34, middle), key, '#ffffff', big, 'mm')
            x += 96
        draw.text((x, middle), text, '#e6e9f5', small, 'lm')
        name = os.path.join(work, f'{i:04}.png')
        picture.save(name, compress_level=1)
        until_next = (kept[i + 1][0] if i + 1 < len(kept) else frames[-1][0] + 1.5) - at
        command += ['-lossy', '-q', '92',     # below that, a faint trace of the last picture stays
                     '-m', '4', '-d', str(max(20, round(until_next * 1000))), name]
    subprocess.run([*command, '-o', path], check=True, stdout=subprocess.DEVNULL)


SCENES = {f.__name__: f for f in (light, dark, narrow, recording)}


def main(app, out, *names):
    if unknown := set(names) - set(SCENES):
        sys.exit(f'{", ".join(unknown)}: not one of {", ".join(SCENES)}')
    site.serve()
    wanted = [n for n in SCENES if not names or n in names]
    with tempfile.TemporaryDirectory() as work:
        def folder(name):
            os.mkdir(os.path.join(work, name))
            return os.path.join(work, name)
        profile = sample_library(folder('library'), app)
        def take(name):
            place = folder(name)
            try:
                SCENES[name](place, app, out, profile)
            except BaseException:
                shutil.copy(os.path.join(place, 'log'), os.path.join(out, name + '.log'))
                raise
        # The recording runs in real time, so nothing else runs beside it.
        with ThreadPoolExecutor() as pool:
            list(pool.map(take, [n for n in wanted if n != 'recording']))
        if 'recording' in wanted:
            take('recording')


if __name__ == '__main__':
    main(*sys.argv[1:])
