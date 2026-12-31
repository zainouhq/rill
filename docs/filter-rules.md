# How rules work

This page is for people who change the code. [Using Rill](using-rill.md#hide-articles) describes
the rules that hide articles. Rules that act are stored and run, but Settings has no editor for them yet.

A rule hides articles, or it acts on new ones: it marks them read, stars them, or both. It applies
everywhere, or to one account, folder with its subfolders, or feed. Its pattern can match the title,
summary, author, text or link, and finding it in one of them is enough. Read Later is never matched.

## Hiding

`articles.filtered` holds the result for each article. It is computed when an article is stored or its
publisher changes it, and again for the articles concerned when a rule changes or a feed moves into or
out of a folder that a rule is limited to. A starred article stays visible whatever the flag says.

## Acting on new articles

Each matching rule acts once, on articles that arrive after the rule was made:

1. Storing a new article also notes it in `arrived_articles`, in the same transaction.
2. FreshRSS and Miniflux send read and starred state separately, after the articles. It is applied.
3. The rules run on the noted articles and the notes are cleared, in the transaction of step 2. On a
   server account the changes join the queue of edits, like those made by hand.

If the state cannot be fetched or Rill quits in between, the notes stay for the next refresh.

These are not new, so no rule acts on them:

- the first articles of a feed, including one from an OPML import or at another publisher's address,
  and everything in the first sync of an account (`feeds.backlog_revision` records when that is over)
- articles that were deleted as old and come back (`pruned_articles`). Miniflux, for instance, lists recent
  entries again every day. For server accounts these small records stay until the feed is removed.

## Text and time limits

A rule sees the text the feed sent, without markup: `articles.body_text`. A page fetched for Reader
View does not change it. Only the first 10,000 characters count, and the first 2,000 of any other field.

A rule may take 0.1 ms per article on average. Saving, switching on or previewing one that takes longer
on this library is refused. A scan that is far over the limit stops before it has read 100 articles.

Measured with `tst_store textRuleTimings` on a library of 10,000 articles, each with more than 10,000
characters of text (Debug build, Ryzen 7 7800X3D, library already in memory):

| Rule | Preview (ms) | Save (ms) |
|---|---:|---:|
| Title and summary, one word | | 22 |
| With the text, one word | 347 | 274 |
| With the text, a regular expression with four alternatives | 434 | 367 |

Ordinary patterns take 3 to 60 µs for 10,000 characters, inside the limit of 100 µs. At 20,000 characters
a pattern such as `[\s\S]*needle` passes it. Patterns with several `.*` are over it already at 5,000 and
are refused. A library without a rule on the text is as quick as before: its rules do not load the text.
