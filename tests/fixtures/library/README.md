# A library made by an older Rill

`v7.db` is the library that `tests/packaging/tst_desktop.py` upgrades with a packaged Rill. The Rill of
`f6525b38` (20 December 2026, the last merge before library version 8) wrote it: `tests/packaging/make_library.py`
used its commands and its window. Nothing in it comes from a real library.

It holds two feeds, one of them in a folder, with three articles in different read and starred states, and two
pages saved to Read Later. One saved page is starred and unread. The other is read and has a tag, a highlight and
a note. All addresses are on `127.0.0.1:18765`, where the check serves them.

To make it again, build that commit and run this where Xvfb and xdotool are installed:

```bash
python3 tests/packaging/make_library.py path/to/older/rill tests/fixtures/library/v7.db
```

IDs and save times differ on every run. Keep `v7.db` when a newer library version appears, and add a new file beside it.
