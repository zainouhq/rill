#!/usr/bin/env bash
# Exercise the packaged entry point without a display or an existing Rill session.
set -euo pipefail
app=$1
opml=$2
home=$(mktemp -d)
# A short runtime dir under /tmp whatever TMPDIR is, so the socket never needs the /tmp/rill-<uid> alias.
run=$(mktemp -d /tmp/rill-cli-XXXXXX)
trap 'rm -rf -- "$home" "$run"' EXIT
export HOME="$home" XDG_RUNTIME_DIR="$run" XDG_CONFIG_HOME="$home/config"
export XDG_DATA_HOME="$home/data" XDG_CACHE_HOME="$home/cache"
unset DISPLAY WAYLAND_DISPLAY QT_QPA_PLATFORM OMARCHY_LOOK_SCREENSHOT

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
expect_result 1 "a display or running Rill instance is required"
# Qt removes some options itself, depending on the platform: the GUI parser catches the word after them.
expect_result 2 "cannot be combined with status" -reverse status
expect_result 2 "Unknown command: help" -reverse help

# A query must never initialize Qt Quick or create/migrate a database.
export QT_QPA_PLATFORM=invalid
status=0
"$app" status --db "$home/missing" --json >"$home/out" 2>"$home/err" || status=$?
test "$status" = 1 && test ! -e "$home/missing" && test ! -s "$home/out" && test -s "$home/err" || exit 1
test "$("$app" --db "$home/feeds.db" articles --json)" = '{"command":"articles","items":[],"next":null,"version":1}'

# The packaging job already ran the fixture suite before bundling. Avoid
# extracting the entire AppImage again for every synthetic query.
if [[ ${APPIMAGE_EXTRACT_AND_RUN:-} == 1 ]]; then exit 0; fi

python3 - "$app" "$home/feeds.db" <<'PY'
import json, os, sqlite3, subprocess, sys, time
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

assert run('articles') == ''
# A query on a closed library leaves no WAL files behind.
assert not Path(path + '-wal').exists() and not Path(path + '-shm').exists()
link = Path(path).with_name('link.db')
link.symlink_to(path)
assert subprocess.run([app, 'status', '--db', str(link)], capture_output=True).returncode == 0
assert not Path(path + '-wal').exists() and not Path(path + '-shm').exists()
link.unlink()
# Another read-only reader leaves empty WAL files. The next query removes them too.
reader = sqlite3.connect(f'file:{path}?mode=ro', uri=True)
reader.execute('SELECT count(*) FROM articles').fetchone()
reader.close()
assert Path(path + '-wal').exists()
assert run('status') == 'Unread: 0\n'
assert not Path(path + '-wal').exists() and not Path(path + '-shm').exists()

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
    db.execute("INSERT INTO accounts(id,kind,name,auth_token,endpoint) VALUES(99,'miniflux','Work','SECRET','SECRET')")
    db.execute("INSERT INTO feeds(id,account_id,title,url) VALUES(99,99,'日本語','https://SECRET')")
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
with db:
    db.execute('UPDATE schema_version SET version=1')
assert 'Open it once' in run('status',code=1)
assert db.execute('SELECT version FROM schema_version').fetchone() == (1,)
PY
