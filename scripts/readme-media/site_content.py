"""The made-up web that the README pictures show: feeds, the pages they link to and two FreshRSS servers.

Every publication, place, writer and account here is invented, every host is under the reserved .example domain, and
the server listens on loopback only. The pictures on the pages are drawn below.
"""
import html
import io
import json
import threading
import time
import urllib.parse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

from PIL import Image, ImageDraw

MINUTE, HOUR, DAY = 60, 3600, 86400

# host: (title, icon color, (page background, page accent), byline)
SITES = {
    'ostrey.example': ('Ostrey Harbour Log', '#2f6f8f', ('#eef5f7', '#1d5f7f'), 'Oda Fenmarrow'),
    'marrowfen.example': ('Marrowfen Walks', '#5b8c3e', ('#f3f6ea', '#4b7430'), 'Jory Tallowmere'),
    'tinderlight.example': ('Tinderlight Type', '#b5532c', ('#fbf1ea', '#a04420'), 'Wim Quillenby'),
    'kettlerivet.example': ('Kettle & Rivet', '#8a6a2f', ('#f8f3e6', '#7a5a20'), 'Pell Harrowick'),
    'quillport.example': ('Quillport Systems', '#6a55b0', ('#f2f0fa', '#5a45a0'), 'Tam Oxwither'),
    'hobbin.example': ('Hobbin Valley Weather', '#3f7fbf', ('#edf4fb', '#2c6aa8'), 'Hobbin station'),
    'pellbrook.example': ('Pellbrook Bakes', '#c98a3a', ('#fdf5e8', '#9a6218'), 'Isolde Crumbwell'),
    'fenwalkers.example': ('Fenwalkers Route Board', '#3f8f6f', ('#ecf6f1', '#2c7a5a'), 'Route group'),
}

# The local subscriptions, by folder.
LOCAL = {'Outdoors': ['ostrey.example', 'marrowfen.example'], 'Making': ['tinderlight.example', 'kettlerivet.example'],
         'Computers': ['quillport.example']}
# host: (account name, user, API password, subscriptions by category)
FRESHRSS = {
    'rss.home.example': ('FreshRSS Home', 'oda', 'sample-password', {'Everyday': ['hobbin.example', 'pellbrook.example']}),
    'rss.club.example': ('FreshRSS Club', 'route-board', 'sample-password', {'Club': ['fenwalkers.example']}),
}

FERRY = '''The Ostrey ferry has no timetable. You walk to the end of the stone pier, ring the brass bell twice, and wait for
someone on the far side to put down their tea.
|It has worked this way for as long as anyone can remember. The crossing takes eleven minutes when the water is flat and
closer to twenty when it is not. In between, there is nothing to do but look at the harbour.
|#Two rings, one boat
|One ring means a parcel. Two rings mean a passenger. Three rings have been heard only once, on the morning a goat had to be
moved before lunch.
|The boat itself is painted every spring in whatever colour the chandler has left over. This year it is a dark blue that looks
black until the sun reaches it.
|#Why nobody wants an app
|A booking page was tried for one summer. It sent people to the pier at exact times, all of them annoyed to find a tide in the
way. The bell came back in September, and with it the habit of arriving early and staying to talk.'''

