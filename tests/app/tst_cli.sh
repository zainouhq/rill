#!/usr/bin/env bash
# Exercise the packaged entry point without a display or an existing Rill session.
set -euo pipefail
app=$1
opml=$2
macos=false
[[ $(uname -s) != Darwin ]] || macos=true
# On macOS the default library is under the home too: keep that short for the same reason as the runtime dir.
if $macos; then home=$(mktemp -d /tmp/rill-home-XXXXXX); else home=$(mktemp -d); fi
# A short runtime dir under /tmp whatever TMPDIR is, so the socket never needs the /tmp/rill-<uid> alias.
run=$(mktemp -d /tmp/rill-cli-XXXXXX)
trap 'rm -rf -- "$home" "$run"' EXIT
export HOME="$home" XDG_RUNTIME_DIR="$run" XDG_CONFIG_HOME="$home/config"
export XDG_DATA_HOME="$home/data" XDG_CACHE_HOME="$home/cache"
unset DISPLAY WAYLAND_DISPLAY QT_QPA_PLATFORM OMARCHY_LOOK_SCREENSHOT

skip() { echo "tst_cli: skipped on macOS: $1"; }

if $macos; then
    # Qt asks the system for the library, settings and cache folders here. That ignores HOME and the XDG
    # variables, and follows only this one. Prove it with one query before anything else runs: if it ever stops
    # working, that query opens the library of the person running this, and nothing gets to write to it.
    export CFFIXED_USER_HOME="$home"
    mkdir -p "$home/Library/Application Support/rill"
    echo "This is not a library." >"$home/Library/Application Support/rill/rill.db"
    if [[ $("$app" status 2>&1) != *"file is not a database"* ]]; then
        echo "tst_cli: Rill does not use the temporary home $home, stopping before it reaches a real library" >&2
        exit 1
    fi
    rm -r -- "$home/Library"
fi

expect_result() {
    local expected=$1 message=$2 status=0 output
    shift 2
    output=$("$app" --db "$home/feeds.db" "$@" 2>&1) || status=$?
    if [[ $status != "$expected" || $output != *"$message"* ]]; then
        printf 'Unexpected result (%s) %s\n' "$status" "$output" >&2
        exit 1
    fi
}

expect_result 1 "only one URL or OPML file" --import "$opml" --add https://example.org
expect_result 0 "Imported 3 feeds" --import "$opml"
test -s "$home/feeds.db"
expect_result 0 "3 skipped" "$opml"
if $macos; then
    skip "a launch without a display, because Rill looks for one only on Linux and opens a window here"
else
    expect_result 1 "a display or running Rill instance is required"
fi
# Qt removes some options itself, depending on the platform: the GUI parser catches the word after them.
expect_result 2 "cannot be combined with status" -reverse status
expect_result 2 "Unknown command: help" -reverse help

# A query must never initialize Qt Quick or create/migrate a database.
export QT_QPA_PLATFORM=invalid
status=0
"$app" status --db "$home/missing" --json >"$home/out" 2>"$home/err" || status=$?
test "$status" = 1 && test ! -e "$home/missing" && test ! -s "$home/out" && test -s "$home/err" || exit 1
test "$("$app" --db "$home/feeds.db" articles --json)" = '{"command":"articles","items":[],"next":null,"version":1}'

# Write commands open the library without a display, whatever QT_QPA_PLATFORM says, also in the packaged app.
if $macos; then
    skip "star and save with an invalid QT_QPA_PLATFORM, because they run on Cocoa and follow that variable"
    (unset QT_QPA_PLATFORM; expect_result 1 "No article 999999" star 999999)
else
    expect_result 1 "No article 999999" star 999999
fi
expect_result 0 "<opml" export --timeout 5
# A save extracts the page with the bundled WebEngine and Readability, still without a display. Its own
# library keeps the query fixtures below empty.
env -u QT_QPA_PLATFORM "$app" --db "$home/packaged.db" --import "$opml" >/dev/null
python3 - "$app" "$home/packaged.db" <<'PY'
import json, os, subprocess, sys, threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
app, db = sys.argv[1:]
page = ('<html><head><title>Packaged</title></head><body><article><h1>Packaged</h1>'
        + '<p>The bundled reader extracted this paragraph about tidal patterns along the northern coast.</p>' * 12
        + '</article></body></html>').encode()
class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_GET(self):
        self.send_response(200)
        self.send_header('Content-Type', 'text/html')
        self.send_header('Content-Length', str(len(page)))
        self.end_headers()
        self.wfile.write(page)
server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
env = dict(os.environ)
if sys.platform == 'darwin': env.pop('QT_QPA_PLATFORM')   # the skip above
if os.getuid() == 0:
    env['QTWEBENGINE_CHROMIUM_FLAGS'] = '--no-sandbox --disable-gpu'
p = subprocess.run([app, 'save', f'http://127.0.0.1:{server.server_port}/post', '--db', db, '--json', '--timeout', '90'],
                   env=env, capture_output=True, timeout=120)
assert p.returncode == 0, p
assert json.loads(p.stdout)['item']['extracted'] is True, p
server.shutdown()
PY

# An AppImage (its type 2 marker at byte 8) gets the checks above through its runtime, which without FUSE
# extracts the whole image again for every call. The fixture queries below run the image's own entry point
# from a single extraction, so they still exercise the packaged binary, its bundled Qt plugins and its SQLite.
if cmp -s -n 3 -i 8:0 -- "$app" <(printf 'AI\2'); then
    image=$(readlink -f "$app")
    (cd "$home" && env -u APPIMAGE_EXTRACT_AND_RUN "$image" --appimage-extract >/dev/null)
    app=$home/squashfs-root/AppRun
    test -x "$app" || { echo "tst_cli: extracting $image gave no $app" >&2; exit 1; }
    unset APPIMAGE_EXTRACT_AND_RUN
fi
echo "tst_cli: running the fixture queries with $app"

python3 - "$app" "$home/feeds.db" <<'PY'
import json, os, sqlite3, subprocess, sys, time
import xml.etree.ElementTree as ET
from pathlib import Path

app, path = sys.argv[1:]
db = sqlite3.connect(path)
def run(*args, code=0):
    p = subprocess.run([app, *args, '--db', path], capture_output=True)
    assert p.returncode == code, (args, p)
    assert b'SECRET' not in p.stdout + p.stderr
    if code:
        assert not p.stdout and p.stderr
        return p.stderr.decode()
    return p.stdout.decode()

def query(*args):
    result = json.loads(run(*args, '--json'))
    assert result['version'] == 1 and result['command'] == args[0]
    return result

# Apple's SQLite keeps the WAL files when the last writer closes, so Rill cannot remove them. Another SQLite
# in Qt does not, so look at what the import above left.
keeps_wal = sys.platform == 'darwin' and Path(path + '-wal').exists()
def no_wal(library=path):
    return not Path(library + '-wal').exists() and not Path(library + '-shm').exists()
