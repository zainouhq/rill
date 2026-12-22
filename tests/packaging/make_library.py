#!/usr/bin/env python3
"""Fills a library through an older Rill: python3 make_library.py RILL OUT.db. See tests/fixtures/library/README.md."""
import os
import shutil
import sys
import tempfile
import time

from desktop import OPML, PAGE_COLOR, SITE, Desktop, Rill, until

NOTE = 'Kept from the older Rill'


def main(app, out):
    with tempfile.TemporaryDirectory() as work:
        desktop = Desktop(work)
        older = Rill(desktop, app, os.path.join(work, 'library.db'))
        try:
            opml = os.path.join(work, 'feeds.opml')
            with open(opml, 'w') as f:
                f.write(OPML)
            older.run('--import', opml)
            older.run('refresh')
            ids = {guid: str(i) for i, guid in older.query('SELECT id, guid FROM articles')}
            older.run('star', ids['Coast-tides'])
            older.run('read', ids['Coast-tides'], ids['Coast-lamps'])
            older.run('save', f'{SITE}/post/ropes')
            older.run('save', f'{SITE}/post/lamps')
            saved = {url: str(i) for i, url in older.query("SELECT id, guid FROM articles WHERE guid LIKE 'http%'")}
            older.run('star', saved[f'{SITE}/post/ropes'])

            # The CLI has no tags, highlights or notes: make them in the window, on the newest saved page.
            older.open()
            desktop.key('j')
            until('the saved page', lambda: desktop.shows(PAGE_COLOR))
            time.sleep(1)
            desktop.xdotool('mousemove', 800, 500, 'click', '--repeat', 2, '--delay', 60, 1)      # selects a word
            time.sleep(0.5)
            desktop.key('h')
            until('the highlight', lambda: older.query('SELECT 1 FROM highlights'))
            desktop.key('shift+h', 'e', pause=1)
            desktop.xdotool('type', '--delay', 40, NOTE)
            desktop.key('Return')
            until('the note', lambda: older.query('SELECT 1 FROM highlights WHERE note = ?', NOTE))
            desktop.key('Escape', 'g', pause=1)
            desktop.xdotool('type', '--delay', 40, 'Harbor work')
            desktop.key('Return')
            until('the tag', lambda: older.query('SELECT 1 FROM saved_item_tags'))
            older.close()
            # The last connection to a library folds its WAL into the file as it closes.
            older.run('unread', saved[f'{SITE}/post/ropes'])
            assert not os.path.exists(older.db + '-wal'), 'the library still has a WAL'
            shutil.copyfile(older.db, out)
        finally:
            older.kill()
            desktop.close()


main(*sys.argv[1:])