# host: [(age, slug, title, paragraphs, picture or None)], newest first. A paragraph that starts with # is a heading.
POSTS = {
    'ostrey.example': [
        (12 * MINUTE, 'bell-ferry', 'The ferry that still runs on a bell', FERRY, 'harbour'),
        (7 * HOUR, 'fog-horn', 'A week of listening for the fog horn', 'Seven mornings, one low note, and a notebook full of times that do not quite agree.', 'fog'),
        (2 * DAY, 'rope-shed', 'What the rope shed smells like in winter', 'Tar, mostly. Then salt, then somebody’s lunch.', None)],
    'marrowfen.example': [
        (55 * MINUTE, 'boardwalk', 'The long boardwalk is open again', '''After two winters of repairs you can cross the whole
fen without getting your boots wet. Mostly.|The new planks are pale and still smell of the sawmill. By next year they will be
as grey as the rest and nobody will know where the gap was.|#Where to start|Begin at the north gate while the mist is still
down. The first mile is all reeds and wrens. After the second bench the view opens and you can see the hills.
|#What to bring|Something warm to drink, a hat you do not mind losing, and more time than the map suggests.''', 'hills'),
        (26 * HOUR, 'owl-hour', 'Notes from the owl hour', 'They start before you expect them to, and stop the moment you find your torch.', 'dusk')],
    'tinderlight.example': [
        (2 * HOUR, 'station-signs', 'Lettering for signs you read while walking', '''A good sign has about a second and a half to
do its work.|We walked the same corridor forty times with forty versions of the letter a, and kept the one nobody
noticed.|#Wider than you think|Letters read at an angle look narrower than they are. The fix is to draw them slightly too
wide and trust that people will be passing by.|#Quiet corners|The insides of the letters do most of the work. Open them up
and the word survives bad light, rain and a hurried reader.''', 'letters'),
        (30 * HOUR, 'ink-day', 'The day the ink would not dry', 'Rain on the roof, damp in the paper, and forty cards laid out on every flat surface we own.', None)],
    'kettlerivet.example': [
        (4 * HOUR, 'lamp', 'Mending a reading lamp with one screw', '''The lamp had been leaning since spring. It turned out to
want a single screw and an evening.|Most repairs are like this: an hour of looking, a minute of doing, and a cup of something
hot while the glue thinks about it.''', 'lamp'),
        (3 * DAY, 'drawer', 'A drawer that closes softly', 'Beeswax on the runners and a strip of felt at the back. That is the whole trick.', None)],
    'quillport.example': [
        (5 * HOUR, 'small-server', 'A year with a very small server', '''It sits on a shelf, draws less power than the lamp above
it, and has been restarted twice.|The trick was to ask it to do only three things.|#The three things|Files for the house,
feeds for everyone in it, and a clock that is always right.''', None),
        (28 * HOUR, 'plain-notes', 'Keeping notes in plain text', 'Ten years of notes, one folder, and nothing that needs an update to open.', None)],
    'hobbin.example': [
        (30 * MINUTE, 'frost', 'Clear night, frost in the lower valley', 'Down to minus four by the river before dawn. Cover the late beans and mind the footbridge.', 'dusk'),
        (9 * HOUR, 'week', 'The week ahead: dry, then less so', 'High pressure until Thursday. After that, keep a coat by the door.', None)],
    'pellbrook.example': [
        (3 * HOUR, 'rye', 'A rye loaf for people who forget things', 'No kneading, no timer. It forgives a long walk in the middle.', None),
        (27 * HOUR, 'plum', 'Plum cake, the unhurried version', 'Best on the second day, if there is a second day.', None)],
    'fenwalkers.example': [
        (90 * MINUTE, 'sunday', 'Sunday route: north gate to the mill', 'Meet at the north gate at nine. Eight miles, two stiles, and soup at the mill.', 'hills'),
        (32 * HOUR, 'lift', 'Lifts from the village hall', 'Two cars, seven seats, leaving when the kettle has been washed up.', None)],
}


