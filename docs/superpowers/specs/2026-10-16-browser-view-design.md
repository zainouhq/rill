# Browser view (Reeder-style in-app page) — design

## Intent

In Reeder on macOS, pressing `Right` on an article in the list opens the article's web page
inside the app. The left pane slides away and the article pane widens, with animation. `Up`/`Down`
scroll the page, and `Left` closes the page and brings the left pane back. The user wants the same
in Rill so they can read the full original page without leaving the keyboard flow or switching to
Brave.

What the page is for (the user's words): "I just want to be able to read. Clicking on links or
videos only with mouse."

## Goals

- `Right` with the article list focused and an article selected opens that article's link (its
  `url`, http/https only) as a live web page in the article pane. Focus moves to the article pane.
- Opening it animates. In the three-pane layout, the accounts pane and the sidebar slide out and
  the article pane widens to take their space. The article list stays where it is. Use the
  existing pane `Behavior`s (`Style.paneSlide`, `easeOutQuint`) so it moves like the
  sidebar-collapse toggle does. With `reduceMotion` the change is instant.
  - Concretely: the list slides to x = 0 and keeps its width, and the article pane takes all the
    width to the right of the list. *(My call.)*
- While the page is open:
  - `Up`/`Down` scroll it by a line, using the generic `ArticleView.scrollLines(dir)`. That
    function comes from a separate fix that lands first: with the article pane focused, `Up`/`Down`
    scroll the rendered article too, and no longer change the selected article. The user asked
    for this, and it replaces the view-modes spec's "arrows behave like J/K" for pane 3 only.
    `J`/`K` still step articles from every pane.
  - `Space`/`Shift+Space` page down and up. At the end of the page `Space` does not jump to the next
    article; on a live page that would be surprising. *(My call.)*
  - The mouse works normally: wheel scrolling, clicking links, playing embedded videos.
- `Left` (and `Escape`) closes the page. The article pane goes back to the normal rendered article,
  the accounts pane and sidebar slide back to how they were before, and focus returns to the
  article list.
- The page is a reading surface, not a browser. It has no address bar, no tabs and no history UI.

## Non-goals

- Logging in to sites. Nothing persists: the profile is off-the-record, so cookies and storage
  last only for the session.
- Typing into page forms by keyboard. Rill's single-key shortcuts stay active. *(My call: a page
  search box clicked with the mouse may lose keys to J/K etc. This is accepted for now and should
  be noted in the code.)*
- Back/forward history keys.
- Remembering across restarts that the page was open.

## Anti-goals (would make it a failure even if it works)

- The page can reach anything beyond the web: file:// URLs, custom schemes, popups, downloads,
  or permission prompts (camera, mic, location, notifications, screen capture).
- The page shares the cookie/storage profile of the rendered-article view. That view relies on a
  locked-down, script-blocking setup (spec §10 of `2026-09-04-rill-design.md`).
- Arrow keys behave differently from the view-modes spec plus the arrow-scroll fix in any
  situation other than "browser view open".
- Opening or closing the page changes the persisted sidebar-collapsed or accounts-visible
  settings.

## Behaviour details

### Opening

- Trigger: `Right` when `focusedPane === 2` and an article is selected whose url is http(s).
  Without a usable url, `Right` keeps today's behaviour (focus moves to the article pane).
- `Return`/`Enter` focus the article pane with the rendered article, not the web page. *(My
  call. It gives the keyboard a way to reach the rendered article.)* (Correction: before this
  feature `Return` did nothing in the list, so this is a new binding rather than today's
  behaviour. With an article shown, `Return` from the list focuses the article pane, pushing
  it in stack mode.)
- Opening marks the article read through the normal selection path. Nothing new is added.
- Layouts:
  - **Three-pane:** described above.
  - **Overlay** (sidebar is already an overlay): the page replaces the article content. Nothing
    slides.
  - **Stack:** `Right` from the list pushes the article pane showing the page, and `Left` pops back
    to the list.

### While open

- Selecting a different article loads its page in the same browser view, so the view stays open.
  This covers `J`/`K` and a mouse click on a list row. *(My call.)* Keyboard focus stays on the
  article pane: a list click while the browser is open does not move focus to the list. So `Up`/
  `Down` keep scrolling the page and `Left` keeps meaning "close". *(My call.)*
- `M`, `S`, `L`, `V`, `B`, `Shift+C` act on the current article as today. `V`/`B` open the
  article's original url, not the page's current url after in-page navigation.
- `T` (Reader View) closes the page and shows the Reader View of the article. *(My call.)*
- Clicking a link navigates inside the browser view, for http/https only. Anything else is
  rejected. A link that wants a new window (`target=_blank`, middle click) opens in the system
  browser through `App.openInBrowser`, which already filters schemes.
- Layout of the pane: the article toolbar (star, read, Reader View, open in browser) stays at
  the top so the mouse can still reach it, and the article's title/metadata header is hidden. The
  page fills the rest. *(My call.)*
- A thin load-progress line shows just under the toolbar while the page loads. If the
  load fails, show a short message with "press V to open in the browser", in the same style as
  the existing "too large" message.
- Changing the view in the sidebar (or the view mode) closes the browser view first.

### Closing

- `Left` or `Escape` closes it. Escape keeps its current priority order: dialogs and search
  first, then the browser view.
- The sidebar and accounts pane return to their state before opening. If the user had the
  sidebar collapsed, it stays collapsed.
- The page is unloaded, not just hidden, so audio and video stop.

## Constraints

- Qt 6.11 QtWebEngine. Use a separate `WebEngineView` (or an equivalent separate instance) with its
  own `WebEngineProfile`: `offTheRecord: true`, a normal browser user agent (not "Rill", so sites
  serve their normal page), JavaScript on, local storage on, `javascriptCanOpenWindows: false`,
  `localContentCanAccessFileUrls: false`, `pluginsEnabled: false`.
- Every feature-permission request is denied, every download cancelled, and fullscreen requests
  rejected. *(My call. Fullscreen is a later nice-to-have.)*
- Only http/https main-frame navigations are allowed.
- Existing tests must pass (20 suites). New behaviour gets QML tests in `tests/qml` where it can be
  observed offscreen: state flags, pane widths and x, focus, and which view is visible. Actual page
  loading may not be testable offscreen, so test through a seam (e.g. the requested url).
- Shortcut docs (`KeyMap.qml`) describe Right/Left/Up/Down in the browser view.

## Left to the builder

- Whether the browser view is a second `WebEngineView` inside `ArticleView.qml` or a new
  component.
- The exact way the left panes are hidden. A transient "browserOpen" flag that `visiblePanes()`
  and the width maths read is the expected shape. It must not touch the persisted
  `sidebarCollapsed`.
- Progress-line styling, using Theme colours.
- How keyboard focus is held so the page doesn't swallow the app's shortcuts.
