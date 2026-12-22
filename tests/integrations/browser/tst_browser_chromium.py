"""Save tabs from a real Chromium with a fresh profile, through the extension's toolbar action, the host that
install.sh registers and this build of Rill. Chromium runs headless and is driven over its DevTools pipe;
Extensions.triggerAction is the toolbar click, which is what grants the extension the tab's address.
Usage: tst_browser_chromium.py SOURCE_DIR RILL HOST. Skips (77) without Chromium; set RILL_TEST_CHROMIUM to
choose the browser."""
import fcntl
import json
import os
import shutil
import subprocess
import sys
import threading
import time
from pathlib import Path

sys.dont_write_bytecode = True   # keep the source tree clean
sys.path.insert(0, str(Path(__file__).resolve().parent))
from browser_fixture import CHROMIUM_ID, SKIP, Checks, Fixture, system_hosts, wait_for  # noqa: E402


class Chromium:
    def __init__(self, binary, fixture):
        # The profile folder install.sh registers for: Chromium looks for a user's hosts in it.
        profile = Path(fixture.env['XDG_CONFIG_HOME']) / 'chromium'
        profile.mkdir(parents=True, exist_ok=True)
        to_browser_r, self.to_browser = os.pipe()
        self.from_browser, from_browser_w = os.pipe()
        # The browser reads commands from fd 3 and writes replies to fd 4. Move both ends out of the way
        # first, so that placing one cannot overwrite the other.
        high = [fcntl.fcntl(fd, fcntl.F_DUPFD, 100) for fd in (to_browser_r, from_browser_w)]

        def pipes():
            os.dup2(high[0], 3)
            os.dup2(high[1], 4)

        self.process = subprocess.Popen(
            [binary, '--headless', '--remote-debugging-pipe', '--enable-unsafe-extension-debugging',
             f'--user-data-dir={profile}', '--no-first-run', '--no-default-browser-check', '--disable-gpu',
             '--disable-background-networking', '--disable-sync', '--password-store=basic', 'about:blank'],
            env=fixture.env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
            preexec_fn=pipes, pass_fds=(3, 4))
        for fd in [to_browser_r, from_browser_w, *high]:
            os.close(fd)
        self.next_id = 0
        self.buffer = b''
        self.replies = {}
        self.lock = threading.Lock()
        threading.Thread(target=self._read, daemon=True).start()
        self.known_tabs = {t['targetId'] for t in self.targets('tab')}

    def _read(self):
        while True:
            chunk = os.read(self.from_browser, 65536)
            if not chunk:
                return
            self.buffer += chunk
            while b'\0' in self.buffer:
                message, self.buffer = self.buffer.split(b'\0', 1)
                data = json.loads(message)
                if 'id' in data:
                    with self.lock:
                        self.replies[data['id']] = data

    def send(self, method, params=None, session=None, timeout=60):
        self.next_id += 1
        message = {'id': self.next_id, 'method': method, 'params': params or {}}
        if session:
            message['sessionId'] = session
        os.write(self.to_browser, json.dumps(message).encode() + b'\0')
        reply = wait_for(lambda: self.replies.get(self.next_id), timeout, 0.02)
        if not reply:
            raise TimeoutError(method)
        if 'error' in reply:
            raise RuntimeError(f'{method}: {reply["error"]}')
        return reply['result']

    def targets(self, kind):
        return [t for t in self.send('Target.getTargets', {'filter': [{}]})['targetInfos'] if t['type'] == kind]

    # Opens a tab and returns its page and tab targets: the action runs on the tab target.
    def open_tab(self, url):
        page = self.send('Target.createTarget', {'url': url})['targetId']
        tab = wait_for(lambda: next((t for t in self.targets('tab') if t['targetId'] not in self.known_tabs), None), 30)
        self.known_tabs.add(tab['targetId'])
        time.sleep(1)   # let the page load before the click
        return page, tab['targetId']

    def evaluate(self, target, expression):
        session = self.send('Target.attachToTarget', {'targetId': target, 'flatten': True})['sessionId']
        try:
            result = self.send('Runtime.evaluate', {'expression': expression, 'returnByValue': True,
                                                    'awaitPromise': True}, session)
            return result['result'].get('value')
        finally:
            self.send('Target.detachFromTarget', {'sessionId': session})

    def popups(self):
        return [t for t in self.targets('page') if t['url'] == f'chrome-extension://{CHROMIUM_ID}/popup.html']

    # Clicks the toolbar button on a tab and returns what the popup ends up saying.
    def click(self, tab, wait=True):
        for popup in self.popups():
            self.send('Target.closeTarget', {'targetId': popup['targetId']})
        self.send('Extensions.triggerAction', {'id': CHROMIUM_ID, 'targetId': tab})
        popup = wait_for(lambda: next(iter(self.popups()), None), 30)
        if not popup or not wait:
            return popup
        read = ("(() => { const s = document.getElementById('status'); return s && s.className !== 'busy' ? "
                "{state: s.className, title: document.getElementById('title').textContent, "
                "detail: document.getElementById('detail').textContent} : null; })()")
        return wait_for(lambda: self.evaluate(popup['targetId'], read), 150, 0.5)

    def close(self):
        self.process.kill()
        self.process.wait()