def library_bytes():
    return [Path(file).read_bytes() for file in (path, path + '-wal') if Path(file).exists()]
closed = library_bytes()
assert run('articles') == ''
# A query on a closed library leaves no WAL files behind.
assert keeps_wal or no_wal()
link = Path(path).with_name('link.db')
link.symlink_to(path)
assert subprocess.run([app, 'status', '--db', str(link)], capture_output=True).returncode == 0
assert keeps_wal or no_wal()
assert no_wal(str(link))
link.unlink()
if keeps_wal:
    print("tst_cli: skipped on macOS: the removal of idle WAL files, because Apple's SQLite keeps them", flush=True)
    # A copy without those files needs them for a moment. Queries still answer and change nothing in it.
    copy = Path(path).with_name('copy.db')
    copy.write_bytes(closed[0])
    for _ in range(2):
        p = subprocess.run([app, 'status', '--db', str(copy)], capture_output=True)
        assert p.returncode == 0 and p.stdout == b'Unread: 0\n', p
        assert copy.read_bytes() == closed[0]
else:
    # Another read-only reader leaves empty WAL files. The next query removes them too.
    reader = sqlite3.connect(f'file:{path}?mode=ro', uri=True)
    reader.execute('SELECT count(*) FROM articles').fetchone()
    reader.close()
    assert Path(path + '-wal').exists()
    assert run('status') == 'Unread: 0\n'
    assert no_wal()
assert library_bytes() == closed

# OPML keeps titles verbatim, including private addresses that differ from the canonical feed URL.
opml = Path(path).with_name('private.opml')
opml.write_text('<opml version="2.0"><body>'
    '<outline text="https://example.org:443/rss?token=SECRET" xmlUrl="https://example.org:443/rss?token=SECRET"/>'
    '<outline text="http://example.net/rss/?token=SECRET" xmlUrl="https://example.net/rss?token=SECRET"/>'
    '<outline text="https://user:SECRET@example.com/rss" xmlUrl="https://example.com/rss"/>'
    '<outline text="example.edu/rss?token=SECRET" xmlUrl="https://example.edu/rss?token=SECRET"/>'
    '<outline text="example.info" xmlUrl="https://example.info/"/>'
    '</body></opml>')
headless = {k: v for k, v in os.environ.items() if k != 'QT_QPA_PLATFORM'}
p = subprocess.run([app, '--db', path, '--import', str(opml)], env=headless, capture_output=True)
assert p.returncode == 0 and b'Imported 5 feeds' in p.stdout + p.stderr, p
titles = [row['title'] for row in query('feeds')['items']]
assert titles.count('[untitled]') == 4 and 'example.info' in titles, titles
assert '\texample.info\n' in run('feeds')
with db:
    db.execute("""INSERT INTO accounts(id,kind,name,auth_token,endpoint,username)
                  VALUES(99,'miniflux','Work','SECRET','https://SECRET.example','SECRET-user')""")
    db.execute("""INSERT INTO feeds(id,account_id,title,url,site_url)
                  VALUES(99,99,'日本語','https://user:SECRET@remote.example/rss','https://user:SECRET@remote.example/')""")
    feed = db.execute("SELECT id FROM feeds WHERE title='Nested feed'").fetchone()[0]
    folder = db.execute("SELECT id FROM folders WHERE title='Tech'").fetchone()[0]
    db.execute("UPDATE feeds SET folder_id=? WHERE id=99", (folder,))
    db.executemany("""INSERT INTO articles(id,feed_id,guid,title,body_text,published_at,fetched_at,is_read,is_starred)
                      VALUES(?,?,?,'Café planets','Čaj',?,100,?,1)""",
                   [(1,feed,'a',99,0),(2,99,'a',100,1),(9007199254740993,99,'b',100,0)])
    db.execute("UPDATE articles SET is_starred=0 WHERE id=1")
os.chmod(path, 0o640)
version = db.execute('pragma data_version').fetchone()
assert query('status')['unread'] == 2
assert query('status','--account','99')['unread'] == 1
assert any(row['folderId'] == str(folder) for row in query('feeds')['items'])
assert query('feeds','--account','99')['items'][0]['folderId'] is None
assert run('feeds','--account','99') == '99\t99\t\t日本語\n'
assert any(row.split('\t')[2] == str(folder) for row in run('feeds').splitlines())
# Query options may precede the command; misplaced ones are still usage errors.
assert json.loads(run('--account','99','--json','status'))['unread'] == 1
run('--unread','status',code=2)
run('--json=1','status',code=2)
assert 'No account' in run('status','--account','12345',code=1)
# Export selects one account and strips remote credentials on both output paths.
remote = run('export','--account','99')
assert [(o.get('xmlUrl'), o.get('htmlUrl')) for o in ET.fromstring(remote).iter('outline') if o.get('xmlUrl')] == [
    ('https://remote.example/rss', 'https://remote.example/')]
assert 'secret' not in remote.lower() and 'user' not in remote, remote
out = Path(path).with_name('export.opml')
assert query('export','--account','99',str(out))['exported'] == 1
assert out.read_bytes() == remote.encode()
assert 'No account' in run('export','--account','12345',str(out),'--yes',code=1)
assert out.read_bytes() == remote.encode()
assert 'Read Later' in run('export','--account','2',str(out),'--yes',code=1)
assert out.read_bytes() == remote.encode()
assert 'export [--account ID] [FILE]' in run('export','--account','0',code=2)
run('export',str(out),'--yes')
local = out.read_bytes()
assert b'Nested feed' in local and b'remote.example' not in local
run('export','--account','1',str(out),'--yes')
assert out.read_bytes() == local
# Login details leave titles and unparseable addresses too, and nothing else in an address changes. A feed whose
# address cannot be cleaned is skipped with a notice.
def export(*args):
    p = subprocess.run([app, 'export', *args, '--db', path], capture_output=True, text=True, encoding='utf-8')
    assert p.returncode == 0, p
    return p
with db:
    db.execute("""INSERT INTO accounts(id,kind,name,auth_token,endpoint,username)
                  VALUES(98,'freshrss','Logins','T','https://rss.example','u')""")
    db.executemany('INSERT INTO feeds(id,account_id,title,url,site_url) VALUES(?,98,?,?,?)', [
        (981, 'https://user:SECRET@a.example/rss', 'https://user:SECRET@a.example/rss', 'https://user:SECRET@a.example/x%20y'),
        (982, '', 'https://user:SECRET@b.example:99999/rss', ''),
        (983, 'Escapes', 'https://user:SECRET@c.example/a%20b/%7ec?q=%41+b', ''),
        (984, '', 'https://user:SEC/RET@d.example/rss', ''),
        (985, 'https://user:SEC/RET@e.example/rss', 'https://proxy.example/?url=https://user:SEC%2FRET@e.example/rss', '')])
