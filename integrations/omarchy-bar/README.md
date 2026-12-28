# Rill in the Omarchy bar

An Omarchy shell plugin that puts the unread stories of [Rill](https://rill.zainou.com/), an RSS reader, in the bar.
It shows the unread count beside an RSS icon, and a panel with the newest unread stories of all accounts, one
account or one feed. From the panel you can open a story in the Rill window, star it, mark it read and refresh.

![The panel under the bar: eleven unread stories with their feeds and ages, each with a star and a check mark.](preview.png)

The plugin only runs Rill's documented [command line](https://github.com/zainouhq/rill/blob/master/docs/cli.md) and
reads its JSON. It never opens Rill's library or any other file.

## Install

You need Omarchy with shell plugins (tested with Omarchy 4.6) and [Rill](https://github.com/zainouhq/rill#install)
0.1.0 or newer. Open Rill once, so that it has a library. Then:

```bash
omarchy plugin add https://github.com/zainouhq/rill-bar.git --section right
```

To place it next to another widget, use `omarchy bar move zainou.rill --after omarchy.clock`. To update it, use
`omarchy plugin update zainou.rill`, which shows the changes first.

If you copied the plugin's folder by hand before, remove that copy first, as below. That also removes the widget's
settings, so note the ones you changed.

If the `rill` command is not on `PATH`, put its full path in the `command` setting. When the bar shows a warning
icon, open the panel: it says what is wrong.

## Remove

```bash
omarchy plugin remove zainou.rill
```

This takes the widget off the bar and deletes the plugin's folder, with any changes you made to it. A folder that
you copied there by hand is moved to a hidden backup beside it instead, `~/.config/omarchy/plugins/.zainou.rill.bak.<date>`,
which you can delete. Rill and its library are untouched.

## Using it

- **Click** the icon to open the panel, **right-click** to refresh, **middle-click** to open Rill.
- In the panel, `j`/`k` or the arrow keys move between stories, and Left/Right between a story's
  buttons. `Enter` opens the story in the Rill window, which marks it read. `s` stars or unstars,
  `m` (or `x`) marks it read, `r` refreshes, `f` chooses what to show, `w` opens Rill and `Esc` closes.
- **Show** chooses all accounts, one account or one feed. The count follows it. The bar shows at most
  `999+`.

Opening a story starts Rill if it is not running and focuses the Rill window, on its own workspace. If
a refresh holds the library, the open waits for it for up to `refreshTimeoutSec` plus 15 seconds (40 by
default), which covers the bar's own refresh. Rill waits 600 seconds at most, so with a limit above 585 those 15 seconds
shrink. A longer refresh started from a terminal may outlast it.
An open that took more than 10 seconds leaves focus where it is. Starring and marking read update an
open Rill window at once, without bringing it forward. When the panel is closed, a failed action shows
a notification.

## Settings

Set them in the widget's entry in `~/.config/omarchy/shell.json`, or in the bar's widget settings:

| Setting | Default | |
| --- | --- | --- |
| `showCount` | `true` | Show the unread count beside the icon. |
| `limit` | `10` | Stories in the panel, 1–50. |
| `pollSeconds` | `60` | How often to check the count, 15–3600 seconds. `0` checks only when the panel opens, after an action and when the bar comes back. |
| `refreshTimeoutSec` | `25` | How long a refresh may run, 5–600 seconds. |
| `account`, `feed` | empty | The account or feed to show at first, by the ID that `rill accounts` or `rill feeds` prints. |
| `command` | `rill` | The Rill command. |
| `database` | empty | A library other than Rill's default, as `--db` takes it. |

## What it runs, and when

Checking the count runs `rill status` and `rill articles --unread`, which read one snapshot of the
library. They never fetch feeds, start Rill or change anything. Checks stop while the bar is hidden
or the screen is locked, and when the widget is taken off the bar or the plugin is disabled. Requests
that arrive close together become one check, and a check never overlaps another.

Only the actions change the library: `rill star`, `unstar`, `read`, `open` and `refresh`. Refresh is
the only one that reaches the network. After `open`, the plugin runs `hyprctl dispatch` to focus the
window whose process `rill open` names, as Omarchy's own `omarchy-hyprland-focus-app` does: Hyprland
does not always let Rill take focus itself. When no Rill window is open, a refresh runs in the
background, and opening the window, from the bar or the launcher, waits for it. `refreshTimeoutSec`
bounds that wait.

A widget on each monitor checks on its own. An action in one tells the others to check again.

Feed titles and story titles are shown as plain text only. They never leave your computer.

## Source

The plugin is developed in [Rill's repository](https://github.com/zainouhq/rill/tree/master/integrations/omarchy-bar),
with its tests. This text and the files beside it are published from there, so report problems and propose changes there.
To try a checkout, copy the folder:

```bash
cp -rT integrations/omarchy-bar ~/.config/omarchy/plugins/zainou.rill
omarchy plugin enable zainou.rill --section right
```

The shell takes a moment to find a new folder. If the second command says that the plugin is not known, run it again.

[MIT](LICENSE).