def picture(kind):
    """A flat landscape or still life. All of them share a frame of 1200 x 600."""
    def scene(sky, body):
        return ('<svg xmlns="http://www.w3.org/2000/svg" width="1200" height="600" viewBox="0 0 1200 600"><defs>'
                f'<linearGradient id="s" x2="0" y2="1"><stop stop-color="{sky[0]}"/><stop offset="1" stop-color="{sky[1]}"/>'
                f'</linearGradient></defs><path fill="url(#s)" d="M0 0h1200v600H0z"/>{body}</svg>')

    def ridge(color, y, amount, seed):
        points = ' '.join(f'L{x} {y + amount * (((x // 100 * 37 + seed * 53) % 17) / 17 - .5):.0f}' for x in range(0, 1300, 100))
        return f'<path fill="{color}" stroke="{color}" stroke-width="30" stroke-linejoin="round" d="M0 620 {points} L1200 620Z"/>'
    boat = ('<path fill="{0}" d="M-90 0H90L62 38H-66Z"/><path fill="#f7efe0" d="M-4-120V-10H-70Z"/>'
            '<path fill="#e9d9bd" d="M6-104V-10H56Z"/><path stroke="#4b3a2c" stroke-width="6" d="M0-128V0"/>')
    if kind == 'harbour':
        water = ''.join(f'<path stroke="#fff" stroke-opacity=".35" stroke-width="4" d="M{(i * 211) % 1040} {430 + i * 19}h{90 + i * 13 % 70}"/>'
                        for i in range(8))
        return scene(('#f4b678', '#fbe3bd'),
                     '<circle cx="860" cy="250" r="62" fill="#fff4dc"/>' + ridge('#a9a5b5', 330, 90, 3) + ridge('#7d8ca3', 370, 60, 5)
                     + '<path fill="#2f6f8f" d="M0 400h1200v200H0z"/>' + water
                     + '<path fill="#5d5046" d="M0 470h430v34H0zM60 504h26v96H60zM210 504h26v96h-26zM360 504h26v96h-26z"/>'
                     '<path fill="#3b322c" d="M372 372h12v100h-12zM372 372h52v10h-52z"/><path fill="#d9a441" d="M404 384q18 2 20 34h8v8h-56v-8h8q2-32 20-34Z"/>'
                     f'<g transform="translate(720 470) scale(1.25)">{boat.format("#1f3b57")}</g>'
                     f'<g transform="translate(980 425) scale(.6)">{boat.format("#8a4b35")}</g>')
    if kind == 'letters':
        return scene(('#f0c9a8', '#f7e3cf'), '<path fill="#a04420" d="M90 90h1020v420H90z"/><g fill="none" stroke="#fdf3e9" stroke-width="46">'
                     '<circle cx="330" cy="330" r="92"/><path d="M422 215v230M560 130v315M560 330a92 92 0 1 1 0 2M830 330h184a92 92 0 1 0-27 65"/></g>')
    if kind == 'lamp':
        return scene(('#3d3a4a', '#5a4d55'), '<path fill="#ffdf9a" fill-opacity=".45" d="M560 250 330 520h560L700 210Z"/>'
                     '<path fill="#2b2530" d="M0 520h1200v80H0z"/><g fill="none" stroke="#d9a441" stroke-width="18" stroke-linecap="round">'
                     '<path d="M300 510h170M385 510V330l150-150"/></g><path fill="#c98a3a" d="M500 190 610 120 730 215 560 290Z"/>'
                     '<path fill="#8f4a3a" d="M690 480h190v40H690z"/><path fill="#d8cdb8" d="M705 450h170v30H705z"/>')
    skies = {'hills': ('#cfe3ea', '#f6efd8'), 'fog': ('#c9d2d8', '#e8ecec'), 'dusk': ('#40507a', '#e79a7a')}
    tones = {'hills': ('#a9c3a8', '#7fa27a', '#55804f'), 'fog': ('#b4c0c6', '#98a8b0', '#7a8d97'), 'dusk': ('#6a5a80', '#4a4468', '#2c2c48')}[kind]
    reeds = ''.join(f'<path stroke="{tones[2]}" fill="none" stroke-width="5" d="M{x} 610q{x % 7 * 3 - 9}-60 {x % 5 * 4 - 8}-{110 + x % 60}"/>' for x in range(20, 1200, 38))
    return scene(skies[kind], '<circle cx="300" cy="170" r="54" fill="#fff" fill-opacity=".75"/>' + ridge(tones[0], 330, 120, 1)
                 + ridge(tones[1], 420, 90, 4) + ridge(tones[2], 510, 50, 7) + reeds)


def icon(host):
    """A feed icon has to be a bitmap: Rill refuses SVG ones."""
    image = Image.new('RGBA', (256, 256))
    draw = ImageDraw.Draw(image)
    draw.rounded_rectangle((8, 8, 248, 248), 56, SITES[host][1])
    white = '#fffdf6'
    polygons = {
        'ostrey.example': [[(128, 52), (128, 172), (60, 172)], [(56, 186), (200, 186), (176, 214), (80, 214)]],         # a sail
        'marrowfen.example': [[(40, 196), (108, 76), (150, 150), (172, 116), (216, 196)]],                             # hills
        'tinderlight.example': [[(60, 60), (196, 60), (196, 92), (146, 92), (146, 200), (110, 200), (110, 92), (60, 92)]],    # a T
        'kettlerivet.example': [[(68, 92), (188, 92), (188, 116), (68, 116)], [(68, 140), (160, 140), (160, 164), (68, 164)]],
        'quillport.example': [[(64, 72), (92, 72), (148, 128), (92, 184), (64, 184), (120, 128)], [(144, 168), (204, 168), (204, 184), (144, 184)]],
        'fenwalkers.example': [[(60, 188), (112, 108), (112, 60), (200, 60), (200, 108), (144, 108), (92, 188)]],              # a path
    }.get(host, [])
    for polygon in polygons:
        draw.polygon(polygon, white)
    if host == 'hobbin.example':          # a cloud
        for box in ((44, 116, 124, 196), (84, 72, 180, 168), (140, 116, 212, 196)):
            draw.ellipse(box, white)
        draw.rectangle((84, 140, 176, 196), white)
    if host == 'pellbrook.example':       # a loaf
        draw.rounded_rectangle((52, 84, 204, 188), 44, white)
        for x in (92, 128, 164):
            draw.line((x - 12, 116, x + 12, 152), SITES[host][1], 12)
    out = io.BytesIO()
    image.resize((64, 64), Image.LANCZOS).save(out, 'PNG')
    return out.getvalue()