p = export('--account', '98')
rows = [(o.get('title'), o.get('xmlUrl'), o.get('htmlUrl')) for o in ET.fromstring(p.stdout).iter('outline')]
assert sorted(rows) == [('Escapes', 'https://c.example/a%20b/%7ec?q=%41+b', None),
                        ('b.example', 'https://b.example:99999/rss', None),
                        ('https://a.example/rss', 'https://a.example/rss', 'https://a.example/x%20y')], rows
assert '984, 985' in p.stderr and 'login details' in p.stderr, p
q = export('--account', '98', str(out), '--yes', '--json')
assert json.loads(q.stdout) == {'version': 1, 'command': 'export', 'exported': 3, 'skipped': 2}, q
assert out.read_text(encoding='utf-8') == p.stdout and '984, 985' in q.stderr
for text in [p.stdout, p.stderr, q.stdout, q.stderr]:
    assert not any(secret in text for secret in ['SEC', 'RET', 'user']), text
assert export('--account', '99', str(out), '--yes').stderr == ''
with db:
    db.execute('DELETE FROM accounts WHERE id=98')
    db.execute('DELETE FROM feeds WHERE account_id=98')
# A table that cannot be read is an error. The previous backup stays, and no new file appears.
for table in ['feeds', 'folders', 'accounts']:
    damaged = Path(path).with_name(f'damaged-{table}.db')
    db.execute('VACUUM INTO ?', (str(damaged),))
    broken = sqlite3.connect(damaged)
    page = broken.execute('SELECT rootpage FROM sqlite_master WHERE name=?', (table,)).fetchone()[0]
    size = broken.execute('PRAGMA page_size').fetchone()[0]
    broken.close()
    with damaged.open('r+b') as file:
        file.seek((page - 1) * size)
        file.write(b'\xff' * size)
    before, fresh = out.read_bytes(), Path(path).with_name('fresh.opml')
    # Account 99 has no folders of its own, so its export never reads that table.
    for account in [()] if table == 'folders' else [(), ('--account', '99')]:
        for target in [(), (str(out), '--yes'), (str(fresh),)]:
            p = subprocess.run([app, 'export', *account, *target, '--db', str(damaged)], capture_output=True, text=True)
            assert p.returncode == 1 and not p.stdout and 'Cannot read the library' in p.stderr, (table, account, target, p)
    assert out.read_bytes() == before and not fresh.exists()
    damaged.unlink()
# Mistyped or mixed commands are usage errors, never Read Later saves.
assert 'Unknown command' in run('help',code=2)
assert 'cannot be combined' in run('--width','800','status',code=2)
# Folders and accounts list local IDs. A foreign parent is a root, and credentials stay hidden.
with db:
    db.execute("INSERT INTO folders(id,account_id,title) VALUES(77,99,'Remote')")
    db.execute('UPDATE folders SET parent_id=? WHERE id=77', (folder,))
    db.execute("INSERT INTO feeds(id,account_id,folder_id,title,url) VALUES(98,99,77,'','https://host.example/rss?token=SECRET')")
version = db.execute('pragma data_version').fetchone()
assert query('folders','--account','99')['items'] == [{'id':'77','accountId':'99','parentId':None,'title':'Remote'}]
assert run('folders','--account','99') == '77\t99\t\tRemote\n'
assert any(row['parentId'] == str(folder) for row in query('folders')['items'])
assert query('accounts','--account','99')['items'] == [{'id':'99','kind':'miniflux','name':'Work'}]
assert run('accounts','--account','99') == '99\tminiflux\tWork\n'
assert [row['kind'] for row in query('accounts')['items']] == ['local','readlater','miniflux']
# As in the sidebar, an untitled feed shows its host.
assert [row['title'] for row in query('feeds','--account','99')['items']] == ['host.example','日本語']
assert '日本語' in [row['title'] for row in query('feeds','--account','99')['items']]
for command in [('articles',), ('search','planet','--mode','expanded')]:
    first = query(*command,'--limit','1')
    assert first['items'][0]['id'] == '9007199254740993'
    args = (*command,'--limit','1','--after',first['next'])
    second = query(*args)
    assert second == query(*args) and second['items'][0]['id'] == '2'
    assert query(*args,'--since','100')['next'] is None
    assert run(*args).startswith('2\t99\t100\tCafé planets\n')
assert [a['id'] for a in query('articles','--since','100')['items']] == ['9007199254740993','2']
assert not query('search','planet','--mode','exact')['items']
assert len(query('search','Café','--mode','exact','--unread')['items']) == 2
assert len(query('articles','--scope',f'folder:{folder}')['items']) == 1
assert not query('articles','--account','99','--scope',f'feed:{feed}')['items']
assert query('article','2','--account','99')['item']['body'] == 'Čaj'
assert 'No article' in run('article','1','--account','99',code=1)
for args in [('search',),('articles','--limit','0'),('articles','--after','1:0'),('status','--since','0'),
             ('article','-1'),('search','x','--mode','SECRET'),('articles','--account','0')]:
    run(*args,code=2)
assert db.execute('pragma data_version').fetchone() == version
with db:
    db.execute("UPDATE articles SET title=? WHERE id=1", ('Café planets\u2028\u202eX\u0007',))
assert run('articles','--scope',f'feed:{feed}') == f'1\t{feed}\t99\tCafé planets  X \n'
assert query('article','1')['item']['title'] == 'Café planets\u2028\u202eX\u0007'
with db:
    db.execute("UPDATE articles SET title='https://example.org/?SECRET',url='https://example.org/?SECRET' WHERE id=2")
run('article','2')
assert [a['id'] for a in query('articles','--starred')['items']] == ['9007199254740993','2']
db.execute('BEGIN IMMEDIATE')
db.execute('UPDATE articles SET is_read=1')
assert query('status')['unread'] == 2
db.rollback()

# The GUI stores each article's rule result. Queries hide the same articles
# unless asked, and a star still protects one.
with db:
    db.execute("INSERT INTO filter_rules(pattern) VALUES('hidden')")
    db.executemany("""INSERT INTO articles(id,feed_id,guid,title,published_at,fetched_at,is_read,is_starred,filtered)
                      VALUES(?,99,?,?,50,100,0,?,1)""", [(30,'h','Hidden ad',0),(31,'s','Hidden but starred',1)])
assert query('status')['unread'] == 3
assert query('status','--show-hidden')['unread'] == 4
assert json.loads(run('--show-hidden','--json','status'))['unread'] == 4
listed = {a['id']: a['hidden'] for a in query('articles','--account','99')['items']}
assert '30' not in listed and listed['31'] is False
listed = {a['id']: a['hidden'] for a in query('articles','--account','99','--show-hidden')['items']}
assert listed['30'] is True and listed['31'] is False
assert not query('search','ad','--mode','exact')['items']
assert [a['id'] for a in query('search','ad','--mode','exact','--show-hidden')['items']] == ['30']
assert query('article','30')['item']['hidden'] is True
for args in [('feeds','--show-hidden'),('article','30','--show-hidden')]:
    run(*args,code=2)
