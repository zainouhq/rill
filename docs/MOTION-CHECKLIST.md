# Rill motion checklist (spec §14)

Run on: [ ] Osaka Jade  [ ] Flexoki Light  ·  Width: [ ] ≥1100  [ ] 700–1099  [ ] <700  ·  Reduce motion: [ ] off  [ ] on

| # | Interaction | Expected | OK |
|---|---|---|---|
| 1 | Sidebar collapse/expand (Ctrl+\ or drag the splitter below its minimum) | width slides 300 ms easeOutQuint, panes reflow, content fades 150 ms | [ ] |
| 2 | Accounts pane (U) | slides like the sidebar; focus inset moves to it | [ ] |
| 3 | Pane focus (Left/Right) | 1 px accent inset fades out/in over 120 ms | [ ] |
| 4 | Overlay sidebar (700–1099 px, Left from list) | slides in from −W over 280 ms with 30 % scrim | [ ] |
| 5 | Stack push/pop (<700 px) | incoming from right, outgoing to −W/3 at 60 % opacity, 320 ms; edge drag tracks the finger and springs back | [ ] |
| 6 | Selecting an article | article view fades 180 ms and rises 8 px over 220 ms; list highlight glides 180 ms | [ ] |
| 7 | Row swipe right / left | icon scales 0.6→1 and overshoots 1.15 past 64 px; release past threshold toggles read / star; row springs back | [ ] |
| 8 | Unread dot on read | scale 1→0.4 and fade over 200 ms | [ ] |
| 9 | Unread badge count | digits roll vertically over 200 ms; badge scales away at 0 | [ ] |
| 10 | Pull to refresh | indicator rotates with pull, spins while syncing, list springs back | [ ] |
| 11 | Reader View (T) / Bionic (Shift+B) | snapshot cross-fade over 200 ms | [ ] |
| 12 | Folder collapse (X) | chevron rotates 90° over 180 ms; rows fade/displace over 220 ms | [ ] |
| 13 | Hover on rows/buttons | fill fades to 8 % over 120 ms | [ ] |
| 14 | Toast | rises with fade over 220 ms, auto-dismisses after 4 s | [ ] |
| 15 | Mark-as-read-on-scroll (enable per account in Settings) | dots fade as rows pass the top, after a 500 ms pause | [ ] |
| 16 | Clear (C) | read rows collapse with a 15 ms stagger | [ ] |
| 17 | Window resize across a mode boundary | panes reflow over 250 ms, no jump cuts | [ ] |
| 18 | Reduce motion on | every item above completes instantly; swipes still work | [ ] |
| 19 | ←/→ across all four panes with Accounts shown (U) | focus inset moves without any pane sliding in 3-pane mode; sidebar slides in/out in 2-pane mode | [ ] |
| 20 | Search (`/`), type, Esc | field slides open over 180 ms, results replace the list with a cross-fade, Esc restores the view | [ ] |
| 21 | FreshRSS sign-in banner | slides down under the top edge over 220 ms; dismiss slides it back | [ ] |
| 22 | Add FreshRSS account (Settings) | dialog scales/fades in over 200 ms; "Signing in…" state disables the button | [ ] |
| 23 | Sync with pending actions (R) | status line shows pending count falling to 0; no list jump when remote state arrives | [ ] |
| 24 | Re-login after an auth error | banner disappears, sync resumes, queued changes reach the server | [ ] |
