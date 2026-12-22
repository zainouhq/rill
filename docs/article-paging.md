# Article paging performance

All Articles and Today list newest first and break ties by article ID. Each page
continues from the previous page's last `(published_at, id)` key, and paging up
continues from the first key of the topmost page. Schema version 5 adds
`articles_published ON articles(published_at DESC, id DESC)`, which matches this
order exactly. So SQLite reads a page of All Articles or Today by walking that
index from the cursor. Neither scans the library nor sorts it. Pages read list
columns only, never article bodies.

SQLite seeks to the cursor's timestamp, not to the full `(published_at, id)`
key. A page that starts inside a group of articles sharing a timestamp first
skips the part of the group already listed. The extra work is at most one group.
Undated articles take the time of the fetch or sync that brought them, so a
group is about one fetch or sync. With all 50,000 articles of the benchmark below on one timestamp, a
middle page took 1.3 ms and the last page 2.1 ms. Without the index they took
18.6 ms and 4.4 ms.

`tst_store` `allArticlesPagesWalkThePublishedIndex` pins this. It reads the SQL
that the Store runs for each page, not a copy, and checks its query plan for
the first page, every later page, every page up, a page that hides rows the
list has read, and Today's pages in both directions. Each must be one step on
the index with no sort. It also checks that pages meet exactly, with no article
repeated or skipped, when 37 articles share a timestamp, a page boundary splits
such a group, and articles arrive between pages (above, at and below the
boundary). It checks that Unread, Starred and a feed keep their own indexes and
that a broad
search still starts from its matches.

## Benchmark

`bench_articlepaging` is built with the tests but is not part of the suite.
Run it by hand:

```bash
cmake --build build --target bench_articlepaging
build/tests/core/bench_articlepaging [--articles 50000] [--feeds 150] [--ties 37] [--runs 21] [--builds 6]
```

It builds two synthetic libraries in a temporary directory. Both hold the same
stories spread over the feeds, in groups that share a timestamp. Half are read
and one in twenty is starred. One library has its index dropped before any
article is written, as a version 4 library lacks it. Each timing is the median
of the runs after one warm-up. Each run reads a 200-row page plus its one-row
lookahead through the Store's public paging calls. The benchmark also reports
the database file size and the time to build the index on the populated library
(what the version 5 upgrade does). It reports each query's plan and the time to
insert every article. Insert time is the median over fresh libraries of each
kind, six by default, built in alternating order. The results below used five.

Results on 2026-12-20: 50,000 articles, 150 feeds, 37 per timestamp, median of
21 runs. SQLite 3.55.0 through Qt 6.12.1, Debug build, AMD Ryzen 7 7800X3D,
files on local disk. A second run differed by at most 8% on every page
timing.

| Query | Without index (ms) | With index (ms) |
|---|---:|---:|
| All, first page | 4.87 | 0.39 |
| All, page 2 | 5.29 | 0.40 |
| All, middle page | 4.94 | 0.41 |
| All, last page | 4.13 | 0.33 |
| All, page up from the middle | 5.08 | 0.45 |
| All, page up from the end | 5.49 | 0.45 |
| Unread, first page | 0.45 | 0.44 |
| Unread, middle page | 0.46 | 0.45 |
| Starred, first page | 0.47 | 0.46 |
| Feed, first page | 0.44 | 0.44 |
| Account, first page | 25.13 | 1.52 |
| Account, middle page | 21.40 | 1.65 |
| Search "story" (every article), first page | 13.14 | 12.55 |
| Search "story", middle page | 13.17 | 12.59 |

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
| Database file | 18.56 MiB | 19.38 MiB (+4.4%) |
| Inserting every article, median of 5 | 4.43 s (4.42 to 4.47) | 4.94 s (4.90 to 4.96), +11.5% |
| Building the index during the version 5 upgrade | | 11 ms |

The second run measured 4.49 s against 5.23 s (+16%), with a wider spread
(4.43 to 7.50 s and 5.05 to 5.88 s). Earlier single-sample runs that always
built the unindexed library first measured +11% and +12%, and one measured
−10%. Expect roughly a tenth more time to insert articles. The insert time
includes the full-text index and the triggers. Changing read or starred status
does not touch the new index.

## Unread, Starred and feed views keep their sort