with db:
    db.execute('DELETE FROM articles WHERE id IN (30,31)')
    db.execute('DELETE FROM filter_rules')

# --scope today is the local calendar day, as in the GUI. Run in a zone where it is about noon now,
# far from either midnight, and give it the day's edges, a star and a link saved to Read Later today.
utc = int(time.time())
offset = 12 - time.gmtime(utc).tm_hour
start = (utc + offset * 3600) // 86400 * 86400 - offset * 3600
saved = db.execute("SELECT f.id FROM feeds f JOIN accounts a ON a.id=f.account_id WHERE a.kind='readlater'").fetchone()[0]
with db:
    db.executemany("""INSERT INTO articles(id,feed_id,guid,title,published_at,fetched_at,is_read,is_starred)
                      VALUES(?,?,?,?,?,100,?,?)""",
                   [(40,99,'t0','Yesterday comet',start-1,0,0),(41,99,'t1','Midnight comet',start,0,1),
                    (42,99,'t2','Noon comet',utc,1,0),(43,99,'t3','Late comet',start+86399,0,0),
                    (44,99,'t4','Tomorrow comet',start+86400,0,1),(45,saved,'t5','Saved comet',utc-60,0,0)])
noon = dict(os.environ, TZ=f'RIL{-offset:+d}')
def today(*args):
    p = subprocess.run([app,*args,'--scope','today','--db',path,'--json'], env=noon, capture_output=True)
    assert p.returncode == 0, p
    return json.loads(p.stdout)
ids = lambda *args: [a['id'] for a in today(*args)['items']]
assert ids('articles') == ['43','42','45','41'], ids('articles')
assert ids('articles','--unread') == ['43','45','41']
assert ids('articles','--starred') == ['41']
assert ids('articles','--account','99') == ['43','42','41']
assert ids('articles','--account','1') == []
assert ids('search','comet','--mode','exact') == ['43','42','45','41']
assert ids('search','comet') == ['43','42','45','41']
first = today('articles','--limit','2')
assert [a['id'] for a in first['items']] == ['43','42'] and first['next']
rest = today('articles','--limit','2','--after',first['next'])
assert [a['id'] for a in rest['items']] == ['45','41'] and rest['next'] is None
with db:
    db.execute('DELETE FROM articles WHERE id BETWEEN 40 AND 45')

# A running primary on the default database must not receive query requests.
env = dict(os.environ, QT_QPA_PLATFORM='offscreen', QT_QUICK_BACKEND='software')
if os.getuid() == 0:
    env['QTWEBENGINE_CHROMIUM_FLAGS'] = '--no-sandbox --disable-gpu'
gui = subprocess.Popen([app,'--add','http://127.0.0.1:1/?token=SECRET'], env=env)
try:
    for _ in range(100):
        assert gui.poll() is None
        p = subprocess.run([app,'status','--json'],capture_output=True)
        if p.returncode == 0 and json.loads(p.stdout)['unread'] == 1:
            break
        time.sleep(0.05)
    assert json.loads(p.stdout)['unread'] == 1
    saved = json.loads(subprocess.check_output([app,'articles','--scope','read-later','--json']))
    item = saved['items'][0]
    assert 'SECRET' not in item['title']
    for options in [[], ['--json']]:
        assert b'SECRET' not in subprocess.check_output([app,'article',item['id'],*options])
    assert query('status')['unread'] == 2
    assert query('search','planet','--limit','1')['next'] == '100:9007199254740993'
    # Never forwarded to the primary either, while "--" still saves the word as a host.
    saved = lambda: len(json.loads(subprocess.check_output([app,'articles','--scope','read-later','--json']))['items'])
    before = saved()
    assert subprocess.run([app,'-reverse','help'],env=env,capture_output=True).returncode == 2
    assert subprocess.run([app,'-reverse','--','status'],env=env,capture_output=True).returncode == 0
    for _ in range(100):
        if saved() == before + 1: break
        time.sleep(0.05)
    assert saved() == before + 1
    assert gui.poll() is None
finally:
    gui.terminate()
    gui.wait(timeout=3)

assert os.stat(path).st_mode & 0o777 == 0o640
with db:
    db.execute('ALTER TABLE pending_actions RENAME COLUMN delivery_started TO legacy')
run('status',code=1)
with db:
    db.execute('ALTER TABLE pending_actions RENAME COLUMN legacy TO delivery_started')
assert query('status')['unread'] == 2
with db:
    db.execute('ALTER TABLE feeds RENAME COLUMN reading_mode TO legacy')
run('status',code=1)
with db:
    db.execute('ALTER TABLE feeds RENAME COLUMN legacy TO reading_mode')
assert query('status')['unread'] == 2
with db:
    db.execute('ALTER TABLE folders RENAME COLUMN parent_id TO legacy')
run('status',code=1)
with db:
    db.execute('ALTER TABLE folders RENAME COLUMN legacy TO parent_id')
assert query('status')['unread'] == 2
with db:
    db.execute('ALTER TABLE articles RENAME COLUMN filtered TO legacy')
run('status',code=1)
with db:
    db.execute('ALTER TABLE articles RENAME COLUMN legacy TO filtered')
assert query('status')['unread'] == 2
# A version 4 library, as an older window that is still open keeps it after a package upgrade.
with db:
    db.execute('DROP INDEX articles_published')
    db.execute('UPDATE schema_version SET version=4')
assert query('status')['unread'] == 2
assert db.execute('SELECT version FROM schema_version').fetchone() == (4,)
with db:
    db.execute('UPDATE schema_version SET version=1')
assert 'Open it once' in run('status',code=1)
assert db.execute('SELECT version FROM schema_version').fetchone() == (1,)
PY

# Write commands (RILL-47) run in the open window or, without one, in the command-line process itself.
python3 - "$app" "$opml" "$home" <<'PY'
import hashlib, json, os, shutil, signal, sqlite3, subprocess, sys, threading, time
import xml.etree.ElementTree as ET
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

app, opml, home = sys.argv[1:]
W = os.path.join(home, 'write.db')
env = {k: v for k, v in os.environ.items() if k != 'QT_QPA_PLATFORM'}   # no display: the CLI goes offscreen itself
env['QT_QUICK_BACKEND'] = 'software'
if os.getuid() == 0:
    env['QTWEBENGINE_CHROMIUM_FLAGS'] = '--no-sandbox --disable-gpu'
gui_env = dict(env, QT_QPA_PLATFORM='offscreen')

paragraph = ('<p>The telescope array recorded a faint signal from the outer edge of the galaxy, and the team spent '
             'several weeks ruling out interference from satellites, weather and their own equipment.</p>')