def main():
    source, rill, host = sys.argv[1:4]
    binary = os.environ.get('RILL_TEST_CHROMIUM') or shutil.which('chromium') or shutil.which('google-chrome-stable')
    if not binary:
        print('Chromium not installed: skipping')
        return SKIP
    fixture = Fixture(source, rill, host)
    t = Checks()
    browser = None
    registered = system_hosts('/etc/chromium/native-messaging-hosts', '/etc/opt/chrome/native-messaging-hosts')
    try:
        fixture.create_library()
        browser = Chromium(binary, fixture)
        extension = Path(source) / 'integrations/browser/extension'
        loaded = browser.send('Extensions.loadUnpacked', {'path': str(extension)})['id']
        t.check('the key in the manifest gives the registered ID', loaded == CHROMIUM_ID, loaded)
        t.check('no background page or service worker',
                not [w for w in browser.targets('service_worker') + browser.targets('background_page')
                     if CHROMIUM_ID in w['url']])

        _, article = browser.open_tab(fixture.url('/article'))
        if registered:
            t.skip('missing host', f'Rill\'s package registers its host in {registered[0]}')
        else:
            result = browser.click(article)
            t.check('missing host: says so', result and result['title'] == "Rill's browser host isn't installed", result)
            t.check('missing host: nothing saved', fixture.saved() == [])

        fixture.install('chromium')
        result = browser.click(article)
        t.check('saves the tab with its text', result and result['state'] == 'saved'
                and result['title'] == 'Saved to Read Later', result)
        saved = fixture.saved()
        t.check('one article in Read Later', len(saved) == 1, saved)
        first = saved[0]['id'] if saved else None
        t.check('it holds the page text', first and 'tidal patterns' in fixture.article(first)['body'])
        t.check('the address as the tab had it', fixture.saved_urls().get(int(first or 0)) == fixture.url('/article'),
                fixture.saved_urls())

        result = browser.click(article)
        t.check('saving the same tab again succeeds', result and result['state'] == 'saved', result)
        saved = fixture.saved()
        t.check('still one article, the same one', [a['id'] for a in saved] == [first], saved)

        # A tab on a section of that page is the same page. A hash route is a page of its own.
        _, section = browser.open_tab(fixture.url('/article#part'))
        result = browser.click(section)
        t.check('a section of a saved page: saved', result and result['state'] == 'saved', result)
        t.check('a section of a saved page: the same article', [a['id'] for a in fixture.saved()] == [first], fixture.saved_urls())
        _, route = browser.open_tab(fixture.url('/article#/route'))
        result = browser.click(route)
        t.check('a hash route: saved', result and result['state'] == 'saved', result)

        # Unicode in the path and the query, and in the host: *.localhost resolves to this machine.
        _, unicode_tab = browser.open_tab(fixture.url('/čaj/日本?q=ü'))
        result = browser.click(unicode_tab)
        t.check('Unicode path: saved', result and result['state'] == 'saved', result)
        _, idn_tab = browser.open_tab(fixture.url('/article', host='bücher.localhost'))
        result = browser.click(idn_tab)
        t.check('Unicode host: saved', result and result['state'] in ('saved', 'link'), result)
        urls = sorted(fixture.saved_urls().values())
        t.check('Unicode addresses stored once each, as Rill writes them',
                urls == sorted([fixture.url('/article'), fixture.url('/article#/route'), fixture.url('/čaj/日本?q=ü'),
                                fixture.url('/article', host='xn--bcher-kva.localhost')]), urls)

        launches = fixture.launch_count()
        local = fixture.root / 'page.html'
        local.write_text('<p>A local page</p>')
        for url in ('about:blank', 'data:text/html,<p>inline</p>', 'chrome://version/', f'file://{local}'):
            _, tab = browser.open_tab(url)
            result = browser.click(tab)
            t.check(f'refuses {url.split(":")[0]}: pages', result and result['title'] == "Rill can't save this page", result)
        t.check('refused pages never reach the host', fixture.launch_count() == launches,
                f'{fixture.launch_count()} != {launches}')

        # Without a click, browsing reaches nothing: no launches while tabs load and switch.
        launches = fixture.launch_count()
        for path in ('/one', '/two', '/three'):
            page, _ = browser.open_tab(fixture.url(path))
            browser.send('Target.activateTarget', {'targetId': page})
        time.sleep(2)
        t.check('browsing without a click runs nothing', fixture.launch_count() == launches)
        t.check('each click ran the host once', launches == 6, launches)

        # A page Rill cannot extract: the link is saved, and the popup says so with Rill's reason.
        _, missing = browser.open_tab(fixture.url('/missing'))
        result = browser.click(missing)
        t.check('link only: says the link was saved, and why', result and result['state'] == 'link'
                and result['title'] == 'Saved the link to Read Later' and result['detail'].startswith('Saved the link only:'), result)
        t.check('link only: stored', fixture.url('/missing') in fixture.saved_urls().values())

        # Two clicks in a row (the shortcut pressed twice): one article.
        _, twice = browser.open_tab(fixture.url('/twice'))
        browser.click(twice, wait=False)
        result = browser.click(twice)
        t.check('second click: saved', result and result['state'] == 'saved', result)
        t.check('two clicks: one article', wait_for(lambda: list(fixture.saved_urls().values()).count(fixture.url('/twice')) == 1, 30)
                and list(fixture.saved_urls().values()).count(fixture.url('/twice')) == 1, fixture.saved_urls())

        # Closing the popup while Rill fetches the page: the save still finishes, with the text.
        _, slow = browser.open_tab(fixture.url('/slow'))
        fixture.server.RequestHandlerClass.delays['/slow'] = 4   # Rill's fetch, not the tab's
        popup = browser.click(slow, wait=False)
        time.sleep(1)
        browser.send('Target.closeTarget', {'targetId': popup['targetId']})

        def slow_saved():
            ids = [i for i, url in fixture.saved_urls().items() if url == fixture.url('/slow')]
            return ids and 'tidal patterns' in fixture.article(ids[0])['body'] and ids[0]
        t.check('closing the popup does not stop the save', wait_for(slow_saved, 90, 1))
        listed = fixture.server.RequestHandlerClass.listed.get('/slow')
        t.check('no process shows the address while it saves', listed and not any(listed), listed)

        # Offline: the saved text is still there, and saving again keeps it.
        fixture.stop_server()
        t.check('reopens offline with its text', 'tidal patterns' in fixture.article(first)['body'])
        result = browser.click(article)
        t.check('saving again offline keeps the earlier copy', result and result['state'] == 'saved'
                and result['detail'].startswith('Kept the earlier copy:'), result)
        t.check('and adds nothing', [i for i, u in fixture.saved_urls().items() if u == fixture.url('/article')] == [int(first)])

        # The popup's messages for each reply, in the popup itself.
        popup = browser.click(article, wait=False)
        if not popup:
            raise TimeoutError('Chromium did not open the message test popup')
        # A target is visible before popup.html has run save.js.
        if not wait_for(lambda: browser.evaluate(popup['targetId'], 'typeof RillSave === "object"'), 10):
            raise TimeoutError('Chromium popup did not load RillSave')
        cases = json.loads(browser.evaluate(popup['targetId'], '''JSON.stringify([
            RillSave.describeReply({version: 1, ok: true, extracted: false, detail: "Saved the link only: Network error 3"}),
            RillSave.describeReply({version: 1, ok: false, error: "no-rill", detail: "/opt/rill"}),
            RillSave.describeReply({version: 1, ok: false, error: "unsupported", detail: "Unknown command: save."}),
            RillSave.describeReply({version: 1, ok: false, error: "timeout"}),
            RillSave.describeReply({version: 1, ok: false, error: "failed", detail: "No library at /x.db."}),
            RillSave.describeReply({version: 1, ok: false, error: "bad-request"}),
            RillSave.describeReply({version: 2, ok: true}),
            RillSave.describeReply({version: 0, ok: true}),
            RillSave.describeReply(undefined),
            RillSave.describeError(new Error("Access to the specified native messaging host is forbidden.")),
            RillSave.describeError(new Error("Native host has exited.")),
            RillSave.isWebUrl("https://example.org/"), RillSave.isWebUrl("HTTP://EXAMPLE.ORG"),
            RillSave.isWebUrl("ftp://example.org/"), RillSave.isWebUrl(undefined), RillSave.isWebUrl("not a url")])'''))
        titles = [c['title'] if isinstance(c, dict) else c for c in cases]
        t.check('popup messages', titles == [
            'Saved the link to Read Later', "Rill wasn't found", 'This Rill is too old to save tabs', 'Rill took too long',
            "Rill couldn't save this page", "Rill's browser host didn't understand", "This extension is older than Rill",
            "Rill's browser host is out of date", "Rill's browser host is out of date", "Rill's browser host doesn't accept this extension",
            "Rill's browser host stopped", True, True, False, False, False], titles)
        t.check('link-only detail is Rill\'s reason', cases[0]['detail'] == 'Saved the link only: Network error 3', cases[0])

        # The registered host deleted (a removed package, an AppImage updated to a new file name): the
        # launcher answers for it and the popup says to register again.
        gone = Path(fixture.root) / 'gone' / 'rill-browser-host'
        gone.parent.mkdir()
        shutil.copy(fixture.host, gone)
        fixture.install('chromium', host=gone)
        gone.unlink()
        result = browser.click(article)
        t.check('host deleted: says where, and to register again', result and result['title'] == "Rill wasn't found"
                and str(gone) in result['detail'] and 'register the host again' in result['detail'], result)

        # Rill moved away after registering: the host names where it looked.
        fixture.start_server(fixture.port)
        moved = Path(fixture.root) / 'moved-rill'
        moved.write_text('#!/bin/sh\n')
        moved.chmod(0o755)
        fixture.install('chromium', rill=moved)
        moved.unlink()
        result = browser.click(article)
        t.check('Rill missing: says where', result and result['title'] == "Rill wasn't found"
                and str(moved) in result['detail'], result)

        # Removing the host: the next click explains how to install it again.
        fixture.uninstall()
        if registered:
            t.skip('removed host', f'Rill\'s package registers its host in {registered[0]}')
        else:
            result = browser.click(article)
            t.check('removed host: says it is not installed', result and result['title'] == "Rill's browser host isn't installed"
                    and 'install.sh' in result['detail'], result)
    finally:
        if browser:
            browser.close()
        fixture.close()
    t.done()


if __name__ == '__main__':
    sys.exit(main())
