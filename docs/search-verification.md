# Search verification

RILL-39 uses the selected view for both spelling checks and candidate ranking.
A read or unstarred article that remains visible still contributes to the
vocabulary until cleared. It never bypasses the account, feed or folder scope.
The article list reuses its resolved expression for paging, unread counts and
mark-read snapshots. An explicit refresh resolves it again against the current
view. A failed lookup preserves the displayed window. Store callers can use
`ArticlePage::ok` or the optional `ok` output to distinguish a failed lookup
from a successful empty search.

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

The following cases failed before their respective repairs and passed after
them. The final controller check exercises the subsequent read action.

| Case | Failure reproduced | Expected result |
| --- | --- | --- |
| `searchVocabularyUsesSelectedView` | A word in Read Later suppressed a correction in a local account | The local snapshot contains its one matching article |
| `punctuationPreservesSearchPhrases` | Three articles matched `gpt-4` | Only the ordered, adjacent pair qualifies in either mode |
| `partialWordPrefersPrefixInView` | `agenti` returned three articles | Only `Agentic` matches when that prefix exists in the view |
| `avoidSpuriousInflections` | `us sample` matched `uses sample` | The first word stays literal |
| `failedVocabularyReadKeepsWindowAndRetries` | A failed refresh of an empty window looked successful | The model reports failure and clears it after retry |
| `correctedHitStaysVisibleAfterActivation` | Opening the only corrected article removed it immediately | It stays visible after refresh until cleared |

`correctedSearchKeepsConfirmedAccountAndPhrase` changes the results between
preparation and confirmation. Only the original article receives a pending
read action. The newly arrived article stays unread and the other account's
queue stays empty.

## Timings

Run the registered fixture from the repository root after building the tests.

```sh
build/verify/tests/core/tst_store searchTimings
```

The focused run on revision `80c427b` used Linux Debug, Qt 6.12.1 and an
in-memory SQLite database. One in ten articles has an `Agentic story` title.
The rest have
`Daily news` titles. Publication dates repeat every 28 rows. Each measurement
includes resolving the query and fetching a 200-row page with highlighted
titles. The table gives the median of 21 calls after discarding the first
call, in milliseconds.

| Query | 10,000 articles | 100,000 articles |
| --- | ---: | ---: |
| `agentic` | 1.185 | 3.442 |
| `agentc` | 5.884 | 11.599 |
| `stories` | 5.286 | 8.094 |
| `dai` | 2.228 | 12.496 |

The 501-term repeated paste took 6.846 ms and 13.871 ms respectively in
single runs. It exercises deduplication. The separate `boundedSearchProbes`
test covers distinct words on both sides of the probe and correction limits.
These measurements exclude rendering and disk I/O.