article = ('<html><head><title>Signal report</title></head><body><article><h1>Signal report</h1>'
           + paragraph * 12 + '</article></body></html>').encode()
def rss(title, base, guid):
    return (f'<rss><channel><title>{title}</title><item><guid>{guid}-1</guid><title>First {title}</title>'
            f'<link>{base}/article.html</link><description>Short</description></item>'
            f'<item><guid>{guid}-2</guid><title>Second {title}</title><link>{base}/missing</link></item>'
            '</channel></rss>').encode()

class Handler(BaseHTTPRequestHandler):
    def log_message(self, *args): pass
    def do_GET(self):
        path = self.path.split('?')[0]
        if path.startswith('/slow'): time.sleep(3)
        if path.startswith('/sloth'): time.sleep(6)
        routes = {
            '/feed.xml': (rss('Site', base, 'f'), 'application/rss+xml'),
            '/other.xml': (rss('Other', base, 'o'), 'application/rss+xml'),
            '/third.xml': (rss('Third', base, 't'), 'application/rss+xml'),
            '/slow.xml': (rss('Slow', base, 's'), 'application/rss+xml'),
            '/slow2.xml': (rss('Slow two', base, 's2'), 'application/rss+xml'),
            '/sloth.xml': (rss('Sloth', base, 'z'), 'application/rss+xml'),
            '/page.html': (b'<html><head><link rel="alternate" type="application/rss+xml" title="Site feed" '
                           b'href="/feed.xml"></head><body>Home</body></html>', 'text/html'),
            '/article.html': (article, 'text/html'),
        }
        if path not in routes:
            self.send_response(404); self.send_header('Content-Length', '0'); self.end_headers(); return
        body, kind = routes[path]
        self.send_response(200)
        self.send_header('Content-Type', kind)
        self.send_header('Content-Length', str(len(body)))
        self.end_headers()
        try:
            self.wfile.write(body)
        except (BrokenPipeError, ConnectionResetError):
            pass   # a client that timed out

server = ThreadingHTTPServer(('127.0.0.1', 0), Handler)
threading.Thread(target=server.serve_forever, daemon=True).start()
base = f'http://127.0.0.1:{server.server_port}'

def cli(*args, code=0, db=W, cwd=None, given=None):
    p = subprocess.run([app, *args, '--db', db], input=given, capture_output=True, env=env, cwd=cwd, timeout=150)
    assert p.returncode == code, (args, p)
    if code == 2:
        assert not p.stdout and p.stderr, (args, p)
    return p
def js(*args, **kw):
    out = json.loads(cli(*args, '--json', **kw).stdout)
    assert out['version'] == 1, out
    return out
def ids(*args):
    return [row['id'] for row in js('articles', *args)['items']]
def feed_ids(url):
    return [row['id'] for row in js('feeds')['items'] if row['title'] == url]

# A missing library is never created, and nothing reaches the network for it.
cli('star', '1', code=1, db=os.path.join(home, 'missing.db'))
assert not os.path.exists(os.path.join(home, 'missing.db'))
assert subprocess.run([app, '--db', W, '--import', opml], env=env, capture_output=True).returncode == 0

# Usage errors exit 2 before touching the library.
for args in [('star',), ('star', 'x'), ('star', '0'), ('read', '1', '--timeout', '0'), ('read', '1', '--timeout', '601'),
             ('star', '1', '--yes'), ('unsubscribe', '3'), ('refresh', '--account', '1', '--feed', '1'),
             ('sync', '--feed', '1'), ('export', '--json'), ('export', '--read-later', '--json'),
             ('export', '--read-later', '--account', '1'), ('save', 'https://example.org', '--read-later'), ('article', '1', '--full', '--unread'), ('save',),
             ('subscribe', 'https://example.org', '--feed', '1'), ('import',),
             ('save', '--stdin', 'https://example.org'), ('discover', '--stdin'), ('articles', '--stdin')]:
    cli(*args, code=2, given=b'https://example.org')
for given in [b'', b' \n', b'https://example.org/a\nhttps://example.org/b\n', b'x' * (2 << 20)]:
    cli('save', '--stdin', code=2, given=given)

# Without a window: discover, subscribe, flags, save and full articles.
found = js('discover', f'{base}/page.html')['items']
assert found == [{'url': f'{base}/feed.xml', 'title': 'Site feed', 'feed': False}], found
assert js('discover', f'{base}/feed.xml')['items'][0]['feed'] is True
assert cli('discover', f'{base}/page.html').stdout.decode() == f'link\t{base}/feed.xml\tSite feed\n'
assert 'discover' in cli('subscribe', f'{base}/page.html', code=1).stderr.decode()
sub = js('subscribe', f'{base}/feed.xml')
feed = sub['item']['id']
assert sub['command'] == 'subscribe' and sub['item']['accountId'] == '1', sub
assert 'Already subscribed' in cli('subscribe', f'{base}/feed.xml', code=1).stderr.decode()
assert len([f for f in js('feeds')['items'] if f['id'] == feed]) == 1
first, second = sorted(ids('--scope', f'feed:{feed}'), key=int)

assert '999999' in cli('star', first, second, '999999', code=1).stderr.decode()
assert ids('--starred') == []
assert js('star', first, second, second) == {'version': 1, 'command': 'star', 'changed': 2}
assert js('star', first)['changed'] == 0
assert cli('read', first).stdout.decode() == 'Changed: 1\n'
assert js('unread', first, '--account', '1')['changed'] == 1
cli('read', first, '--account', '2', code=1)
assert js('status')['unread'] == 2

full = js('article', first, '--full')['item']
assert 'telescope array' in full['body'] and full['id'] == first, full
assert 'telescope array' not in js('article', second)['item']['body']
assert 'No article' in cli('article', '999999', '--full', code=1).stderr.decode()
cli('article', second, '--full', code=1)   # the page is missing: nothing stored
assert js('article', second)['item']['body'] == ''

saved = js('save', f'{base}/article.html')['item']
assert saved['extracted'] is True, saved
assert 'telescope array' in js('article', saved['id'])['item']['body']
p = cli('save', f'{base}/missing', '--json')
link = json.loads(p.stdout)['item']
assert link['extracted'] is False and 'Saved the link only' in p.stderr.decode(), p
assert link['id'] in ids('--scope', 'read-later')
assert cli('save', f'{base}/article.html').stdout.decode() == f'{saved["id"]}\textracted\n'

