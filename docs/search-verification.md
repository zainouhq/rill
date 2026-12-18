# Search verification

RILL-39 uses the selected view for both spelling checks and candidate ranking.
A read or unstarred article that remains visible still contributes to the
vocabulary until cleared. It never bypasses the account, feed or folder scope.
The article list reuses its resolved expression for paging, unread counts and
mark-read snapshots. An explicit refresh resolves it again against the current
view. A failed lookup preserves the displayed window. Store callers can use
`ArticlePage::ok` or the optional `ok` output to distinguish a failed lookup
from a successful empty search.

The model checks SQLite’s data version around the complete window read.
If a second connection commits during that read, Rill retries up to twice
before reporting a load failure. A new expression keeps a surviving scroll
anchor or selection. If neither survives, the list starts with the newest
matches. One-shot Store searches keep the same read snapshot from vocabulary
lookup through result iteration.

## Expansion limits

- Spelling checks cover the first 64 distinct eligible probes per query.
  A whole word and a final prefix have different membership tests.
- Eligible Latin words fold to 5–48 ASCII letters. Up to four missing words
  receive up to four one-edit suggestions each, ordered by matching article
  count in the selected view, then by spelling. Repeated occurrences in one
  article count once.
- Inflection requires a stem of at least three letters. Common ambiguous
  forms such as `new` and `news` stay separate. A final prefix still matches
  longer words, so use Exact to restrict the last word as well.
- Each punctuation-connected phrase retains its original words in order.
  Rill limits the combinations of spelling and plural alternatives to 32
  per phrase, including the original. Whitespace separates required phrases.

## Regression evidence

Run the focused checks from a configured Debug build with tests enabled.

```sh
CMAKE_BUILD_PARALLEL_LEVEL=4 cmake --build build/verify
ctest --test-dir build/verify -R 'tst_store|tst_models|tst_qml|tst_appcontroller' --output-on-failure --no-tests=error
```

The table pairs each reproduced failure with its regression check. The
controller check below also exercises the subsequent read action.

| Case | Failure reproduced | Expected result |
| --- | --- | --- |
| `searchVocabularyUsesSelectedView` | A word in Read Later suppressed a correction in a local account | The local snapshot contains its one matching article |
| `punctuationPreservesSearchPhrases` | Three articles matched `gpt-4` | Only the ordered, adjacent pair qualifies in either mode |
| `partialWordPrefersPrefixInView` | `agenti` returned three articles | Only `Agentic` matches when that prefix exists in the view |
| `avoidSpuriousInflections` | `us sample` matched `uses sample` | The first word stays literal |
| `failedVocabularyReadKeepsWindowAndRetries` | A failed refresh of an empty window looked successful | The model reports failure and clears it after retry |
| `correctedHitStaysVisibleAfterActivation` | Opening the only corrected article removed it immediately | It stays visible after refresh until cleared |
| `test_nextAfterClearingLastLiteral` | J opened result 301 after clearing the only literal match | J opens the newest correction and leaves the second article unread |
| `searchRetriesConcurrentVocabularyChange` | Inserting a literal between lookup and paging returned both spellings | Insert and removal each produce one match and one matching snapshot ID |
| `externalUnreadRevivesClearedSearchHit` | A revived article appeared only in the read snapshot | Refresh and a new search both show the article |
| `test_largeSearchHit` | Activating article 9007199254740993 selected ID zero | The list and reading pane preserve the ID through read and star changes |

`clearedSearchPagesInBothDirections` checks six pages with tied timestamps
and 1,200 hidden IDs, including backward navigation and an offset slice.
`changedCorrectionPreservesSurvivingAnchor` verifies that the reader can
still page back to the newest article from a retained row.

`correctedSearchKeepsConfirmedAccountAndPhrase` changes the results between
preparation and confirmation. Only the original article receives a pending
read action. The newly arrived article stays unread and the other account's
queue stays empty.

## Timings

Run the registered fixture from the repository root after building the tests.

```sh
build/verify/tests/core/tst_store searchTimings
```

The focused run on revision `998bc47` used Linux Debug, Qt 6.12.1 and an
in-memory SQLite database. One in ten articles has an `Agentic story` title.
The rest have `Daily news` titles. Publication dates repeat every 28 rows.
Each measurement includes resolving the query and fetching a 200-row page with highlighted
titles. The table gives the median of 21 calls after discarding the first
call, in milliseconds.

| Query | 10,000 articles | 100,000 articles |
| --- | ---: | ---: |
| `agentic` | 1.187 | 3.481 |
| `agentc` | 5.762 | 10.266 |
| `stories` | 5.343 | 8.203 |
| `dai` | 2.243 | 12.735 |
| `dai` after hiding all Agentic rows | 3.271 | 23.419 |

The 501-term repeated paste took 6.810 ms and 12.675 ms respectively in
single runs. It exercises deduplication. The separate `boundedSearchProbes`
test covers distinct words on both sides of the probe and correction limits.
These measurements exclude rendering and disk I/O.

## Stress checks

A separate SQLite statement trace used 10,500 matching articles and
10,000 unrelated cleared IDs. With a resolved exact query, the 200-row
page required 201 title reads including lookahead, down from 10,201.
The median of seven calls fell from 15.053 ms to 3.316 ms.

For one local `Agentic` result, adding 10,000 articles in another account
with 40 occurrences of `Agentic` apiece increased the cost of searching
`agentc`. Counting documents once reduced the median of seven calls from
23.317 ms to 6.176 ms. The same fixture with `Gardens` in the other
account took 4.878 ms after the change. These measurements describe the
local test machine.