class World:
    def __init__(self):
        self.now = int(time.time())
        self.tokens, self.read, self.starred = {}, set(), set()
        self.items = {}        # FreshRSS item number: (host, post)
        for host in FRESHRSS:
            for feeds in FRESHRSS[host][3].values():
                for site in feeds:
                    for post in POSTS[site]:
                        self.items[1000 + len(self.items)] = (host, site, post)
        # Yesterday's posts have been read already.
        self.read.update(number for number, (_, _, post) in self.items.items() if post[0] > DAY)

    @staticmethod
    def body(post, site, full):
        paragraphs = [' '.join(p.split()) for p in post[3].split('|')]
        if not full:
            return f'<p>{paragraphs[0]}</p><p><a href="http://{site}/{post[1]}">Read the rest on the site</a></p>'
        image = f'<p><img src="http://{site}/art/{post[4]}.svg" alt="Illustration" width="1200" height="600"></p>' if post[4] else ''
        return image + ''.join(f'<h2>{p[1:]}</h2>' if p.startswith('#') else f'<p>{p}</p>' for p in paragraphs)

    def feed(self, site):
        title, _, _, author = SITES[site]
        items = ''.join(
            f'<item><title>{html.escape(p[2])}</title><link>http://{site}/{p[1]}</link><guid>http://{site}/{p[1]}</guid>'
            f'<author>{author}</author><pubDate>{time.strftime("%a, %d %b %Y %H:%M:%S GMT", time.gmtime(self.now - p[0]))}</pubDate>'
            f'<description>{html.escape(self.body(p, site, False))}</description></item>' for p in POSTS[site])
        return f'<rss version="2.0"><channel><title>{html.escape(title)}</title><link>http://{site}/</link>{items}</channel></rss>'

    def page(self, site, post):
        title, _, (background, accent), author = SITES[site]
        others = ''.join(f'<li><a href="/{p[1]}">{html.escape(p[2])}</a></li>' for p in POSTS[site] if p is not post)
        return f'''<!doctype html><html lang="en"><head><meta charset="utf-8"><title>{html.escape(post[2])} · {html.escape(title)}</title>
<meta name="viewport" content="width=device-width"><style>
body{{margin:0;background:{background};color:#26302f;font:18px/1.6 "Liberation Serif",serif}}
header{{background:{accent};color:#fff;padding:18px 32px;display:flex;gap:28px;align-items:baseline;font-family:"Liberation Sans",sans-serif}}
header b{{font-size:24px}}header a{{color:#fff;font-size:15px;text-decoration:none;opacity:.85}}
main{{max-width:720px;margin:0 auto;padding:24px 32px 64px}}h1{{font-size:38px;line-height:1.15;margin:.3em 0}}
h2{{color:{accent}}}img{{width:100%;height:auto;border-radius:10px}}a{{color:{accent}}}.by{{color:{accent};font-family:"Liberation Sans",sans-serif;font-size:15px}}
aside{{border-top:2px solid {accent};margin-top:40px;padding-top:8px}}</style></head><body>
<header><b>{html.escape(title)}</b><a href="/">Latest</a><a href="/">Archive</a><a href="/">About</a></header>
<main><p class="by">{author}</p><article><h1>{html.escape(post[2])}</h1>{self.body(post, site, True)}</article>
<aside><h2>More from {html.escape(title)}</h2><ul>{others}</ul></aside></main></body></html>'''

    # ---- FreshRSS's Google Reader API, as far as Rill uses it -------------------------------------------
    def greader(self, host, path, query, form, token):
        name, user, password, categories = FRESHRSS[host]
        if path == '/accounts/ClientLogin':
            if (form.get('Email'), form.get('Passwd')) != ([user], [password]):
                return 401, 'Unauthorized'
            self.tokens[host] = f'{user}/sample-token'
            return 200, f'SID={self.tokens[host]}\nAuth={self.tokens[host]}\n'
        if token != f'GoogleLogin auth={self.tokens.get(host)}':
            return 401, 'Unauthorized'
        path = path.removeprefix('/reader/api/0/')
        mine = {n: (site, post) for n, (owner, site, post) in self.items.items() if owner == host}
        feeds = [site for group in categories.values() for site in group]
        state = {'user/-/state/com.google/read': self.read, 'user/-/state/com.google/starred': self.starred}

        def item(n):
            site, post = mine[n]
            return {'id': f'tag:google.com,2005:reader/item/{n:016x}', 'title': post[2], 'author': SITES[site][3],
                    'published': self.now - post[0], 'canonical': [{'href': f'http://{site}/{post[1]}'}],
                    'summary': {'content': self.body(post, site, False)}, 'origin': {'streamId': f'feed/{feeds.index(site) + 1}'},
                    'categories': ['user/-/state/com.google/reading-list'] + [k for k, v in state.items() if n in v]}
        if path == 'token':
            return 200, 'sampletoken'
        if path == 'subscription/list':
            return 200, {'subscriptions': [
                {'id': f'feed/{feeds.index(site) + 1}', 'title': SITES[site][0], 'url': f'http://{site}/feed.xml', 'htmlUrl': f'http://{site}/',
                 'categories': [{'id': f'user/-/label/{category}', 'label': category}]} for category, group in categories.items() for site in group]}
        if path == 'stream/items/ids':
            wanted = self.starred if query['s'][0].endswith('starred') else set(mine)
            return 200, {'itemRefs': [{'id': str(n)} for n in mine if n in wanted - state.get(query.get('xt', [''])[0], set())]}
        if path == 'stream/items/contents':
            ids = [int(i.rsplit('/', 1)[-1], 16) for i in form.get('i', [])]
            return 200, {'items': [item(n) for n in ids if n in mine]}
        if path.startswith('stream/contents/'):
            return 200, {'items': [item(n) for n in mine]}
        if path == 'edit-tag':
            ids = {int(i.rsplit('/', 1)[-1], 16) for i in form['i']}
            for tag in form.get('a', []):
                state[tag].update(ids)
            for tag in form.get('r', []):
                state[tag].difference_update(ids)
            return 200, 'OK'
        return 404, 'Not found'

    def answer(self, host, path, query, form, token):
        if host in FRESHRSS:
            return self.greader(host, path.removeprefix('/api/greader.php'), query, form, token)
        if host not in SITES:
            return 404, 'Not found'
        if path == '/feed.xml':
            return 200, ('application/rss+xml', self.feed(host).encode())
        if path == '/favicon.ico':
            return 200, ('image/png', icon(host))
        if path.startswith('/art/'):
            return 200, ('image/svg+xml', picture(path[5:-4]).encode())
        for post in POSTS[host]:
            if path in ('/', '/' + post[1]):
                return 200, ('text/html; charset=utf-8', self.page(host, post).encode())
        return 404, 'Not found'