# A section of a saved page is that page. An address on standard input stays out of the process list, where
# other users could read it, in this process and in the ones that extract the page.
assert js('save', f'{base}/article.html#part')['item']['id'] == saved['id']
assert js('save', '--stdin', given=f'{base}/article.html#part'.encode())['item'] == saved
mark = f'private={os.getpid()}x'   # not that of another run of this test
secret = f'{base}/article.html?{mark}'
p = subprocess.Popen([app, '--stdin', 'save', '--db', W, '--json'], env=env, stdin=subprocess.PIPE, stdout=subprocess.PIPE)
p.stdin.write(secret[:-len(mark)].encode()); p.stdin.flush()
time.sleep(0.5)   # the address is whole only once the input ends
p.stdin.write(f'{mark}\n'.encode()); p.stdin.close()
def command_lines():
    if sys.platform == 'darwin':   # no /proc
        for line in subprocess.check_output(['/bin/ps', '-axww', '-o', 'pid=', '-o', 'args=']).splitlines():
            pid, _, arguments = line.strip().partition(b' ')
            yield int(pid), arguments
    for path in Path('/proc').glob('[0-9]*/cmdline'):
        try: yield int(path.parent.name), path.read_bytes()
        except OSError: continue
seen, own = [], 0
while p.poll() is None:
    for pid, arguments in command_lines():
        own += pid == p.pid and b'--stdin' in arguments
        if mark.encode() in arguments: seen.append(arguments)
    time.sleep(0.02)
item = json.loads(p.stdout.read())['item']
assert p.returncode == 0 and item['extracted'] is True and item['id'] != saved['id'], item
assert js('save', secret)['item'] == item   # stored whole
assert not seen, seen
assert own or sys.platform != 'darwin' and not Path('/proc/self/cmdline').exists(), 'the save was not looked at'

# Import resolves a relative path against the caller; export writes OPML, and replaces a file only with --yes.
work = Path(home, 'work'); work.mkdir()
(work / 'more.opml').write_text(f'<opml version="2.0"><body><outline text="Third" xmlUrl="{base}/third.xml"/></body></opml>')
assert js('import', 'more.opml', cwd=work) == {'version': 1, 'command': 'import', 'imported': 1, 'folders': 0, 'skipped': 0}
assert cli('import', 'more.opml', cwd=work).stdout.decode() == 'Imported 0 feeds in 0 folders (1 skipped)\n'
cli('import', 'absent.opml', code=1, cwd=work)
urls = {o.get('xmlUrl') for o in ET.fromstring(cli('export').stdout).iter('outline') if o.get('xmlUrl')}
assert f'{base}/feed.xml' in urls and f'{base}/third.xml' in urls and len(urls) == 5, urls
out = work / 'subs.opml'
assert js('export', str(out))['exported'] == 5
cli('export', str(out), code=2)
assert cli('export', str(out), '--yes').stdout.decode() == 'Exported 5 feeds\n'

# Read Later as JSON, with sync never set up. Page texts are not in it.
kept = json.loads(cli('export', '--read-later').stdout)
assert (kept['format'], kept['version'], kept['recovered_notes']) == ('rill-readlater-export', 1, []), kept
with sqlite3.connect(W) as source:
    saved_urls = {row[0] for row in source.execute("SELECT a.url FROM articles a JOIN feeds f ON f.id = a.feed_id "
                                                   "JOIN accounts c ON c.id = f.account_id WHERE c.kind = 'readlater'")}
assert saved_urls and {i['url'] for i in kept['items']} == saved_urls, (saved_urls, kept)
assert set(kept['items'][0]) == {'uid', 'uids', 'url', 'title', 'saved_at', 'read', 'starred', 'tags', 'highlights'}, kept
out = work / 'later.json'
assert js('export', '--read-later', str(out)) == {'version': 1, 'command': 'export', 'exported': len(saved_urls),
                                                  'recovered_notes': 0, 'unreadable': 0}
assert json.loads(out.read_text(encoding='utf-8')) == kept
out.write_text('mine')
cli('export', '--read-later', str(out), code=2)
assert out.read_text() == 'mine'
assert cli('export', '--read-later', str(out), '--yes').stdout.decode() == f'Exported {len(saved_urls)} saved links and 0 recovered notes\n'
# A library this version has not upgraded yet has no answer, rather than half of one.
older = work / 'older.db'
with sqlite3.connect(W) as source: source.execute('VACUUM INTO ?', (str(older),))
with sqlite3.connect(older) as copy: copy.execute('UPDATE schema_version SET version = 8')
assert b'Open it in Rill once' in cli('export', '--read-later', str(work / 'none.json'), code=1, db=str(older)).stderr
assert not (work / 'none.json').exists()

refreshed = js('refresh', '--feed', feed)
assert refreshed['accounts'] == [{'id': '1', 'ok': True}], refreshed
assert js('sync') == {'version': 1, 'command': 'sync', 'accounts': [], 'pending': 0}
cli('sync', '--account', '1', code=1)

third = [f['id'] for f in js('feeds')['items'] if f['title'] == 'Third'][0]
assert js('refresh', '--feed', third)['accounts'][0]['ok']   # an import does not fetch
cli('star', sorted(ids('--scope', f'feed:{third}'), key=int)[0])
gone = js('unsubscribe', third, '--yes')['item']
assert gone == {'id': third, 'articles': 2, 'starred': 1}, gone
assert third not in [f['id'] for f in js('feeds')['items']]
cli('unsubscribe', third, '--yes', code=1)

# A timeout is bounded, and a retry cannot subscribe twice.
slow_feed = js('subscribe', f'{base}/slow2.xml', '--timeout', '30')['item']['id']
start = time.monotonic()
assert 'Timed out' in cli('refresh', '--feed', slow_feed, '--timeout', '1', code=1).stderr.decode()
assert time.monotonic() - start < 2.5
js('unsubscribe', slow_feed, '--yes')
start = time.monotonic()
assert 'Timed out' in cli('subscribe', f'{base}/slow.xml', '--timeout', '1', code=1).stderr.decode()
assert time.monotonic() - start < 10
assert js('subscribe', f'{base}/slow.xml')['item']['id']
assert len([f for f in js('feeds')['items'] if f['title'] == 'Slow']) == 1

# While one command-line Rill owns the library, another one's request is served by it, not queued behind it.
slow = [f['id'] for f in js('feeds')['items'] if f['title'] == 'Slow'][0]
busy = subprocess.Popen([app, 'refresh', '--feed', slow, '--db', W], env=env, stdout=subprocess.PIPE)
time.sleep(0.8)
start = time.monotonic()
assert js('unstar', second)['changed'] == 1
assert time.monotonic() - start < 2.5
assert busy.wait(timeout=30) == 0

# A command that took the library answers on its own timeline. A longer request it took over is handed
# back, and its client finishes it after taking the lock.
(work / 'sloth.opml').write_text(f'<opml version="2.0"><body><outline text="Sloth" xmlUrl="{base}/sloth.xml"/></body></opml>')
assert js('import', 'sloth.opml', cwd=work)['imported'] == 1
sloth = [f['id'] for f in js('feeds')['items'] if f['title'] == 'Sloth'][0]
start = time.monotonic()
short = subprocess.Popen([app, 'refresh', '--feed', slow, '--db', W], env=env, stdout=subprocess.PIPE)
time.sleep(1)
long = subprocess.Popen([app, 'refresh', '--feed', sloth, '--db', W, '--json'], env=env, stdout=subprocess.PIPE)
assert short.wait(timeout=30) == 0
assert time.monotonic() - start < 5.5
out, _ = long.communicate(timeout=60)
assert long.returncode == 0 and json.loads(out)['accounts'] == [{'id': '1', 'ok': True}], out

