# How rules work

This page is for people who change the code. [Using Rill](using-rill.md#rules) describes
what rules do and how to set them up.

A rule hides articles, or it acts on new ones: it marks them read, stars them, saves them to Read Later,
announces them, or any of these. It applies everywhere, or to one account, folder with its subfolders, or feed. Its pattern can match the title,
summary, author, text or link, and finding it in one of them is enough. Read Later is never matched.

## Hiding

`articles.filtered` holds the result for each article. It is computed when an article is stored or its
publisher changes it, and again for the articles concerned when a rule changes or a feed moves into or
out of a folder that a rule is limited to. A starred article stays visible whatever the flag says.

## Acting on new articles

Each rule acts once, on articles that arrive after the rule was made:

1. Storing a new article also stores which rules that act match it, in `rule_matches`, in the same
   transaction. Moving the feed or a change by the publisher does not alter that later.
2. FreshRSS and Miniflux send read and starred state separately, after the articles. It is applied.
3. The matched articles are marked, starred and saved and their matches cleared, in the transaction of step 2.
   On a server account the changes join the queue of edits, like those made by hand.

If the state cannot be fetched or Rill quits in between, the matches stay for the next refresh. Until
then, a rule that is removed, switched off or given another pattern, field or limit no longer acts on
them.

Saving stores only the link, in the same transaction, with the article's title and author, and without a login in
its address. A link that is only the feed's own address, such as `#entry`, is not saved: it names no page, and
the address of a private feed may be its key. An article without a title, or with an address for one, gets the one its page has. `saved_items.text_wanted` marks the link for
good: its title stays, and while it has no text its page is to be fetched. `ArrivedPages` does that, as for links
from another computer: one at a time, only from public addresses, with each attempt written down first. A website
that does not answer may be gone, or the computer is offline. So such an attempt counts only when something
has answered since the last one: a refresh, a sync or another page. After three pages in a row without an
answer it rests for an hour, or until a refresh or sync goes through. A website that did not answer is asked again
only after the others had their turn. Links from another computer wait for a
sync that works. Rules never change a link that is already saved.

Articles to announce are collected until all accounts are done, whether or not another
refresh follows. `SyncEngine::articlesMatched` then names those of all accounts at once, only after their transactions are committed. If Rill quits in between, they
are not announced later. Matches that still wait for the state of their articles are announced by the refresh
that brings it, like the other actions. Left out is what is read on the server, even if an edit that waits to
be sent keeps it unread here. `Announcements` looks at each article as it is by then and leaves out the hidden
ones and those read by anything but the rule that announces them. `Notifier` is the desktop's side. On Linux
that is `org.freedesktop.Notifications`, always asked without waiting, so a service that hangs holds up
nothing. On macOS it is `UNUserNotificationCenter`, which needs the app bundle and the person's permission.
`AppController::askToNotify` asks for it once a rule is saved or switched on that needs it. Each notification goes to
macOS whatever Rill last heard about the permission, because it can have changed since. It carries the name of its
library, so that a click after a restart cannot open an article of another one. The choice in the menu of a feed or folder has no state of its own: it is a rule with an empty
pattern (`AppController::announces`).

These are not new, so no rule acts on them:

- the first articles of a feed, including one from an OPML import or at another publisher's address,
  and everything in the first sync of an account (`feeds.backlog_revision` records when that is over)
- articles that were deleted as old and come back. Miniflux, for instance, lists recent entries again
  every day. `pruned_articles` remembers them until the feed is removed; `gone` marks those that the
  feed itself has dropped, which may be stored again.
- what a feed had before it moved to another address, when an article shows that it is the same publisher
- in a local feed, an article with the same link and date as one that the feed no longer lists. Its
  identifier changed, for instance because the feed repeats identifiers and the title was corrected.
  Entries without a date are not recognized this way, and a feed whose entries all share one link and
  date can lose an action.

When a feed repeats identifiers and changes only the date of an entry, Rill stores that entry again as
a new article, and rules act on it like on any other. Going by link and title instead would miss new
articles in feeds whose entries all link to one page.

## Text and time limits

A rule sees the text the feed sent, without markup: `articles.body_text`. A page fetched for Reader
View does not change it. Only the first 10,000 characters count, and the first 2,000 of any other field.

A rule may take 0.1 ms per article on average. Saving, switching on or previewing one that takes longer
on this library is refused, also when another rule already hides the same articles. A scan that is far
over the limit stops before it has read 100 articles.

Measured with `tst_store textRuleTimings` on a library of 10,000 articles, each with more than 10,000
characters of text (Debug build, Ryzen 7 7800X3D, library already in memory):

| Rule | Preview (ms) | Save (ms) |
|---|---:|---:|
| Title and summary, one word | | 21 |
| With the text, one word | 300 | 202 |
| With the text, a regular expression with four alternatives | 391 | 292 |

Ordinary patterns take 3 to 60 µs for 10,000 characters, inside the limit of 100 µs. At 20,000 characters
a pattern such as `[\s\S]*needle` passes it. Patterns with several `.*` are over it already at 5,000 and
are refused. A library without a rule on the text is as quick as before: its rules do not load the text.