`articles_unread`, `articles_starred` and `articles_feed_pub` order by
`published_at DESC` without `id`, so SQLite still sorts the articles that share
a timestamp in these views. RILL-96 measured indexes that avoid the sort and
did not ship them: on a realistic library no Unread, Starred or feed page gets
even 0.1 ms faster, which nobody can notice, and every library would need a
schema migration.

Two replacements were measured against the current indexes, each changing all
three:

- **id DESC** adds the column, as in `(is_read, published_at DESC, id DESC)`.
- **Ascending** drops the direction, as in `(is_read, published_at)`. SQLite
  ends every index entry with the row's `id` in ascending order, so reading
  this index backwards gives the list order without storing `id` twice.

Both remove the sort from every query below, and all three return the same
rows in the same order. Results on 2026-12-22: 50,000 articles, 150 feeds, half
unread, one in twenty starred, median of 21 runs, same machine and versions as
above, files on btrfs. In the realistic library, articles have a random second
within two years, except that one feed in twenty has no dates and so shares a
timestamp per fetch of 20 articles. The feed rows read one of those feeds. In
the extreme library, all 50,000 articles share one timestamp.

| Query (ms) | Realistic: current | id DESC | Ascending | Extreme: current | id DESC | Ascending |
|---|---:|---:|---:|---:|---:|---:|
| Unread, first page | 0.47 | 0.42 | 0.41 | 19.33 | 0.42 | 0.41 |
| Unread, middle page | 0.53 | 0.44 | 0.45 | 10.66 | 0.97 | 0.97 |
| Unread, page up from the end | 0.58 | 0.50 | 0.50 | 20.66 | 0.48 | 0.47 |
| Starred, first page | 0.49 | 0.43 | 0.43 | 3.55 | 0.42 | 0.42 |
| Starred, page up from the end | 0.55 | 0.49 | 0.48 | 3.64 | 0.48 | 0.48 |
| Feed (334 articles), first page | 0.42 | 0.40 | 0.40 | 0.53 | 0.41 | 0.40 |
| Feed, page up from the end | 0.50 | 0.45 | 0.45 | 0.62 | 0.45 | 0.44 |
| Next unread from the middle | 0.04 | 0.04 | 0.04 | 4.98 | 0.58 | 0.59 |

| Cost | Realistic: current | id DESC | Ascending | Extreme: current | id DESC | Ascending |
|---|---:|---:|---:|---:|---:|---:|
| Database file (MiB) | 19.34 | 19.96 | 19.31 | 20.09 | 21.61 | 20.09 |
| Inserting every article, median of 6 (s) | 5.81 | 6.39 | 6.19 | 5.10 | 5.87 | 5.12 |
| Replacing the indexes in an upgrade (ms) | | 176 | 164 | | 170 | 161 |

A second run of the realistic library gave the same page times to within
0.04 ms and inserts of 5.77, 6.25 and 5.73 s. So id DESC costs about a tenth
more insert time and 3% more file. The ascending indexes cost no measurable
file size, and their insert time is within the noise. With 1,000 articles per
timestamp, like a large first sync of undated articles, the largest gain on a
page was 0.29 ms.

A folder or account that is thin among the newest articles merges its feeds
through `articles_feed_pub`, one sorted read per feed, so it gains more. In the
realistic library, with 75 of the feeds in an archive folder whose articles are
all older than the rest, the folder's first page went from 17.1 to 14.4 ms with
either replacement (the same in two runs). Its other pages, its Unread and
Starred pages and a folder of 5 feeds gained at most 0.2 ms.

Even the extreme case takes about 20 ms, slightly more than one frame at 60 Hz.
If another migration rebuilds these indexes anyway, use the ascending form.

These numbers come from a local variant of `bench_articlepaging` that builds
one library per index set, swaps the three indexes (same names) before any
article is written, and alternates the libraries between runs. The committed
benchmark still compares only `articles_published`.

## Upgrade and restoring a backup

The index arrives in the ordered version 5 migration. A fresh library takes the
same migration path. The migration adds only the index, so article IDs, read
and starred flags and queued edits stay as they were. `tst_store` covers the
upgrade from a populated version 1 and version 4 library. It also covers a
failed upgrade rolling back to version 4 without the index, the retry
succeeding, and the library reopening. [Library and upgrades](settings-and-data.md#library-and-upgrades) describes backing up the
library before an upgrade and restoring it. A restored version 4 library is
upgraded again on its next open.