# Commands racing without a window: each one either owns the library or reaches the one that does,
# including one that is just exiting.
for _ in range(3):
    racers = [subprocess.Popen([app, ('star', 'unstar')[i % 2], first, '--db', W], env=env,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE) for i in range(8)]
    for r in racers:
        out, err = r.communicate(timeout=60)
        assert r.returncode == 0, (out, err)
cli('star', first)   # a known state again

def lock_owner():
    key = os.path.realpath(W)
    sock = os.path.join(os.environ['XDG_RUNTIME_DIR'], 'rill.sock-' + hashlib.sha256(key.encode()).hexdigest()[:16])
    try:
        return int(Path(sock + '.lock').read_text().split()[0])
    except (OSError, ValueError, IndexError):
        return None
def wait_for_window(gui):
    for _ in range(200):
        assert gui.poll() is None
        if lock_owner() == gui.pid: return
        time.sleep(0.05)
    raise AssertionError('the window never took the lock')

# With the window open, every command is forwarded to it, and the window stays open.
gui = subprocess.Popen([app, '--db', W], env=gui_env)
try:
    wait_for_window(gui)
    assert '999999' in cli('unstar', first, '999999', code=1).stderr.decode()
    assert js('unstar', first, second)['changed'] == 1
    assert ids('--starred') == []
    assert js('subscribe', f'{base}/other.xml')['item']['id']
    assert 'Already subscribed' in cli('subscribe', f'{base}/other.xml', code=1).stderr.decode()
    assert 'Timed out' in cli('subscribe', f'{base}/slow2.xml', '--timeout', '1', code=1).stderr.decode()
    time.sleep(3)   # the window dropped the abandoned request
    assert len([f for f in js('feeds')['items'] if f['title'] == 'Slow two']) == 0
    assert js('subscribe', f'{base}/slow2.xml')['item']['id']
    assert len([f for f in js('feeds')['items'] if f['title'] == 'Slow two']) == 1
    other = [f['id'] for f in js('feeds')['items'] if f['title'] == 'Other'][0]
    entry = sorted(ids('--scope', f'feed:{other}'), key=int)[0]
    assert 'telescope array' in js('article', entry, '--full')['item']['body']
    later = js('save', f'{base}/missing')['item']
    assert later['extracted'] is False and later['id'] in ids('--scope', 'read-later')
    assert js('refresh', '--feed', other)['accounts'] == [{'id': '1', 'ok': True}]
    assert js('sync')['pending'] == 0
    (work / 'again.opml').write_text(f'<opml version="2.0"><body><outline text="T" xmlUrl="{base}/third.xml"/></body></opml>')
    assert js('import', 'again.opml', cwd=work)['imported'] == 1
    third = [f['id'] for f in js('feeds')['items'] if f['title'] == 'T'][0]
    assert js('unsubscribe', third, '--yes')['item']['articles'] == 0
    racers = [subprocess.Popen([app, verb, first, '--db', W, '--json'], env=env, stdout=subprocess.PIPE)
              for verb in ('star', 'read', 'star', 'read')]
    assert all(r.wait(timeout=30) == 0 for r in racers)
    assert first in ids('--starred') and first not in ids('--unread')
    # A window too busy to acknowledge in time never applies the request, and the command says so.
    gui.send_signal(signal.SIGSTOP)
    try:
        p = cli('star', second, '--timeout', '1', code=1)
        assert p.stderr.decode().startswith('The running Rill did not acknowledge the request in time, so it will not apply it.'), p
        time.sleep(2)
    finally:
        gui.send_signal(signal.SIGCONT)
    time.sleep(0.5)
    assert second not in ids('--starred')
    assert gui.poll() is None
finally:
    gui.terminate()
    gui.wait(timeout=5)

# A window started with --socket still owns the library: commands and other launches go to it
# instead of opening the library a second time.
def library_owner():
    try:
        return int(Path(os.path.realpath(W) + '.rill.lock').read_text().split()[0])
    except (OSError, ValueError, IndexError):
        return None
custom = os.path.join(os.environ['XDG_RUNTIME_DIR'], 'custom.sock')
gui = subprocess.Popen([app, '--db', W, '--socket', custom], env=gui_env)
try:
    # It takes the library lock before it records its socket. Paused in between, it would leave the
    # record of the window before it.
    record = Path(os.path.realpath(W) + '.rill.socket')
    for _ in range(200):
        assert gui.poll() is None
        if library_owner() == gui.pid and record.exists() and record.read_text().strip() == custom: break
        time.sleep(0.05)
    assert library_owner() == gui.pid and record.read_text().strip() == custom
    # A paused window cannot apply the star: a second writer would have.
    gui.send_signal(signal.SIGSTOP)
    try:
        p = cli('star', second, '--timeout', '1', code=1)
        assert 'did not acknowledge' in p.stderr.decode(), p
    finally:
        gui.send_signal(signal.SIGCONT)
    time.sleep(0.5)
    assert second not in ids('--starred')
    assert js('star', second)['changed'] == 1
    assert second in ids('--starred')
    assert js('unstar', second)['changed'] == 1
    # A command from another environment (cron, su) derives another socket and still reaches the window.
    gui.send_signal(signal.SIGSTOP)
    try:
        p = subprocess.run([app, 'star', second, '--timeout', '1', '--db', W], capture_output=True, timeout=30,
                           env={k: v for k, v in env.items() if k != 'XDG_RUNTIME_DIR'})
        assert p.returncode == 1 and b'did not acknowledge' in p.stderr, p
    finally:
        gui.send_signal(signal.SIGCONT)
    time.sleep(0.5)
    assert second not in ids('--starred')
    before = len(ids('--scope', 'read-later'))
    for socket_args in (['--socket', os.path.join(os.environ['XDG_RUNTIME_DIR'], 'other.sock')], []):
        launch = subprocess.run([app, '--db', W, *socket_args, '--add', f'{base}/missing?{len(socket_args)}'],
                                env=gui_env, capture_output=True, timeout=30)
        assert launch.returncode == 0, launch
    for _ in range(100):
        if len(ids('--scope', 'read-later')) == before + 2: break
        time.sleep(0.05)
    assert len(ids('--scope', 'read-later')) == before + 2
    assert library_owner() == gui.pid and gui.poll() is None
finally:
    gui.terminate()
    gui.wait(timeout=5)
# A killed window leaves its lock stale and its socket record behind: the next command takes the library.
assert js('star', second)['changed'] == 1
assert js('unstar', second)['changed'] == 1

