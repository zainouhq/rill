# Rill motion checklist (spec §14)

Use the [desktop verification sample](desktop-ui-verification.md) and record the
build, platform, scale and theme. Repeat with pointer and keyboard input. Check
the next action after each transition, including when you interrupt one.

| Appearance | Width in logical pixels | List density | Reduce motion |
|---|---|---|---|
| [ ] Osaka Jade [ ] Flexoki Light [ ] System light [ ] System dark | [ ] ≥1100 [ ] 700–1099 [ ] 480–699 | [ ] Standard [ ] Ultra-compact | [ ] Off [ ] On |

| # | Interaction | Expected | OK |
|---|---|---|---|
| 1 | Sidebar collapse/expand (Ctrl+\ or drag the splitter below its minimum) | width slides 300 ms easeOutQuint, panes reflow, content fades 150 ms | [ ] |
| 2 | Accounts pane (U) | slides like the sidebar; the selected account shows the focus | [ ] |
| 3 | Pane focus (Left/Right) | Focus fades over 120 ms. Check the row edge or solid selection and the pane inset when no selected row is visible. The inset is not there when Rill opens, and a click puts it away. | [ ] |
| 4 | Overlay sidebar (700–1099 px, Left from list) | slides in from −W over 280 ms with 30 % scrim | [ ] |
| 5 | Stack push/pop (<700 px) | incoming from right, outgoing to −W/3 at 60 % opacity, 320 ms; edge drag tracks the finger and springs back | [ ] |
| 6 | Selecting an article | Article fades over 180 ms and rises 8 px over 220 ms. Rapid J/K and a click leave the same story highlighted and displayed. | [ ] |
| 7 | Row swipe right / left | icon scales 0.6→1 and overshoots 1.15 past 64 px; release past threshold toggles read / star; row springs back | [ ] |
| 8 | Marking a story read or unread | text fades to or from gray and the icon and thumbnail dim or brighten over 200 ms, on the selected row too | [ ] |
| 9 | Unread badge count | Digits change immediately, including during rapid updates. The count disappears at zero and returns without animation. | [ ] |
| 10 | Pull to refresh | indicator rotates with pull, spins while syncing, list springs back | [ ] |
| 11 | Reader View (T) / Bionic (Shift+B) | snapshot cross-fade over 200 ms | [ ] |
| 12 | Folder collapse (X) | chevron rotates 90° over 180 ms; rows fade/displace over 220 ms | [ ] |
| 13 | Hover on rows/buttons | fill fades to 8 % over 120 ms | [ ] |
| 14 | Toast | rises with fade over 220 ms, auto-dismisses after 4 s | [ ] |
| 15 | Mark-as-read-on-scroll (enable per account in Settings) | rows fade to gray as they pass the top, after a 500 ms pause | [ ] |
| 16 | Clear (C) | read rows collapse with a 15 ms stagger | [ ] |
| 17 | Window resize across a mode boundary | panes reflow over 250 ms, no jump cuts | [ ] |
| 18 | Reduce motion on | Rill transitions finish immediately. Swipes still track input. Delayed page loads leave the current story and focus intact. | [ ] |
| 19 | ←/→ across all four panes with Accounts shown (U) | focus moves without any pane sliding in 3-pane mode; sidebar slides in/out in 2-pane mode | [ ] |
| 20 | Search (`/`), type, resize, Esc | Search fades over 150 ms. Preserve query and caret through the pane changes. Esc closes once and J navigates the list. | [ ] |
| 21 | FreshRSS sign-in banner | slides down under the top edge over 220 ms; dismiss slides it back | [ ] |
| 22 | Add FreshRSS account (Settings) | dialog scales/fades in over 200 ms; "Signing in…" state disables the button | [ ] |
| 23 | Sync with pending actions (R) | status line shows pending count falling to 0; no list jump when remote state arrives | [ ] |
| 24 | Re-login after an auth error | banner disappears, sync resumes, queued changes reach the server | [ ] |
| 25 | Toggle density in Settings, then Esc | Keep selection, reading position and unread state. The hints update with focus and the next click hits the visible row. | [ ] |
| 26 | Open Settings and shortcut help at 480 × 400 | Tab reaches visible controls. Dismiss each overlay and check that focus returns to the list. | [ ] |
| 27 | Reader View, Website, then Left | The site closes. The same article stays selected, search stays closed and S affects only that article. | [ ] |
| 28 | Change theme or text size during navigation | Check contrast and focus after reflow. The visible headline and body still belong to the same article. | [ ] |
| 29 | The [README recording](media/README.md#the-recording-step-by-step): J, J, K, T, Right, Left, L, B, J, with the browser open behind Rill | Each step finishes before the next key and matches the recording. After B, the last J moves the list without a click. On Windows and on Linux desktops other than Hyprland, the browser comes to the front instead. | [ ] |
