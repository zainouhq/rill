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

The GitHub repository is a mirror, so your pull request won't be merged there. A maintainer brings
an accepted change into Forgejo with you as its author, and closes the pull request with a link to
the commit once it reaches the mirror. [Publishing Rill](docs/releasing.md) describes the process.

## Build and test

Install the dependencies for your system from the [build instructions](README.md#build). On Linux,
run this from the repository root:

```bash
scripts/check.sh
```

It validates the desktop and AppStream metadata, makes a Debug build in `build/` and runs all the
tests. No checks run on GitHub pull requests, so include the result in yours. On macOS use
`make test`, and on Windows the [CMake commands in the README](README.md#windows-11-x64).

To rerun one test after a change:

```bash
cmake --build build
ctest --test-dir build -R '^tst_settings$' --output-on-failure
```

Try your build with a separate database, so it leaves your own library alone:

```bash
./build/src/app/rill --db /tmp/rill-dev.db
```

Settings and the icon cache are still shared with an installed Rill.

`makepkg` writes the current version into `PKGBUILD`. Leave that line out of your patch.