# Launching the window while a command runs waits for it, then opens the window as usual.
before = len(ids('--scope', 'read-later'))
busy = subprocess.Popen([app, 'refresh', '--feed', slow, '--db', W], env=env, stdout=subprocess.PIPE)
time.sleep(0.8)
gui = subprocess.Popen([app, '--db', W, '--add', f'{base}/missing?launch'], env=gui_env, stderr=subprocess.PIPE)
try:
    assert busy.wait(timeout=30) == 0
    wait_for_window(gui)
    for _ in range(100):
        if len(ids('--scope', 'read-later')) == before + 1: break
        time.sleep(0.05)
    assert len(ids('--scope', 'read-later')) == before + 1
finally:
    gui.terminate()
    gui.wait(timeout=5)
assert b'Waiting for a Rill command' in gui.stderr.read()

# rill open (RILL-48) shows an article in the window, which marks it read and comes forward. Without a
# window it starts one, but never without a display, and never for an unknown article.
pair = sorted(ids(), key=int)[:2]
assert js('unread', *pair)['changed'] >= 0 and set(pair) <= set(ids('--unread'))
target, follow = pair
assert 'No article with that ID' in cli('open', '999999', code=1).stderr.decode()
assert cli('open', 'x', code=2)
if sys.platform == 'darwin':
    print('tst_cli: skipped on macOS: open without a display, because Rill looks for one only on Linux and starts a window here', flush=True)
else:
    p = cli('open', target, code=1)   # this environment has no display
    assert b'no display' in p.stderr and lock_owner() is None and target in ids('--unread'), p
readlater = [a['id'] for a in js('accounts')['items'] if a['kind'] == 'readlater'][0]
assert 'No article with that ID' in cli('open', target, '--account', readlater, code=1).stderr.decode()
assert lock_owner() is None
# The started window outlives the command, which must not leave it holding the caller's pipes:
# capture_output reads them to the end.
start = time.monotonic()
p = subprocess.run([app, 'open', target, '--db', W, '--json'], env=gui_env, capture_output=True, timeout=60)
assert p.returncode == 0, p
assert time.monotonic() - start < 30
window = lock_owner()
assert window, 'open started no window'
# It names the window's process, which some compositors must be asked to focus.
assert json.loads(p.stdout) == {'command': 'open', 'item': {'id': target}, 'window': {'pid': window}, 'version': 1}, p
try:
    assert target not in ids('--unread')
    # The window that is open now gets the next request, and stays the only writer.
    p = subprocess.run([app, 'open', follow, '--db', W], env=env, capture_output=True, timeout=60)
    assert p.returncode == 0 and p.stdout.decode() == follow + '\n', p
    assert follow not in ids('--unread') and lock_owner() == window
    assert 'No article with that ID' in cli('open', '999999', code=1).stderr.decode()
finally:
    os.kill(window, signal.SIGTERM)
    for _ in range(100):
        try:
            os.kill(window, 0)
        except ProcessLookupError:
            break
        time.sleep(0.05)
# Run from an AppImage, open starts the image, not the binary in the image's mount that goes away with it.
# An installed Rill run from another AppImage's terminal sees that image's APPIMAGE and APPDIR: it ignores them.
image = work / 'Rill.AppImage'
image.write_text(f'#!/bin/sh\necho "$@" > "{work}/image-started"\nexec "{app}" "$@"\n')
image.chmod(0o755)
# The image's mount: AppRun's own folder, or for a build the folder two levels above the binary.
mount = os.path.dirname(app) if os.path.basename(app) == 'AppRun' else os.path.dirname(os.path.dirname(app))
for appdir, from_image in ((str(work), False), (mount, True)):
    (work / 'image-started').unlink(missing_ok=True)
    assert js('unread', follow)['changed'] == 1
    p = subprocess.run([app, 'open', follow, '--db', W], env=dict(gui_env, APPIMAGE=str(image), APPDIR=appdir),
                       capture_output=True, timeout=60)
    window = lock_owner()
    try:
        assert p.returncode == 0, p
        assert (work / 'image-started').exists() == from_image, appdir
        if from_image: assert (work / 'image-started').read_text().split() == ['--db', W]
        assert window and follow not in ids('--unread')
    finally:
        if window: os.kill(window, signal.SIGTERM)
        for _ in range(100):
            try:
                os.kill(window, 0)
            except ProcessLookupError:
                break
            time.sleep(0.05)
server.shutdown()
PY

# A window launch explains a library it cannot open and leaves the file alone. Meanwhile commands and a second
# launch still get their own answer, and without a display or for an import nothing waits for a window.
python3 - "$app" "$home/refused.db" "$opml" <<'PY'
import os, subprocess, sys, time
app, path, opml = sys.argv[1:]
with open(path, 'wb') as f: f.write(b'x' * 8192)
def content():
    with open(path, 'rb') as f: return f.read()
before = content()
bare = {k: v for k, v in os.environ.items() if k not in ('QT_QPA_PLATFORM', 'DISPLAY', 'WAYLAND_DISPLAY')}
shown = dict(bare, QT_QPA_PLATFORM='offscreen', QTWEBENGINE_CHROMIUM_FLAGS='--no-sandbox --disable-gpu')
def run(env, *args):
    return subprocess.run([app, *args], env=env, capture_output=True, text=True, timeout=60)
if sys.platform == 'darwin':
    print('tst_cli: skipped on macOS: a damaged library without a display, because Rill looks for one only on Linux and shows its error window here', flush=True)
else:
    p = run(bare, '--db', path)
    assert p.returncode == 1 and 'display' in p.stderr, p
p = run(shown, '--db', path, '--import', opml)
assert p.returncode == 2 and 'Cannot open database' in p.stderr, p
log = path + '.log'
with open(log, 'wb') as err:
    window = subprocess.Popen([app, '--db', path], env=shown, stdout=err, stderr=err)
second = None
try:
    for _ in range(300):
        with open(log) as f:
            if 'Cannot open database' in f.read(): break
        assert window.poll() is None
        time.sleep(0.1)
    time.sleep(2)
    assert window.poll() is None, 'the error window closed by itself'
    p = run(bare, 'star', '1', '--db', path, '--timeout', '20')
    assert p.returncode == 1 and 'Cannot open database' in p.stderr, p
    second = subprocess.Popen([app, '--db', path], env=shown, stderr=subprocess.PIPE, text=True)
    # Blocks until the second launch reports, and the harness limits the whole test.
    assert any('Cannot open database' in line for line in second.stderr), 'the second launch said nothing'
finally:
    for p in (window, second):
        if p:
            p.terminate()
            p.wait(30)
with open(log) as f: text = f.read()
assert 'qrc:' not in text and '.qml' not in text, text
assert content() == before
PY
echo "tst_cli: all checks passed with $app"
