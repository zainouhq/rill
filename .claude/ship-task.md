profile: generic

## Default arguments

Use `push` for every Rill task. Every task branch needs a Forgejo PR.

## Tracker

Use Plan at plan.baricic.com, project `peter.RILL`. Resolve `RILL-NN` as
`peter.RILL-NN`. Move the issue to the column with stateType `started`
when work begins. Leave it there until the merge is verified.

## Branch

Branch from current `origin/master`. Include the issue number, for example
`feat/rill-88-delete-saved`, `fix/rill-89-go-to-feed` or `docs/rill-97-ship-task-profile`.

## Commits

Use `RILL-NN <sentence>` for commit subjects and PR titles.

## Forge

Push to origin and open a PR against `master` on git.baricic.com/peter/rill.
Name `peter.RILL-NN` in the description. Forgejo ignores the draft flag.
Put `Status: draft` first in the body or prefix the title with `[WIP]` as
in PR #32. Update the status or remove the prefix when ready.

Merge only after all review findings are resolved and Peter approves or
his authorized orchestrator performs the merge. Use a merge commit.
Forgejo can merge a branch behind master, so fetch and rerun the gate
on the updated master after merging.

## Build and test

Before merging, run `scripts/check.sh build/verify`. It validates metadata,
builds Debug with Ninja and `RILL_BUILD_TESTS=ON`, then runs CTest.
Limit compile jobs when builds overlap, for example with
`CMAKE_BUILD_PARALLEL_LEVEL=2`.

Use a fresh temporary HOME outside `/tmp` or `tst_singleinstance` fails.
Isolate XDG directories too. Never run `/usr/bin/rill` or `rill` from PATH,
which can open the real library. For manual checks use only the build's
binary with a throwaway database.

```bash
(
  set -e
  sandbox=$(mktemp -d "$HOME/.rill-check.XXXXXXXX")
  trap 'rm -rf -- "$sandbox"' EXIT
  export XDG_RUNTIME_DIR="$sandbox/runtime"
  mkdir -m 700 "$XDG_RUNTIME_DIR"
  export HOME="$sandbox" XDG_CONFIG_HOME="$sandbox/config" XDG_DATA_HOME="$sandbox/data"
  export XDG_CACHE_HOME="$sandbox/cache" XDG_STATE_HOME="$sandbox/state"
  CMAKE_BUILD_PARALLEL_LEVEL=2 scripts/check.sh build/verify
  # Optional smoke test
  ./build/verify/src/app/rill --db "$sandbox/test.db" status --json
)
```

## Review

Use loop mode with Astra (`gpt-6.3-astra`, high). If Astra is out of usage,
run Claude Opus and Claude Fable in parallel. Do not use Grok.
