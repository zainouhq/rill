"""Save tabs from a real Firefox with a fresh profile, through the extension's toolbar action, the host that
install.sh registers and this build of Rill. Firefox runs headless and is driven over Marionette: the
extension is installed as a temporary add-on, as about:debugging does, and the action is triggered the way
its keyboard shortcut triggers it, which grants the tab's address. The popup's title is what it says.
Usage: tst_browser_firefox.py SOURCE_DIR RILL HOST. Skips (77) without Firefox; set RILL_TEST_FIREFOX to
choose the browser."""
import json
import os
import shutil
import socket
import subprocess
import sys
import time
from pathlib import Path

sys.dont_write_bytecode = True   # keep the source tree clean
sys.path.insert(0, str(Path(__file__).resolve().parent))
from browser_fixture import FIREFOX_ID, SKIP, Checks, Fixture, system_hosts, wait_for  # noqa: E402

PREFS = '''
user_pref("marionette.port", 0);
user_pref("browser.shell.checkDefaultBrowser", false);
user_pref("browser.aboutwelcome.enabled", false);
user_pref("datareporting.policy.dataSubmissionEnabled", false);
user_pref("toolkit.telemetry.reportingpolicy.firstRun", false);
user_pref("app.update.disabledForTesting", true);
user_pref("browser.region.network.url", "");
user_pref("extensions.update.enabled", false);
'''


