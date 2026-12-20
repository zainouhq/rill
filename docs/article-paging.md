# Article paging performance

All Articles and Today list newest first and break ties by article ID. Each page
continues from the previous page's last `(published_at, id)` key, and paging up
continues from the first key of the topmost page. Schema version 5 adds
`articles_published ON articles(published_at DESC, id DESC)`, which matches this
order exactly. So SQLite reads a page of All Articles by walking that index from
the cursor: a forward page searches `published_at < ?` and a page up searches
`published_at > ?`. Neither scans the library nor sorts it. Pages read list
columns only, never article bodies.

`tst_store` `allArticlesPagesWalkThePublishedIndex` pins this. It reads the SQL
that the Store runs for each page, not a copy, and checks its query plan for
the first page, every later page, every page up and a page that hides rows the
list has read. It also checks that pages meet exactly, with no article repeated
or skipped, when 37 articles share a timestamp, a page boundary splits such a
group, and articles arrive between pages (above, at and below the boundary). It
checks that Unread, Starred and a feed keep their own indexes and that a broad
search still starts from its matches.

## Benchmark

`bench_articlepaging` is built with the tests but is not part of the suite.
Run it by hand:

```bash
cmake --build build --target bench_articlepaging
build/tests/core/bench_articlepaging [--articles 50000] [--feeds 150] [--ties 37] [--runs 21]
```

It builds two synthetic libraries in a temporary directory. Both hold the same
stories spread over the feeds, in groups that share a timestamp. Half are read
and one in twenty is starred. One library has its index dropped before any
article is written, as a version 4 library lacks it. Each timing is the median
of the runs after one warm-up. Each run reads a 200-row page plus its one-row
lookahead through the Store's public paging calls. The benchmark also reports
the database file size, the time to insert every article, the time to build the
index on the populated library (what the version 5 upgrade does) and each
query's plan.

Results on 2026-12-20: 50,000 articles, 150 feeds, 37 per timestamp, median of
21 runs. SQLite 3.55.0 through Qt 6.12.1, Debug build, AMD Ryzen 7 7800X3D,
files on local disk. A second run differed by less than 5% on every page
timing (inserts by up to 2%).

| Query | Without index (ms) | With index (ms) |
|---|---:|---:|
| All, first page | 4.83 | 0.40 |
| All, page 2 | 5.20 | 0.41 |
| All, middle page | 4.88 | 0.41 |
| All, last page | 4.15 | 0.32 |
| All, page up from the middle | 5.03 | 0.46 |
| All, page up from the end | 5.42 | 0.47 |
| Unread, first page | 0.45 | 0.45 |
| Unread, middle page | 0.45 | 0.46 |
| Starred, first page | 0.46 | 0.47 |
| Feed, first page | 0.44 | 0.45 |
| Account, first page | 24.36 | 1.53 |
| Account, middle page | 20.62 | 1.65 |
| Search "story" (every article), first page | 12.44 | 12.40 |
| Search "story", middle page | 12.68 | 12.25 |

Without the index every All Articles page reads the whole library
(`SCAN a; USE TEMP B-TREE FOR ORDER BY`). With it, the first page is
`SCAN a USING INDEX articles_published`. Later pages are
`SEARCH a USING INDEX articles_published (published_at<?)` and pages up are
`(published_at>?)`, with no sort. Unread, Starred and a feed keep the plans they
had (`articles_unread`, `articles_starred`, `articles_feed_pub`). They sort only
articles that share a timestamp, so their timings do not change. An account
reads the newest rows of the library through the same index and keeps its own.
Without the index it falls back to merging its feeds. A broad search reads its
full-text matches and sorts them either way.

| Cost | Without index | With index |
|---|---:|---:|
| Database file | 18.57 MiB | 19.41 MiB (+4.5%) |
| Inserting every article | 4.50 s | 5.06 s (+12%; +11% in the second run) |
| Building the index during the version 5 upgrade | | 11 ms |

The insert time includes the full-text index and the triggers. Changing read
or starred status does not touch the new index.

## Upgrade and restoring a backup

The index arrives in the ordered version 5 migration. A fresh library takes the
same migration path. The migration adds only the index, so article IDs, read
and starred flags and queued edits stay as they were. `tst_store` covers the
upgrade from a populated version 1 and version 4 library. It also covers a
failed upgrade rolling back to version 4 without the index, the retry
succeeding, and the library reopening. The README describes backing up the
library before an upgrade and restoring it. A restored version 4 library is
upgraded again on its next open.
