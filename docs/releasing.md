# Publishing Rill

Forgejo is the source of truth. Maintainers merge changes and create release
tags there. [GitHub](https://github.com/zainouhq/rill) is the public mirror.
Report problems or propose patches through GitHub issues or pull requests.
A maintainer brings accepted work into Forgejo, preserves authorship, and
closes the GitHub request with a link to the mirrored commit. Never merge
directly on GitHub.

## What gets published

The Forgejo workflow **Publish GitHub mirror** is the sole publisher. A push
to `master` publishes that branch. To approve a release, review the exact
annotated tag, its message, author and target in Forgejo, then manually run
the workflow on `master` with that single tag name in `release_tag`. Leaving
the input blank retries just the branch. Creating a tag alone publishes
nothing to GitHub. Downloads and release notes are separate.

The Forgejo workflow **Linux downloads** builds the files a release offers. A run on
the tag refuses a tag that does not name the version in `CMakeLists.txt`. It uploads the
`Rill-linux-x86_64` artifact only after every test and check passed, so a run without
that artifact has nothing to publish. Before attaching the files anywhere, check that the
run's commit is the tag's, unpack the artifact and run `sha256sum -c SHA256SUMS`.
`scripts/verify-downloads.sh DIR` repeats the checks on the unpacked files. Offer the
whole set, licenses and `SHA256SUMS` included.

The Forgejo workflow **macOS download** does the same for the Mac, on tags and on manual runs. It
uploads the `Rill-macos-universal` artifact, a DMG for Apple silicon and Intel with
`SHA256SUMS-macos`, only after Apple notarized the DMG and the app in it passed its checks. Check
the commit and the checksum as above. The runner's Mac needs someone logged in, the Zainou Developer
ID certificate, which expires on 2028-01-22, and the `zainou-notary` credentials. The [build
instructions](building.md#macos-download) describe both. Before tagging, check for a newer OpenSSL
3.5 than the one `scripts/macos-qt.sh` pins. Before the first release, open the downloaded DMG on a
Mac that has never run Rill.

The only refspecs passed to an atomic push are

- `refs/heads/master:refs/heads/master`
- `refs/tags/<name>:refs/tags/<name>` for the one approved `v*` name, with no
  slash, pointing to a commit reachable from `master`.

The push disables automatic tag following. It never forces, prunes or deletes
refs. Work branches, review refs and local checkpoints stay out of the
mirror. Do not configure a second push mirror or use a blanket mirror push.

## Initial setup

1. Review the full history reachable from Forgejo master, including identities,
   trailers, deleted files and any proposed tag. Confirm public author attribution.
   Run `tests/scripts/tst_mirror.sh` to exercise temporary bare repositories.
2. Create an empty public `zainouhq/rill` without starter files. Inspect
   `git ls-remote --symref https://github.com/zainouhq/rill.git` first. For an
   existing destination, require default branch `master` at the source tip
   or an ancestor. Stop on any unexplained refs, divergent commits or tag
   differences. Confirm that no other publisher is configured.
3. Add a dedicated, write-enabled SSH deploy key to this one GitHub repository.
   Save the matching private key as Forgejo repository Actions secret
   `RILL_MIRROR_KEY`. Restrict workflow edits and repository write access to
   trusted maintainers. The workflow pins GitHub's
   [published host key](https://docs.github.com/en/authentication/keeping-your-account-and-data-secure/githubs-ssh-key-fingerprints).
4. Set Forgejo repository Actions variable `RILL_MIRROR_ENABLED` to `true`.
   Manually run **Publish GitHub mirror** on `master` with an empty tag input.
   The workflow checks the destination again before pushing and verifies
   the resulting branch and tag after the push.

## Verify and recover

From a checkout with Forgejo as `origin`, compare both results. The public
`HEAD` must resolve to `refs/heads/master` with the same commit as Forgejo.
For each approved release compare both the tag object and its peeled
`^{}` commit. A matching retry is safe.

```bash
git ls-remote --symref origin HEAD refs/heads/master 'refs/tags/v*'
git ls-remote --symref https://github.com/zainouhq/rill.git HEAD refs/heads/master 'refs/tags/v*'
```

To pause, set `RILL_MIRROR_ENABLED` to `false` and cancel pending and active
runs. For immediate revocation, remove the GitHub deploy key. If GitHub
diverges, preserve its tip, inspect the difference and reconcile any intended
work through Forgejo before resuming. Never force a retry. To undo a faulty
change, revert it on Forgejo master, verify the fix, then re-enable and run
the workflow. Correct a bad release with a new version. Keep published tags
immutable. If private data was exposed, pause, revoke affected credentials
and arrange coordinated cleanup of both hosts and any public copies.
