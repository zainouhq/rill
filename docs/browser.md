# Save tabs from the browser

The Save to Rill extension saves the tab you are looking at to Read Later. Click its toolbar button, or
press Alt+Shift+R, and a small popup says what happened:

- **Saved to Read Later**: Rill stored the link and the page's text, so you can read it offline.
- **Saved the link to Read Later**: Rill stored the link but could not get the page's text, and says why.
  Save it again later to retry. A copy Rill extracted before is kept.
- An error, saying what to do about it.

You can close the popup while it says "Saving": Rill finishes the save. Saving a page that is already in
Read Later marks it unread again and moves it to the top, without making a second copy. A `#section` part
does not count: Rill saves the page's address without it, unless the part after `#` looks like a page of its
own (see `save` in [cli.md](cli.md)). A page that an earlier version saved with its section keeps that
address: saving the page without it, or at another section, adds one more article. Rill saves http and https pages only, so the button refuses browser
pages, local files and other addresses.

It works in Chromium, Google Chrome and Brave, and in Firefox, on Linux. macOS, Windows, Safari and
browsers installed as Flatpak or Snap are not supported yet.

## What it sends, and when

The extension does nothing until you click its button or press its shortcut. Only then does the browser
give it the address of that one tab (the `activeTab` permission). It sends that address, and nothing
else, to Rill's browser host on your computer, which runs `rill save --stdin`, the documented command
line (`docs/cli.md`). The address goes to its standard input, so other users of the computer cannot read it
in the process list. The extension has no other permission besides starting that host (`nativeMessaging`). It
has no background script and cannot see your browsing, other tabs, page contents or history. Nothing is
sent anywhere else. Rill then downloads the page itself to extract its text, as a save from Rill does.

## Install

Rill's browser host comes with Rill. Then add the extension to the browser.

### With Rill's Arch package

The package installs the host and registers it with Chromium, Google Chrome and Firefox for all users.
For Brave, run `/usr/share/rill/browser/install.sh --browser brave` once.

### With the AppImage

Register the host for your user, and keep the AppImage where it is:

```sh
~/Applications/Rill-0.1.0-x86_64.AppImage --browser-host-install
```

The registration names that file. After moving it, or updating to a new AppImage (its name includes the
version), run `--browser-host-install` again from the file you now use. Until then the popup says "Rill
wasn't found" and names the old file.

This registers the host with each of Chromium, Chrome, Brave and Firefox that has a profile, and copies
the extension to `~/.local/share/rill-browser-host/extension`. Add `--browser NAME` (`chromium`, `chrome`,
`brave`, `firefox` or `all`) to choose browsers.

### From a checkout

After building Rill (see the README), register the build:

```sh
integrations/browser/host/install.sh --host build/integrations/browser/rill-browser-host --rill build/src/app/rill
```

`--db PATH` makes the browser save to another library, as `rill --db` does.

### Add the extension

The extension is not in the browsers' stores yet. Load it from the folder Rill installed:
`/usr/share/rill/browser/extension` with the package, or `~/.local/share/rill-browser-host/extension`
after `install.sh` or the AppImage's `--browser-host-install`.

- **Chromium, Chrome, Brave**: open `chrome://extensions`, turn on Developer mode, choose **Load
  unpacked** and pick the folder. The browser keeps it, with the ID `defnchfghchileojeakfgljbkcclmgco`
  that the host accepts.
- **Firefox**: Firefox only keeps add-ons signed by Mozilla, which this one is not yet. Open
  `about:debugging#/runtime/this-firefox`, choose **Load Temporary Add-on** and pick `manifest.json` in the
  folder: it stays until Firefox quits, so load it again after a restart.

To use another shortcut, change it in `chrome://extensions/shortcuts` or, in Firefox, in **Manage
Extension Shortcuts** on `about:addons`.

## Remove

Remove the extension from the browser's extensions page. To remove the host:

- Registered with `install.sh` or the AppImage: run
  `~/.local/share/rill-browser-host/install.sh --uninstall`, the copy registering left there, which works
  even after Rill or the AppImage is gone. `install.sh --uninstall` from Rill, or
  `Rill-0.1.0-x86_64.AppImage --browser-host-install --uninstall`, does the same. It removes
  `~/.local/share/rill-browser-host` (the launcher, the extension copy and the script) and the manifest it
  wrote for each browser: `org.rill.browser_host.json` in `~/.config/chromium/NativeMessagingHosts`,
  `~/.config/google-chrome/NativeMessagingHosts`, `~/.config/BraveSoftware/Brave-Browser/NativeMessagingHosts`
  and `~/.mozilla/native-messaging-hosts`. Deleting those by hand does the same.
