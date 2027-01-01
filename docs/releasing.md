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
annotated tag, its message, author and target in Forgejo and publish the
release there. Then manually run the workflow on `master` with that single
tag name in `release_tag`. Leaving the input blank retries just the branch.
Creating a tag alone publishes nothing to GitHub.

With a tag, the workflow also makes [the release on GitHub](https://github.com/zainouhq/rill/releases) with the notes
and the files people download themselves: the AppImage, the DMGs, the Windows installer, the licenses and the signed
`SHA256SUMS`. Rill updates itself from downloads.zainou.com only, so the patches and the repository for Arch are not
there. `scripts/github-release.mjs` checks the files against the signature and publishes the release once GitHub has
all of them. Links in the notes to files of the tag or `master` on Forgejo lead to GitHub there. If it fails, run the
workflow again with the same tag. To correct the title or notes later, edit them on Forgejo and run it again too: it
replaces the ones on GitHub, including anything edited there. `node --test tests/scripts/tst_github_release.mjs`
rehearses it offline.

This needs the Actions secret `RILL_GITHUB_RELEASE_TOKEN`: a
[fine-grained token](https://github.com/settings/personal-access-tokens/new) with `zainouhq` as its owner, for the
repository `rill` alone, with **Contents: Read and write**. Replace it before it expires.

The Forgejo workflow **Linux downloads** builds the files a release offers. A run on
the tag refuses a tag that does not name the version in `CMakeLists.txt`. It uploads the
`Rill-linux-x86_64` artifact only after every test and check passed, so a run without
that artifact has nothing to publish. Before attaching the files anywhere, check that the
run's commit is the tag's, unpack the artifact and run `sha256sum -c SHA256SUMS`.
`scripts/verify-downloads.sh DIR` repeats the checks on the unpacked files. Offer the
whole set, licenses and `SHA256SUMS` included.

The Forgejo workflow **macOS download** does the same for the Mac, on tags and on manual runs. It
uploads the `Rill-macos` artifact, the DMGs `arm64` for Apple silicon and `x86_64` for Intel with
`SHA256SUMS-macos`, only after Apple notarized them and the apps in them passed their checks. On a Mac with Apple
silicon it checks the Intel app [without starting it](building.md#macos-download). Check the commit and the checksum
as above. The runner's Mac needs someone logged in, the Zainou Developer
ID certificate, which expires on 2028-01-22, and the `zainou-notary` credentials. The [build
instructions](building.md#macos-download) describe both. Before tagging, check for a newer OpenSSL
3.5 than the one `scripts/macos-qt.sh` pins. Before the first release, open the downloaded DMGs on a
Mac that has never run Rill.

The Forgejo workflow **Windows download** does the same for Windows, on tags and on manual runs. It uploads the
`Rill-windows-x64` artifact, an installer with `SHA256SUMS-windows`, only after the tests passed and the installer
was tried. The runner's PC, with the label `windows`, needs Git, Node.js, someone logged in and the screen
unlocked for the whole run, because the tests open windows. The [build instructions](building.md#windows-download)
say what else it needs.

The Windows download is not signed yet, so SmartScreen warns about it, and Smart App Control, where it is on,
blocks it. To sign it, set the variable `RILL_WINDOWS_SIGN` in the repository's Actions settings to the
command that signs one file, a script whose path has neither spaces nor quotes. Keep the certificate and its
password on the runner, not in the variable. The build then fails if a signature is not valid.

## Assemble the release

Unpack the three artifacts of the tag's runs and put them together on Arch or Omarchy:

```bash
RILL_UPDATE_SIGNING_KEY=FILE RILL_PACKAGE_SIGNING_KEY=FILE \
    scripts/assemble-release.sh Rill-linux-x86_64 Rill-macos Rill-windows-x64 release
```

Leave `Rill-windows-x64` out for a release without a Windows download. The script checks all sets, writes one `SHA256SUMS` for all files and signs it in `SHA256SUMS.sig`. Installed copies
install a version only if that Ed25519 signature fits the [public key](../data/update-key.pem) built into them.
Back up the private key offline. Without it, nobody's Rill can update itself, and everyone has to download the
next version by hand. To change the key, first release a version that contains the new one and is still signed
with the old one.

The script adds `CHANGELOG.md` from this checkout, so run it on the release's tag. Copies of Rill show the changes since
their version from it before they update. It stops unless the first version in the file is the one you release. Rill also
updates to a release without that file, but then can't say what is new.

The script also makes the pacman repository that Arch and Omarchy install Rill from: `rill.db`, `rill.files`, the
signatures of both and of the package, and `rill-package-key.asc`. People add
`https://downloads.zainou.com/rill/latest` as its server, so every release needs these files. Pacman stops a whole system
update when it cannot read a repository. `RILL_PACKAGE_SIGNING_KEY` is the private OpenPGP key to
[data/package-key.asc](../data/package-key.asc), which was made like this:

```bash
export GNUPGHOME=$(mktemp -d)
gpg --batch --passphrase '' --quick-gen-key 'Rill packages' ed25519 sign never
gpg --armor --export-secret-keys > PRIVATE_KEY_FILE
gpg --armor --export > data/package-key.asc
```

Back it up offline too. With another key, everyone has to trust that one by hand before Rill updates again.

Attach all files of `release/` at once to a stable release in Forgejo, on a tag of the form `v1.2.3`.
downloads.zainou.com copies them from there once `rill` is among its projects, and takes files up to 300 MiB.
The builds download the published version from it and check its signature to make the small patches, so publish
one version before you tag the next. A tag's build fails if downloads.zainou.com cannot be reached. A copy that is several versions behind downloads the whole new version.

Installed copies also rely on the following. Changing any of them leaves people on the version they have: the
address, the file names of the AppImage, the DMGs, the Windows installer and the patches, `Rill.app` at the top of
the DMG, the installer's options `/S /PREPARE` and the `part\bin\rill.exe` that they make beside it, the
names `rill.exe` and `QtWebEngineProcess.exe` in that `bin`, `uninstaller` beside `bin`, what
`rill --version` prints, the bundle identifier and the team that signs the Mac app.

Up to 0.1.9 a release also had a `universal` DMG for both processors. An installed universal Rill turns into the one
for its Mac's processor at its next update. Only 0.1.0 can't: it knows no other DMG and says that the new version has no
file for this system. People who still have it download Rill once from the website.

## What the mirror pushes

The only refspecs passed to an atomic push are

- `refs/heads/master:refs/heads/master`
- `refs/tags/<name>:refs/tags/<name>` for the one approved `v*` name, with no
  slash, pointing to a commit reachable from `master`.

The push disables automatic tag following. It never forces, prunes or deletes
refs. Work branches, review refs and local checkpoints stay out of the
mirror. Do not configure a second push mirror for `peter/rill` or use a blanket mirror push.

## The Omarchy bar plugin

`omarchy plugin add` installs a whole repository, so the same workflow publishes `integrations/omarchy-bar` with its
history to `peter/rill-bar` on Forgejo whenever master changes, and a push mirror in that repository's settings copies it
to the public `zainouhq/rill-bar` on GitHub, which people install from. Never commit to either directly: a commit on
Forgejo stops the publishing, and the mirror overwrites one on GitHub. Raise `version` in the plugin's `manifest.json`
with each change people should get. `tests/scripts/tst_mirror_bar.sh` rehearses the publishing offline.

The workflow fails when GitHub does not have the new version after about three minutes. The push mirror's settings show its last
error and can synchronize it again. Then run the workflow again.

To set it up:

1. Create both repositories, public and empty.
2. In the Forgejo one, add a push mirror to `git@github.com:zainouhq/rill-bar.git` with SSH authentication, on every push.
   Add the key it shows to the GitHub repository as a write-enabled deploy key.
3. Add another, write-enabled deploy key to the Forgejo repository. Save its private key in `peter/rill` as the Actions
   secret `RILL_BAR_MIRROR_KEY` and set the variable `RILL_BAR_MIRROR_ENABLED` to `true`.
4. If the first run fails because of the default branch, set it to `master` on GitHub and run the workflow again.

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
runs. For immediate revocation, remove the GitHub deploy key and revoke the
token of `RILL_GITHUB_RELEASE_TOKEN` in [GitHub's settings](https://github.com/settings/personal-access-tokens),
and replace both secrets before resuming. If GitHub
diverges, preserve its tip, inspect the difference and reconcile any intended
work through Forgejo before resuming. Never force a retry. To undo a faulty
change, revert it on Forgejo master, verify the fix, then re-enable and run
the workflow. Correct a bad release with a new version. Keep published tags
immutable. If private data was exposed, pause, revoke affected credentials
and arrange coordinated cleanup of both hosts and any public copies.