class Firefox:
    def __init__(self, binary, fixture):
        self.profile = fixture.root / 'firefox-profile'
        self.profile.mkdir()
        (self.profile / 'user.js').write_text(PREFS)
        env = dict(fixture.env, MOZ_HEADLESS='1', MOZ_REMOTE_ALLOW_SYSTEM_ACCESS='1')
        self.process = subprocess.Popen(
            [binary, '--headless', '--marionette', '--remote-allow-system-access', '--no-remote',
             '--profile', str(self.profile), 'about:blank'],
            env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        port_file = self.profile / 'MarionetteActivePort'
        if not wait_for(lambda: port_file.exists() and port_file.read_text().strip(), 60):
            raise RuntimeError('Marionette did not start')
        self.socket = socket.create_connection(('127.0.0.1', int(port_file.read_text())))
        self.buffer = b''
        self.next_id = 0
        self._receive()   # the greeting
        self.version = self.command('WebDriver:NewSession', {'capabilities': {}})['capabilities']['browserVersion']

    def _receive(self):
        while b':' not in self.buffer:
            self.buffer += self.socket.recv(65536)
        length, rest = self.buffer.split(b':', 1)
        while len(rest) < int(length):
            rest += self.socket.recv(65536)
        self.buffer = rest[int(length):]
        return json.loads(rest[:int(length)])

    def command(self, name, params=None):
        self.next_id += 1
        data = json.dumps([0, self.next_id, name, params or {}]).encode()
        self.socket.sendall(str(len(data)).encode() + b':' + data)
        _, _, error, result = self._receive()
        if error:
            raise RuntimeError(f'{name}: {error.get("message")}')
        return result

    def chrome(self, script, *args):
        self.command('Marionette:SetContext', {'value': 'chrome'})
        try:
            return self.command('WebDriver:ExecuteScript', {'script': script, 'args': list(args)})['value']
        finally:
            self.command('Marionette:SetContext', {'value': 'content'})

    def open(self, url):
        self.command('WebDriver:Navigate', {'url': url})
        time.sleep(0.5)

    def popup_title(self):
        return self.chrome('const b = document.querySelector(".webextension-popup-browser");'
                           'return b ? b.contentTitle : null;')

    # Triggers the toolbar action on the current tab and returns the popup's final title.
    def click(self, wait=True):
        # Close the previous popup first, so that its title is not taken for the new one's.
        self.chrome('for (const panel of document.querySelectorAll("panel")) if (panel.state === "open") panel.hidePopup();')
        if not wait_for(lambda: not self.chrome('return !!document.querySelector(".webextension-popup-browser");'), 10):
            raise RuntimeError('the previous popup stayed open')
        self.chrome('''
            const {ExtensionParent} = ChromeUtils.importESModule("resource://gre/modules/ExtensionParent.sys.mjs");
            const extension = ExtensionParent.GlobalManager.getExtension(arguments[0]);
            ExtensionParent.apiManager.global.browserActionFor(extension).triggerAction(window);''', FIREFOX_ID)
        if not wait:
            return None
        busy = ('Save to Rill', 'Saving to Read Later…', None, '')
        return wait_for(lambda: (lambda title: title not in busy and title)(self.popup_title()), 150, 0.5)

    def close(self):
        try:
            self.command('Marionette:Quit', {'flags': ['eForceQuit']})
        except Exception:
            pass
        try:
            self.process.wait(10)
        except subprocess.TimeoutExpired:
            self.process.kill()
            self.process.wait()


def main():
    source, rill, host = sys.argv[1:4]
    binary = os.environ.get('RILL_TEST_FIREFOX') or shutil.which('firefox')
    if not binary:
        print('Firefox not installed: skipping')
        return SKIP
    fixture = Fixture(source, rill, host)
    t = Checks()
    browser = None
    registered = system_hosts('/usr/lib/mozilla/native-messaging-hosts', '/usr/lib64/mozilla/native-messaging-hosts',
                             '/usr/share/mozilla/native-messaging-hosts')
    try:
        fixture.create_library()
        browser = Firefox(binary, fixture)
        print('Firefox', browser.version, flush=True)
        extension = Path(source) / 'integrations/browser/extension'
        installed = browser.command('Addon:Install', {'path': str(extension), 'temporary': True})['value']
        t.check('installs as its registered add-on ID', installed == FIREFOX_ID, installed)
        t.check('no background page', browser.chrome(
            'const {ExtensionParent} = ChromeUtils.importESModule("resource://gre/modules/ExtensionParent.sys.mjs");'
            'const e = ExtensionParent.GlobalManager.getExtension(arguments[0]);'
            'return [!e.manifest.background, e.manifest.permissions.join(" ")];', FIREFOX_ID) == [True, 'activeTab nativeMessaging'])

        browser.open(fixture.url('/article'))
        if registered:
            t.skip('missing host', f'Rill\'s package registers its host in {registered[0]}')
        else:
            title = browser.click()
            t.check('missing host: says so', title == "Rill's browser host isn't installed", title)
            t.check('missing host: nothing saved', fixture.saved() == [])

        fixture.install('firefox')
        title = browser.click()
        t.check('saves the tab with its text', title == 'Saved to Read Later', title)
        saved = fixture.saved()
        t.check('one article in Read Later', len(saved) == 1, saved)
        first = saved[0]['id'] if saved else None
        t.check('it holds the page text', first and 'tidal patterns' in fixture.article(first)['body'])
        title = browser.click()
        t.check('saving the same tab again succeeds', title == 'Saved to Read Later', title)
        t.check('still one article, the same one', [a['id'] for a in fixture.saved()] == [first], fixture.saved())

        browser.open(fixture.url('/čaj/日本?q=ü'))
        title = browser.click()
        t.check('Unicode path: saved', title == 'Saved to Read Later', title)
        browser.open(fixture.url('/article', host='bücher.localhost'))
        title = browser.click()
        t.check('Unicode host: saved', title in ('Saved to Read Later', 'Saved the link to Read Later'), title)
        urls = sorted(fixture.saved_urls().values())
        t.check('Unicode addresses stored once each, as Rill writes them',
                urls == sorted([fixture.url('/article'), fixture.url('/čaj/日本?q=ü'),
                                fixture.url('/article', host='xn--bcher-kva.localhost')]), urls)

        launches = fixture.launch_count()
        local = fixture.root / 'page.html'
        local.write_text('<p>A local page</p>')
        for url in ('about:blank', 'data:text/html,<p>inline</p>', f'file://{local}', 'about:robots'):
            browser.open(url)
            title = browser.click()
            t.check(f'refuses {url.split(":")[0]}: pages', title == "Rill can't save this page", title)
        t.check('refused pages never reach the host', fixture.launch_count() == launches)

        launches = fixture.launch_count()
        for path in ('/one', '/two', '/three'):
            browser.open(fixture.url(path))
        time.sleep(2)
        t.check('browsing without a click runs nothing', fixture.launch_count() == launches)
        t.check('each click ran the host once', launches == 4, launches)

        # Closing the popup while Rill fetches the page: Firefox stops the host, the save still finishes.
        browser.open(fixture.url('/slow'))
        fixture.server.RequestHandlerClass.delays['/slow'] = 4   # Rill's fetch, not the tab's
        browser.click(wait=False)
        time.sleep(1)
        browser.chrome('for (const panel of document.querySelectorAll("panel")) if (panel.state === "open") panel.hidePopup();')

        def slow_saved():
            ids = [i for i, url in fixture.saved_urls().items() if url == fixture.url('/slow')]
            return ids and 'tidal patterns' in fixture.article(ids[0])['body'] and ids[0]
        t.check('closing the popup does not stop the save', wait_for(slow_saved, 90, 1))
        listed = fixture.server.RequestHandlerClass.listed.get('/slow')
        t.check('no process shows the address while it saves', listed and not any(listed), listed)

        # A page Rill cannot extract: the link is saved, and the popup says so.
        browser.open(fixture.url('/missing'))
        title = browser.click()
        t.check('link only: says the link was saved', title == 'Saved the link to Read Later', title)
        t.check('link only: stored', fixture.url('/missing') in fixture.saved_urls().values())

        # The registered host deleted (a removed package, an AppImage updated to a new file name): the
        # launcher answers for it, and Firefox reads that answer.
        gone = Path(fixture.root) / 'gone' / 'rill-browser-host'
        gone.parent.mkdir()
        shutil.copy(fixture.host, gone)
        fixture.install('firefox', host=gone)
        gone.unlink()
        browser.open(fixture.url('/article'))
        title = browser.click()
        t.check('host deleted: says Rill was not found', title == "Rill wasn't found", title)

        fixture.uninstall()
        if registered:
            t.skip('removed host', f'Rill\'s package registers its host in {registered[0]}')
        else:
            browser.open(fixture.url('/article'))
            title = browser.click()
            t.check('removed host: says it is not installed', title == "Rill's browser host isn't installed", title)

        fixture.stop_server()
        t.check('reopens offline with its text', 'tidal patterns' in fixture.article(first)['body'])
    finally:
        if browser:
            browser.close()
        fixture.close()
    t.done()


if __name__ == '__main__':
    sys.exit(main())