- With the Arch package: the host and its registration for all users are part of Rill and go when you
  uninstall Rill. A registration you added for Brave stays: remove it as above.

Removing the host leaves Rill and its library untouched. Without the host, the popup says "Rill's browser
host isn't installed".

## When something goes wrong

| The popup says | What to do |
| --- | --- |
| Rill's browser host isn't installed | Install Rill's package, or register the host as above. |
| Rill's browser host doesn't accept this extension | The host was registered for another extension ID. Load the extension from Rill's folder, then run `install.sh` again. |
| Rill wasn't found | The registered Rill, AppImage or host moved, was updated to a new file or was removed: the popup names the path. Run `install.sh` or `--browser-host-install` again from the Rill you now use, or remove the registration (above) if you removed Rill. |
| Rill's browser host stopped | The host could not run at all, with the browser's own message. Register it again as for "Rill wasn't found". |
| This extension is older than Rill | Load the extension again from Rill's folder (above). |
| Rill's browser host is out of date | Update Rill, so that its host matches the extension. |
| This Rill is too old to save tabs | Update Rill: the host needs `rill save --stdin`. |
| Rill couldn't save this page | Rill's reason follows. "No library" means Rill has not been opened yet: open it once. "Timed out" means Rill ran out of time, for example behind a long refresh: the link may be saved without its text. Check Read Later, or save again (it makes no second copy). |
| Rill took too long | The open Rill window, or another Rill command holding the library, took the save but did not answer within two minutes. It can still finish: check Read Later. |
| Rill can't save this page | The tab is not an http or https page. |

## How it fits together

| Part | Where |
| --- | --- |
| Extension | `integrations/browser/extension`, installed to `/usr/share/rill/browser/extension` |
| Host | `rill-browser-host`, installed to `/usr/lib/rill` by the package (`libexec/rill` elsewhere), inside the AppImage |
| Per-user setup | `integrations/browser/host/install.sh`, installed to `/usr/share/rill/browser/install.sh` |
| Host manifests | `org.rill.browser_host.json`, in each browser's native messaging folder |

The package writes the manifests to `/etc/chromium/native-messaging-hosts`,
`/etc/opt/chrome/native-messaging-hosts` and `/usr/lib/mozilla/native-messaging-hosts`. `install.sh`
writes them to `~/.config/chromium/NativeMessagingHosts`, `~/.config/google-chrome/NativeMessagingHosts`,
`~/.config/BraveSoftware/Brave-Browser/NativeMessagingHosts` and `~/.mozilla/native-messaging-hosts`, and
points them at a small launcher in `~/.local/share/rill-browser-host`. Chromium-based browsers accept the
extension ID `defnchfghchileojeakfgljbkcclmgco`, which the public key in the extension's manifest fixes, and
Firefox the add-on ID `save-tab@rill.zainouhq`.

The browser starts the host for each save and exchanges one message with it, as native messaging
prescribes: a 32-bit length in native byte order, then UTF-8 JSON.

- The extension sends `{"version": 1, "url": "https://…"}`.
- The host checks it is an http or https address, then runs `rill save --json --stdin [--db PATH]` in
  its own session, so that closing the popup does not stop it. The address is Rill's whole standard input,
  complete before Rill starts. The host waits for Rill's timeout (120 seconds) plus 15 seconds.
- It replies `{"version": 1, "ok": true, "id": "42", "extracted": true}`, where `extracted` is the save
  command's acknowledgement, with an optional `detail` giving Rill's warning, or
  `{"version": 1, "ok": false, "error": CODE, "detail": "…"}`. `error` is `bad-request`, `not-web`, `no-rill`
  (detail: the path it tried), `unsupported` (a Rill without `save --stdin`), `failed` (detail: Rill's reason) or
  `timeout`.

The host finds Rill installed beside it (`/usr/lib/rill/../../bin/rill`), or the one its launcher names
with `--rill`. It never looks Rill up on `PATH`. Inside the AppImage it runs the AppImage itself.

## Tests

`ctest -R tst_browser` runs the host against a fake Rill, `install.sh` in a throwaway home, and the whole
path in headless Chromium and Firefox with fresh profiles: saving twice, Unicode addresses, refused pages,
a missing or removed host, a moved Rill, closing the popup while saving, and reading the save offline. The
browser tests skip when the browser is missing. Set `RILL_TEST_CHROMIUM` or `RILL_TEST_FIREFOX` to a
browser binary to choose one, such as a Firefox Developer Edition unpacked anywhere.