def serve(port=80):
    world = World()

    class Handler(BaseHTTPRequestHandler):
        def log_message(self, *args):
            pass

        def do_GET(self):
            url = urllib.parse.urlsplit(self.path)
            form = urllib.parse.parse_qs(self.rfile.read(int(self.headers.get('Content-Length') or 0)).decode())
            status, body = world.answer(self.headers.get('Host', '').split(':')[0], urllib.parse.unquote(url.path),
                                        urllib.parse.parse_qs(url.query), form, self.headers.get('Authorization'))
            kind, data = body if isinstance(body, tuple) else (
                ('text/plain', body.encode()) if isinstance(body, str) else ('application/json', json.dumps(body).encode()))
            self.send_response(status)
            self.send_header('Content-Type', kind)
            self.send_header('Content-Length', str(len(data)))
            self.end_headers()
            self.wfile.write(data)
        do_POST = do_GET

    threading.Thread(target=ThreadingHTTPServer(('127.0.0.1', port), Handler).serve_forever, daemon=True).start()
    return world


def opml():
    return '<opml version="2.0"><body>' + ''.join(
        f'<outline text="{folder}">' + ''.join(
            f'<outline text="{html.escape(SITES[s][0])}" xmlUrl="http://{s}/feed.xml" htmlUrl="http://{s}/"/>' for s in sites) + '</outline>'
        for folder, sites in LOCAL.items()) + '</body></opml>'
