# Contributing to Rill

## Report a problem

Open an issue on [GitHub](https://github.com/zainouhq/rill/issues). Say what you did, what you
expected and what happened, along with your system and the commit or package version you run.
Don't attach your `rill.db`. It can contain account tokens. A small OPML file or a public feed
address that shows the problem is more useful.

For a larger change, open an issue first so we can agree on the approach.

## Send a patch

1. Fork the repository on GitHub and branch from `master`.
2. Keep the change to one topic. Add or update a test when behavior changes, and the
   documentation when it affects what people see or type.
3. Run the checks below, then open a pull request against `master` that explains the change and
   how you tested it.

The GitHub repository mirrors the main one, which the maintainers host on Forgejo, so your pull
request won't be merged on GitHub. A maintainer brings an accepted change into Forgejo with you as
its author, and closes the pull request with a link to the commit once it reaches the mirror.
[Publishing Rill](docs/releasing.md) describes the process.

## Build and test

Install the dependencies for your system from the [build instructions](docs/building.md#build), including
the extra packages listed there for the checks. On Linux, run this from the repository root:

```bash
scripts/check.sh
```

It validates the desktop and AppStream metadata, makes a Debug build in `build/` and runs all the
tests. No checks run on GitHub pull requests, so include the result in yours. On macOS use
`make test`, and on Windows the [CMake commands in the build instructions](docs/building.md#windows-11-x64).

The command-line test `tst_cli` skips a few checks on macOS. To see which ones and why, run
`grep -a '^tst_cli: ' build-tests/Testing/Temporary/LastTest.log` after the tests, or use `scripts/check.sh`,
which prints them.

On Linux, rerun one test after a change with:

```bash
cmake --build build
ctest --test-dir build -R '^tst_settings$' --output-on-failure
```

Try your build with a separate database, so it leaves your own library alone:

```bash
./build/src/app/rill --db /tmp/rill-dev.db
```

Settings and the icon cache are still shared with an installed Rill. `make test` on macOS builds in
`build-tests/` instead, and the program there is `src/app/Rill.app/Contents/MacOS/Rill`.

`makepkg` writes the current version into `PKGBUILD`. Leave that line out of your patch.
