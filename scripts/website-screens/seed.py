#!/usr/bin/env python3
"""Fills an empty library with the sample feeds and articles of the website's screenshots:
seed.py LIBRARY reader|later. scripts/website-screens.sh starts it."""
import base64
import re
import sqlite3
import sys
import time
from pathlib import Path

library, view = Path(sys.argv[1]).resolve(), sys.argv[2]
db = sqlite3.connect(library)
now = int(time.time())

FOLDERS = ["Field journals", "Design", "Computing", "Culture"]
# Three feeds in each folder, with the color of their icon.
FEEDS = [("North Country", "49947b"), ("Bird Notes", "4056a9"), ("Trail Atlas", "b46a29"),
         ("Small Objects", "e15c42"), ("Open Type", "17181c"), ("Soft Edges", "aa73c8"),
         ("Kernel Log", "267dbe"), ("Plain Text", "8496a7"), ("Studio Radio", "ba4b71"),
         ("The Index", "786253"), ("After Hours", "2f7178"), ("Offprint", "d48632")]
# Newest first: feed, title, summary, starred. The page's river carries some of these titles too.
STORIES = [("North Country", "A river in the high meadows", "We reached the pass at first light.", 0),
           ("Open Type", "A typeface for train stations", "Letters seen from a moving train.", 1),
           ("Bird Notes", "The return of the swallows", "A familiar shape over the farm.", 0),
           ("Kernel Log", "Why I keep a tiny home server", "A little box under the stairs.", 0),
           ("Studio Radio", "Listening to the city at dawn", "Field recordings from a rooftop.", 0),
           ("Offprint", "The last letterpress on the island", "A visit to the print shop.", 1),
           ("Plain Text", "Notes on a quieter desktop", "Small changes to my setup.", 0),
           ("Trail Atlas", "A pocket guide to the night sky", "Three constellations to find.", 0),
           ("Small Objects", "A chair made from a single board", "A simple workshop project.", 0),
           ("After Hours", "The sound of a shortwave radio", "Signals from far away.", 1),
           ("The Index", "A library with no front door", "Books for the whole street.", 0),
           ("Soft Edges", "What makes a map legible?", "When to leave things out.", 0)]
# Only the first story is ever open.
PICTURE = base64.b64encode((Path(__file__).parent / "meadow.jpg").read_bytes()).decode()
RIVER = f"""<img src="data:image/jpeg;base64,{PICTURE}">
<p>We reached the pass just as the first light came over the ridge. Below us, a silver thread of water wound through a \
field of yellow flowers.</p><p>On the map, the river starts about a mile from here. On foot, it is harder to say where \
it begins.</p><h2>Following the water</h2><p>We packed a book, two apples and a flask of coffee. There was no reason to \
hurry.</p>"""
MAP = """<p>Every map begins with a decision about what to leave out. The surveyor sees a thousand things from the \
hilltop, and the engraver keeps perhaps thirty of them.</p><p>I used to think of this as loss. After a winter in the \
archive I have come around to the opposite view. A good map is an act of attention. Somebody stood in the rain and \
decided that this wall mattered and that one did not.</p><h2>The quiet parts</h2><p>Look at the blank areas on an old \
sheet and you will see how much work they do. The empty moor makes the single path across it impossible to miss.</p>\
<p>The same is true of a page of text, a shelf of tools or a free afternoon. What you leave out gives the rest \
somewhere to stand.</p>"""
# Title, author, text, age in seconds, tags, highlights with their notes, summary.
SAVED = [("What makes a map legible?", "Mina Holt", MAP, 500, ["Maps", "Design"],
          [("Every map begins with a decision about what to leave out.", ""),
           ("A good map is an act of attention.", "Use this for the talk in March"),
           ("What you leave out gives the rest somewhere to stand.", "")], "Deciding what to leave out."),
         ("Repairing a wooden kayak", "Leo Park", "<p>x</p>", 9000, ["Workshop"], [],
          "Three evenings and a pot of glue."),
         ("A field guide to moss", "Isa Webb", "<p>x</p>", 90000, ["Field notes"], [],
          "Start with the wall by your door.")]

for number, title in enumerate(FOLDERS):
    db.execute("INSERT INTO folders(id, account_id, title, sort_order) VALUES(?, 1, ?, ?)", (number + 1, title, number))
feeds = {}
for number, (title, color) in enumerate(FEEDS):
    feeds[title] = number + 2   # feed 1 holds the articles in Read Later
    icon = library.with_name(f"icon{number}.svg")
    icon.write_text(f'<svg xmlns="http://www.w3.org/2000/svg" width="64" height="64"><rect width="64" height="64" rx="12" '
                    f'fill="#{color}"/><text x="32" y="48" font-family="Liberation Sans" font-weight="bold" font-size="46" '
                    f'text-anchor="middle" fill="white">{title[0]}</text></svg>')
    db.execute("INSERT INTO feeds(id, account_id, folder_id, url, title, sort_order, icon_path) VALUES(?, 1, ?, ?, ?, ?, ?)",
               (feeds[title], number // 3 + 1, f"https://feed{number}.example/rss", title, number, str(icon)))
for number, (feed, title, summary, starred) in enumerate(STORIES):
    published = now - 360 - number * 1480
    db.execute("INSERT INTO articles(feed_id, guid, url, title, author, published_at, content_html, summary, is_starred, "
               "fetched_at) VALUES(?, ?, ?, ?, 'Ada Ellis', ?, ?, ?, ?, ?)",
               (feeds[feed], str(number), f"https://journal.example/{number}", title, published,
                RIVER if number == 0 else "<p>x</p>", summary, starred, published))
for title, author, text, age, tags, highlights, summary in SAVED:
    # Two days older for the reader, so they stay out of sight below the stories.
    saved, url = now - age - (0 if view == "later" else 2 * 86400), f"https://journal.example/s{title}"
    article = db.execute("INSERT INTO articles(feed_id, guid, url, title, author, published_at, content_html, reader_html, "
                         "summary, fetched_at) VALUES(1, ?, ?, ?, ?, ?, ?, ?, ?, ?)",
                         (url, url, title, author, saved, text, text, summary, saved)).lastrowid
    db.execute("INSERT INTO saved_items VALUES(?, ?, ?)", (article, f"u{article}", saved))
    for tag in tags:
        db.execute("INSERT INTO tags(label, key) VALUES(?, ?)", (tag, tag.lower()))
        db.execute("INSERT INTO saved_item_tags SELECT ?, id FROM tags WHERE key = ?", (article, tag.lower()))
    plain = re.sub("<[^>]+>", "", text)
    for number, (quote, note) in enumerate(highlights):
        start = plain.index(quote)
        end = start + len(quote)
        db.execute("INSERT INTO highlights(uid, article_id, quote, prefix, suffix, start_offset, end_offset, text_hash, note, "
                   "created_at, updated_at) VALUES(?, ?, ?, ?, ?, ?, ?, 'x', ?, ?, ?)",
                   (f"h{article}-{number}", article, quote, plain[max(0, start - 32):start], plain[end:end + 32], start, end,
                    note, now, now))
db.commit()
