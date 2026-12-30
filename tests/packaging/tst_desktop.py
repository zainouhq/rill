#!/usr/bin/env python3
"""Uses a packaged Rill in a window, on a new library and on one an older Rill made.

    python3 tst_desktop.py RILL OPML OLD_LIBRARY [SCREENSHOT_DIR]
"""
import json
import os
import shutil
import sys
import tempfile

from desktop import FEED_COLOR, OPML, PAGE_COLOR, SITE, Desktop, Rill, until

# What an upgrade must leave exactly as it was.
KEPT = {
    'folders': 'id, account_id, title, parent_id',
    'feeds': 'id, account_id, folder_id, url, title',
    'articles': 'id, feed_id, guid, url, title, author, published_at, content_html, body_text, reader_html, is_read, is_starred',
    'saved_items': 'article_id, uid, saved_at',
    'tags': 'id, label',
    'saved_item_tags': 'article_id, tag_id',
    'highlights': 'uid, article_id, quote, start_offset, end_offset, note, created_at',
}


def contents(app):
    return {table: app.query(f'SELECT {columns} FROM {table} ORDER BY 1, 2') for table, columns in KEPT.items()}


def new_library(desktop, path, opml, screenshot):
    app = Rill(desktop, path, os.path.join(desktop.work, 'new.db'))
    try:
        feeds = os.path.join(desktop.work, 'feeds.opml')
        with open(feeds, 'w') as f:
            f.write(OPML)
        imported = app.run('--import', feeds)
        assert 'Imported 2 feeds in 1 folders' in imported, imported
        app.run('refresh')
        app.open()
        assert json.loads(app.run('status', '--json'))['unread'] == 3

        # Open the newest article from the list, as J does for a reader, then its full page in Reader View.
        assert not desktop.shows(FEED_COLOR) and not desktop.shows(PAGE_COLOR)
        desktop.key('j')
        until('the open article', lambda: desktop.shows(FEED_COLOR))
        screenshot('article')
        (opened, stored), = until('the read mark', lambda: app.query(
            'SELECT id, reader_html IS NOT NULL FROM articles WHERE is_read = 1'))
        assert not stored
        desktop.key('t')
        until('Reader View', lambda: desktop.shows(PAGE_COLOR) and not desktop.shows(FEED_COLOR))
        screenshot('reader-view')
        assert app.query("SELECT 1 FROM articles WHERE id = ? AND reader_html LIKE '%compared it with the year before%'", opened)
        desktop.key('t')
        until("the feed's own text again", lambda: desktop.shows(FEED_COLOR) and not desktop.shows(PAGE_COLOR))

        # The open window takes an import from another Rill process.
        result = json.loads(app.run('import', opml, '--json'))
        assert result['imported'] == 3, result
        assert {url for url, in app.query('SELECT url FROM feeds')} >= {
            f'{SITE}/coast.xml', f'{SITE}/ropes.xml', 'https://ars.example/feed', 'https://nested.example/feed'}

        # Without a desktop portal, the file picker is Qt's own, from parts that a package could lack.
        desktop.key('ctrl+comma', 'slash', pause=1)
        desktop.xdotool('type', 'import opml')
        desktop.key('Return', 'space', pause=1)
        until('the file picker', lambda: desktop.window('^Import OPML$'))
        screenshot('file-picker')
        desktop.key('Escape')
        until('the file picker to close', lambda: not desktop.window('^Import OPML$'))
        app.close()
    finally:
        app.kill()


def old_library(desktop, path, library, screenshot):
    app = Rill(desktop, path, os.path.join(desktop.work, 'old.db'))
    shutil.copyfile(library, app.db)
    os.chmod(app.db, 0o600)
    try:
        (version,), = app.query('SELECT version FROM schema_version')
        before = contents(app)
        # Guard against a fixture that has nothing to lose.
        flags = [row[-2:] for row in before['articles']]
        assert version == 7 and len(flags) == 5 and set(flags) == {(0, 0), (0, 1), (1, 0), (1, 1)}, (version, flags)
        assert len(before['saved_items']) == 2 and [t[1] for t in before['tags']] == ['Harbor work'], before
        (highlight,) = before['highlights']
        noted, note = highlight[1], highlight[5]
        assert note == 'Kept from the older Rill', highlight

        app.open()
        (upgraded,), = until('the upgrade', lambda: app.query('SELECT version FROM schema_version WHERE version > ?', version))
        # Show the saved page that carries the note, and its highlights.
        shown = json.loads(app.run('open', str(noted), '--json'))
        assert shown['item']['id'] == str(noted), shown
        until('the saved page', lambda: desktop.shows(PAGE_COLOR))
        desktop.key('shift+h', pause=2)
        screenshot('upgraded-note')
        assert contents(app) == before
        app.close()

        # The next start finds the same library, and the commands read it.
        app.open()
        assert contents(app) == before and app.query('SELECT version FROM schema_version') == [(upgraded,)]
        starred = {a['id'] for a in json.loads(app.run('articles', '--starred', '--json'))['items']}
        assert starred == {str(a[0]) for a in before['articles'] if a[-1]}, starred
        later = {a['id'] for a in json.loads(app.run('articles', '--scope', 'read-later', '--json'))['items']}
        assert later == {str(s[0]) for s in before['saved_items']}, later
        app.close()
        print(f'tst_desktop: library version {version} became {upgraded} with its contents unchanged')
    finally:
        app.kill()


def main(path, opml, library, screenshots=None):
    with tempfile.TemporaryDirectory() as work:
        desktop = Desktop(work)

        def screenshot(name):
            if screenshots:
                desktop.save_screen(os.path.join(screenshots, f'{name}.png'))
        try:
            new_library(desktop, path, opml, screenshot)
            old_library(desktop, path, library, screenshot)
        except BaseException:
            screenshot('failure')
            raise
        finally:
            desktop.close()
    print(f'tst_desktop: all checks passed with {path}')


main(*sys.argv[1:])
