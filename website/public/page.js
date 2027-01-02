const page = document.querySelector('.map')
const $ = selector => page.querySelector(selector)
const calm = matchMedia('(prefers-reduced-motion: reduce)')
const glide = () => calm.matches ? 'auto' : 'smooth'

/* The river */

const titles = ['A river in the high meadows', 'A typeface for train stations', 'The return of the swallows', 'Why I keep a tiny home server', 'Listening to the city at dawn', 'The last letterpress on the island', 'Notes on a quieter desktop', 'A pocket guide to the night sky', 'A chair made from a single board', 'The sound of a shortwave radio', 'A library with no front door', 'Repairing a wooden kayak', 'A field guide to moss', 'Letters from the lighthouse', 'Soup for a snowed-in week', 'The map with no roads', 'Learning to read the clouds', 'Postcards from a slow train']
const present = channels.length - 1
let now = 0               // the headline being read; one past the last is the lake
const line = (d, color, width) => `<path class="channel" d="${d}" style="stroke:${color}" stroke-width="${width}"/>`
$('#old').innerHTML = channels.slice(0, present).map((d, i) => line(d, 'var(--edge)', 57) + line(d, `var(--c${i % 7})`, 54)).join('')

// A headline needs a long enough bend, clear of the app window and the lake.
const spots = bends.filter(b => b.y > 60 && b.y < 6300 && !(b.y > 880 && b.y < 1850) && b.l > 440).slice(0, titles.length)
$('#river').innerHTML = line(channels[present], 'var(--ink)', 58)
$('#headlines').innerHTML = spots.map((b, i) => `<g class="bend unread">
  <path id="bend${i}" d="${b.d}" fill="none"/>
  <text><textPath href="#bend${i}" startOffset="50%">${titles[i]}</textPath></text>
  <circle class="sign dot" r="5"/>
  <path class="sign star" d="M0-11L3.2-3.7L11-3L5.1 2.2L6.9 10L0 5.9L-6.9 10L-5.1 2.2L-11-3L-3.2-3.7Z"/>
  <path class="sign flag" d="M-6.5-10H6.5V10L0 4.8L-6.5 10Z"/></g>`).join('')
const stories = [...page.querySelectorAll('#headlines .bend')].map((node, i) => ({node, ...spots[i], title: titles[i], unread: true, starred: false, saved: false}))

// Signs ride the curve beside the headline, whatever its length.
document.fonts.ready.then(() => document.fonts.load('italic 23px Caslon')).then(() => {
  for (const story of stories) {
    const {node} = story
    const path = node.querySelector('[id^=bend]')
    const middle = path.getTotalLength() / 2
    const half = node.querySelector('text').getComputedTextLength() / 2
    for (const [sign, at] of [['dot', -half - 16], ['star', half + 20], ['flag', half + 46]]) {
      const a = path.getPointAtLength(middle + at - 2), b = path.getPointAtLength(middle + at + 2)
      node.querySelector('.' + sign).setAttribute('transform', `translate(${(a.x + b.x) / 2} ${(a.y + b.y) / 2}) rotate(${Math.atan2(b.y - a.y, b.x - a.x) * 180 / Math.PI})`)
    }
  }
})

/* The current: one bright stretch of water that runs along the river to the headline being read */

// Points along the present river, each with its distance from the source and the way across.
const course = []
{
  const [x0, y0, ...curves] = channels[present].match(/-?[\d.]+/g).map(Number)
  let x = x0, y = y0, at = 0
  for (let i = 0; i < curves.length; i += 4) {
    const [cx, cy, ex, ey] = curves.slice(i, i + 4), sx = x, sy = y
    for (const t of [0, .25, .5, .75, 1].slice(i && 1)) {
      const along = (from, by, to) => (1 - t) ** 2 * from + 2 * t * (1 - t) * by + t * t * to
      const nx = along(sx, cx, ex), ny = along(sy, cy, ey)
      const dx = (1 - t) * (cx - sx) + t * (ex - cx), dy = (1 - t) * (cy - sy) + t * (ey - cy), d = Math.hypot(dx, dy)
      at += Math.hypot(nx - x, ny - y)
      course.push({x: x = nx, y: y = ny, at, across: [-dy / d, dx / d]})
    }
  }
  for (const point of course) point.at *= reach / at
}
// The outline of the wet stretch, with round ends, for a band that shows the map from (left, top) at this scale.
function outline(start, end, left, top, scale) {
  const next = at => course.findIndex((point, i) => i > 0 && point.at > at || i === course.length - 1)
  const on = at => {
    const b = next(at), from = course[b - 1], to = course[b], part = (at - from.at) / (to.at - from.at)
    return {x: from.x + (to.x - from.x) * part, y: from.y + (to.y - from.y) * part, across: to.across}
  }
  const wet = [on(start), ...course.slice(next(start), next(end)), on(end)], r = 22
  const bank = side => wet.map(({x, y, across: [ax, ay]}) => `${((x + ax * r * side - left) * scale).toFixed(2)} ${((y + ay * r * side - top) * scale).toFixed(2)}`)
  const bend = `A${r * scale} ${r * scale} 0 0 `
  return `M${bank(1).join('L')}${bend}0 ${bank(-1).reverse().join('L')}${bend}0 ${bank(1)[0]}Z`
}
// Each end is a spring. The leading end is the quicker one, so the water stretches out and then gathers.
// When another key comes while it still moves, the back end hurries, so few headlines are lit at once.
const pace = {lead: 10, trail: 4.2, hurry: 7}
const tail = {at: 0, speed: 0, goal: 0, pull: 0}, head = {...tail}
let last = 0              // time of the previous frame, or 0 at rest
function flow(jump) {
  const story = stories[now]
  const [from, to] = story ? [story.from, story.to].sort((a, b) => a - b) : [reach, reach]
  if (from === tail.goal && to === head.goal) return
  const down = from > tail.goal, trail = last ? pace.hurry : pace.trail
  Object.assign(tail, {goal: from, pull: down ? trail : pace.lead})
  Object.assign(head, {goal: to, pull: down ? pace.lead : trail})
  if (jump || calm.matches) {
    for (const end of [tail, head]) Object.assign(end, {at: end.goal, speed: 0})
    paint()
  } else if (!last) {
    last = performance.now()
    requestAnimationFrame(run)
  }
}
function run(time) {
  const t = Math.max(0, time - last) / 1000
  let resting = true
  for (const end of [tail, head]) {
    // Critically damped, solved exactly, so the frame rate does not change the motion.
    const off = end.at - end.goal, push = end.speed + end.pull * off, fade = Math.exp(-end.pull * t)
    end.at = end.goal + (off + push * t) * fade
    end.speed = (end.speed - end.pull * push * t) * fade
    if (Math.abs(end.at - end.goal) < .5 && Math.abs(end.speed) < 8) Object.assign(end, {at: end.goal, speed: 0})
    else resting = false
  }
  last = resting ? 0 : Math.max(last, time)
  paint()
  if (!resting) requestAnimationFrame(run)
}
function paint() {
  const start = Math.min(tail.at, head.at), end = Math.max(tail.at, head.at)
  for (const water of page.querySelectorAll('.current')) {
    const [left, top, width] = water.getAttribute('viewBox').split(' ').map(Number), scale = water.getBoundingClientRect().width / width
    if (scale) water.style.clipPath = `path('${outline(start, end, left, top, scale)}')`
  }
}

// The cut-out is measured in screen pixels, so it follows the width of the page.
new ResizeObserver(paint).observe(page)

/* Where the reader is */

let steering = 0          // a glide started by a key is still running until this time

// Viewport height of a headline, or undefined when no visible part of the map shows it.
function place(story) {
  for (const band of page.querySelectorAll('.band')) {
    if (!band.getClientRects().length) continue
    const [x, y, w, h] = band.querySelector('svg').getAttribute('viewBox').split(' ').map(Number)
    if (story.y < y + 40 || story.y > y + h - 40 || story.x < x || story.x > x + w) continue
    const box = band.getBoundingClientRect()
    return box.top + (story.y - y) * box.height / h
  }
}
const inView = y => y > innerHeight * .06 && y < innerHeight * .94

function draw() {
  stories.forEach((story, i) => {
    story.node.classList.toggle('now', i === now)
    for (const state of ['unread', 'starred', 'saved']) story.node.classList.toggle(state, story[state])
  })
  flow()
  const kept = [...stories.filter(s => s.starred || s.saved).map(s => s.title), ...marks().filter(m => m.dataset.part).map(m => '“' + clip(quote(m), 60) + '”')]
  $('.kept').hidden = !kept.length
  $('.unkept').hidden = kept.length > 0
  $('.kept').replaceChildren('You kept ', ...kept.slice(0, 5).flatMap((text, i, all) => {
    const em = document.createElement('em')
    em.textContent = text
    const last = i === all.length - 1 && kept.length <= 5
    return [i === 0 ? '' : last ? ' and ' : ', ', em]
  }), kept.length > 5 ? ` and ${kept.length - 5} more.` : '.')
}
const clip = (text, length) => text.length > length ? text.slice(0, length).trimEnd() + '…' : text

function goTo(index) {
  now = index
  steering = performance.now() + 900
  if (now === stories.length) {
    $('.lake').scrollIntoView({block: 'center', behavior: glide()})
    say('J', 'You’re all caught up')
  } else {
    stories[now].unread = false
    const y = place(stories[now])
    if (y < innerHeight * .2 || y > innerHeight * .8) scrollBy({top: y - innerHeight * .45, behavior: glide()})
    status(stories[now].title)
  }
  draw()
}
// J and K continue from the current headline. After scrolling away, they start from what is on screen.
function travel(step) {
  const shown = stories.map(place)
  const following = performance.now() < steering || now < stories.length && inView(shown[now])
  let next
  if (following) {
    next = now + step
    while (stories[next] && shown[next] === undefined) next += step
  } else if (step > 0) {
    next = shown.findIndex(y => y > innerHeight * .15)
    if (next < 0) next = stories.length
  } else next = shown.findLastIndex(y => y < innerHeight * .85)
  if (next >= 0 && next <= stories.length && !(next === stories.length && now === next)) goTo(next)
}
// S, L and M act on the current headline, or on the one nearest the middle of the screen.
// The water moves to that one too, unless the key was clicked on the board.
function target(follow) {
  const shown = stories.map(place)
  if (now < stories.length && (performance.now() < steering || inView(shown[now]))) return stories[now]
  const near = shown.map((y, i) => [Math.abs(y - innerHeight / 2), i]).filter(([d, i]) => inView(shown[i])).sort((a, b) => a[0] - b[0])[0]
  if (!near) return null
  if (!follow) return stories[near[1]]
  now = near[1]
  stories[now].unread = false
  return stories[now]
}

/* Keys */

const jobs = {
  r: 'Refresh every feed', t: 'Get the full article', u: 'Show or hide your accounts', p: 'Previous subscription',
  a: 'Mark everything read', s: 'Star a story', g: 'Tag a saved story', h: 'Highlight a sentence', j: 'Next story', k: 'Previous story', l: 'Save to Read Later',
  x: 'Open or close a folder', c: 'Clear the stories you’ve read', v: 'Open in your browser', b: 'Open in the browser, stay in Rill', n: 'Next subscription', m: 'Mark read or unread', '/': 'Search',
}
const status = text => { $('.hud [role=status]').textContent = text }
let hide = 0
function say(key, text, undo) {
  const hud = $('.hud')
  hud.querySelector('kbd').textContent = key.toUpperCase()
  hud.querySelector('kbd').hidden = !key
  status(text)
  hud.querySelector('button').hidden = !undo
  hud.classList.add('up')
  clearTimeout(hide)
  hide = setTimeout(() => hud.classList.remove('up'), undo ? 6000 : 2600)
}
function flip(key, follow, state, on, off) {
  const story = target(follow)
  if (!story) return say(key, jobs[key])
  story[state] = !story[state]
  draw()
  say(key, `${story[state] ? on : off} “${story.title}”`)
}
let undo = null
const actions = {
  j: () => travel(1),
  k: () => travel(-1),
  s: follow => flip('s', follow, 'starred', 'Starred', 'Took the star off'),
  l: follow => flip('l', follow, 'saved', 'Saved', 'Removed from Read Later:'),
  m: follow => flip('m', follow, 'unread', 'Marked unread:', 'Marked read:'),
  a() {
    const unread = stories.filter(s => s.unread)
    if (!unread.length) return say('a', 'Nothing left to mark')
    unread.forEach(s => s.unread = false)
    undo = () => { unread.forEach(s => s.unread = true); undo = null; draw(); say('a', 'Unread again') }
    draw()
    say('a', `Marked ${unread.length} ${unread.length === 1 ? 'story' : 'stories'} read`, true)
  },
  t() {
    const feed = $('.pane').classList.toggle('feed')
    $('[data-do=t] span').textContent = feed ? 'Get the full article' : 'Show the feed’s version'
    $('.pen').hidden = true
    arrange()
    say('t', feed ? 'The feed’s version' : 'The full article')
  },
  h() {
    if (selected().length) return highlight()
    say('h', $('.pane').classList.contains('feed') ? 'Press T for the full article first' : 'Select a sentence in the article first')
    const box = $('.pane').getBoundingClientRect()
    if (box.bottom < 80 || box.top > innerHeight - 80) $('.pane').scrollIntoView({block: 'center', behavior: glide()})
  },
  '?': () => $('.every-key').showModal(),
}
function press(key, onBoard) {
  if (jobs[key]) {
    for (const cap of page.querySelectorAll('.board button')) cap.setAttribute('aria-pressed', cap.dataset.key === key)
    $('.does').textContent = jobs[key]
  }
  if (actions[key]) actions[key](!onBoard)
  else if (jobs[key] && !onBoard) say(key, jobs[key])
}

;['qwertyuiop', 'asdfghjkl', 'zxcvbnm/'].forEach((row, r) => [...row].forEach((key, i) => {
  const cap = document.createElement(jobs[key] ? 'button' : 'span')
  cap.textContent = key.toUpperCase()
  if (!i && r) cap.className = 'r' + (r + 1)
  if (jobs[key]) {
    cap.dataset.key = key
    cap.setAttribute('aria-label', key.toUpperCase() + ', ' + jobs[key])
    // The board never moves the water or the page. J, K, T and H only explain themselves there.
    cap.onclick = () => 'jkth'.includes(key) ? explain(key) : press(key, true)
  } else cap.setAttribute('aria-hidden', true)
  $('.board').append(cap)
}))
function explain(key) {
  for (const cap of page.querySelectorAll('.board button')) cap.setAttribute('aria-pressed', cap.dataset.key === key)
  $('.does').textContent = jobs[key]
  status(jobs[key])
}
explain('j')
status('')

$('.hud button').onclick = () => undo?.()
for (const button of page.querySelectorAll('[data-do]')) {
  // Keep the text selection when the button is pressed.
  if (button.dataset.do === 'h') button.onpointerdown = event => event.preventDefault()
  button.onclick = () => press(button.dataset.do)
}
// Without this script, Get Rill leads to the downloads. So does opening it in a new tab.
for (const link of page.querySelectorAll('[data-install]')) link.onclick = event => {
  if (event.ctrlKey || event.metaKey || event.shiftKey) return
  event.preventDefault()
  $('.copied').textContent = ''
  $('.install').showModal()
}

for (const button of page.querySelectorAll('[data-copy]')) {
  button.hidden = !navigator.clipboard
  button.onclick = async () => {
    const text = $('#' + button.dataset.copy)
    const said = $('.copied')
    said.textContent = ''
    try {
      await navigator.clipboard.writeText(text.textContent)
      said.textContent = 'Copied.'
    } catch {
      getSelection().selectAllChildren(text)
      said.textContent = 'The browser did not allow copying. The commands are selected, so copy them yourself.'
    }
  }
}

document.addEventListener('keydown', event => {
  if (event.defaultPrevented || event.target.closest('input, textarea, select, [contenteditable]') || page.querySelector('dialog[open]')) return
  const key = event.key.toLowerCase()
  if (key === 'z' && (event.ctrlKey || event.metaKey) && !event.shiftKey && undo) { event.preventDefault(); return undo() }
  if (event.ctrlKey || event.metaKey || event.altKey || event.shiftKey && key !== '?') return
  const mark = event.target.closest('mark')
  if (mark && (key === 'enter' || key === ' ' || key === 'h' && !selected().length)) { event.preventDefault(); return edit(first(mark)) }
  if (!jobs[key] && !actions[key]) return
  event.preventDefault()
  if (event.repeat && !'jk'.includes(key)) return
  press(key)
})

// The same groups as in Rill 0.1.0 (src/app/qml/KeyMap.qml).
const shortcuts = [
  ['Navigation', [['← / →', 'Previous / next pane'], ['J / K or ↓ / ↑', 'Next / previous item'], ['N / P', 'Next / previous subscription'], ['Enter', 'Read the selected article'], ['X', 'Expand / collapse folder'], ['U', 'Show / hide Accounts'], ['Ctrl+\\', 'Collapse / expand the sidebar']]],
  ['Articles', [['Ctrl+1 / 2 / 3', 'Show Starred / Unread / All'], ['M', 'Toggle read'], ['S', 'Toggle starred'], ['A', 'Mark all read, after asking'], ['Ctrl+Z', 'Undo last mark all read'], ['C', 'Clear read items'], ['R', 'Refresh all'], ['/ or Ctrl+F', 'Search'], ['Ctrl+E', 'Exact words while searching']]],
  ['Reading', [['Space', 'Page down, then next unread'], ['Shift+Space', 'Page up'], ['T', 'Reader View'], ['Shift+B', 'Bionic Reading'], ['V', 'Open in browser'], ['B', 'Open in browser in the background'], ['Shift+C', 'Copy link']]],
  ['Web page', [['→', 'Open the article’s web page from the list'], ['↓ / ↑', 'Scroll the page'], ['Space', 'Page down, staying on the article'], ['J / K', 'Next / previous article’s page'], ['T', 'Close it and show Reader View'], ['← or Esc', 'Close it']]],
  ['Read Later', [['L', 'Save to Read Later'], ['Ctrl+L', 'Save a URL'], ['G', 'Edit tags'], ['H', 'Highlight, or edit a note'], ['Shift+H', 'List an article’s highlights'], ['Delete', 'Delete the open saved article']]],
  ['General', [['Ctrl+N', 'Add subscription'], ['Ctrl+Shift+N', 'Create local folder'], ['Ctrl+M', 'Reorder a local feed or folder'], ['F2', 'Edit a feed or folder, or rename a tag'], ['Delete', 'Remove a feed, folder or tag'], ['Shift+F10 or Menu', 'Context menu'], ['Ctrl+,', 'Settings'], ['?', 'Keyboard shortcuts'], ['Esc', 'Close / back']]],
  ['Settings and dialogs', [['Tab / Shift+Tab', 'Next / previous control'], ['Ctrl+PgUp / PgDown', 'Previous / next section'], ['PgUp / PgDown', 'Scroll a page'], ['Home / End', 'Go to the top / bottom']]],
]
// Rill shows Mac key names on a Mac, and so does this page.
if (/^(Mac|iP)/.test(navigator.platform)) {
  for (const group of shortcuts) for (const row of group[1]) row[0] = row[0].replace('Ctrl+M', 'Ctrl+Shift+M').replaceAll('Ctrl+Shift+', '⇧⌘').replaceAll('Ctrl+', '⌘').replaceAll('Shift+', '⇧')
  for (const key of page.querySelectorAll('[data-mac]')) key.textContent = key.dataset.mac
  $('.install h2').after($('[data-system=mac]'))
}
if (navigator.platform.startsWith('Win')) $('.install h2').after($('[data-system=windows]'))
$('.groups').innerHTML = shortcuts.map(([name, keys]) => `<section><h3>${name}</h3><dl>${keys.map(([key, job]) => `<div><dt>${key}</dt><dd>${job}</dd></div>`).join('')}</dl></section>`).join('')

/* Highlights */

const story = $('.pane .story')
const pen = $('.pen')
const notes = new Map()   // first mark of a highlight: its note
const marks = () => [...story.querySelectorAll('mark')].filter(m => notes.has(m))
const parts = mark => mark.dataset.part ? [...story.querySelectorAll(`[data-part="${mark.dataset.part}"]`)] : [mark]
const first = mark => parts(mark)[0]
const quote = mark => parts(mark).map(m => m.textContent).join(' ').replace(/\s+/g, ' ')

function arrange() {
  const top = story.getBoundingClientRect().top
  let floor = 0
  for (const mark of marks()) {
    const y = Math.max(floor, mark.getBoundingClientRect().top - top)
    notes.get(mark).style.top = y + 'px'
    if (notes.get(mark).textContent || notes.get(mark).firstChild) floor = y + notes.get(mark).offsetHeight + 12
  }
}
function register(mark, text) {
  mark.tabIndex = 0
  mark.setAttribute('role', 'button')
  mark.title = 'Edit the note'
  const note = document.createElement('div')
  note.className = 'note full'
  note.textContent = text
  note.addEventListener('focusout', event => { if (!note.contains(event.relatedTarget)) note.leave() })
  mark.closest('p').after(note)
  notes.set(mark, note)
}
function erase(mark) {
  notes.get(mark).remove()
  notes.delete(mark)
  for (const m of parts(mark)) { const parent = m.parentNode; m.replaceWith(...m.childNodes); parent.normalize() }
}
function edit(mark) {
  const note = notes.get(mark)
  if (note.querySelector('textarea')) return
  const text = note.textContent
  const box = document.createElement('textarea')
  box.value = text
  box.maxLength = 80
  box.placeholder = 'Add a note'
  box.setAttribute('aria-label', 'Note')
  const remove = document.createElement('button')
  remove.textContent = 'Remove highlight'
  remove.className = 'text-link'
  remove.onpointerdown = event => event.preventDefault()   // before the blur below closes the editor
  remove.onclick = () => { erase(mark); arrange(); draw(); $('[data-do=h]').focus({preventScroll: true}) }
  note.replaceChildren(box, remove)
  let open = true
  const close = value => { if (!open) return; open = false; note.textContent = value.trim(); arrange(); draw() }
  note.leave = () => close(box.value)
  box.onkeydown = event => {
    if (event.key !== 'Escape' && (event.key !== 'Enter' || event.isComposing)) return
    event.preventDefault()
    close(event.key === 'Enter' ? box.value : text)
    mark.focus({preventScroll: true})
  }
  arrange()
  box.focus({preventScroll: true})
  if (box.getBoundingClientRect().bottom > innerHeight - 20 || box.getBoundingClientRect().top < 0) box.scrollIntoView({block: 'center', behavior: glide()})
}
// Selected article text that has no highlight yet.
function selected() {
  const selection = getSelection()
  if (!selection.rangeCount || selection.isCollapsed) return []
  const range = selection.getRangeAt(0)
  const walker = document.createTreeWalker(story, NodeFilter.SHOW_TEXT)
  const found = []
  while (walker.nextNode()) {
    const node = walker.currentNode
    if (!range.intersectsNode(node) || !node.parentElement.matches('p.full') || $('.pane').classList.contains('feed')) continue
    const from = node === range.startContainer ? range.startOffset : 0
    const to = node === range.endContainer ? range.endOffset : node.length
    if (node.data.slice(from, to).trim()) found.push([node, from, to])
  }
  return found
}
let count = 0
function highlight() {
  const part = 'mine' + count++
  const fresh = selected().map(([node, from, to]) => {
    const mark = document.createElement('mark')
    mark.dataset.part = part
    const text = node.splitText(from)
    text.splitText(to - from)
    text.replaceWith(mark)
    mark.append(text)
    return mark
  })
  getSelection().removeAllRanges()
  pen.hidden = true
  register(fresh[0], '')
  draw()
  edit(fresh[0])
  say('h', 'Highlighted. Add a note, or press Enter')
}
register(story.querySelector('mark'), story.querySelector('mark').dataset.note)
story.onclick = event => {
  const mark = event.target.closest('mark')
  if (mark && getSelection().isCollapsed) edit(first(mark))
}
document.addEventListener('selectionchange', () => {
  if (!selected().length) return pen.hidden = true
  const box = getSelection().getRangeAt(0).getBoundingClientRect()
  pen.hidden = false
  pen.style.left = Math.max(8, Math.min(innerWidth - pen.offsetWidth - 8, box.left + box.width / 2 - pen.offsetWidth / 2)) + 'px'
  pen.style.top = Math.min(box.bottom, story.getBoundingClientRect().bottom) - page.getBoundingClientRect().top + 10 + 'px'
})
pen.onpointerdown = event => event.preventDefault()
pen.onclick = () => press('h')
new ResizeObserver(arrange).observe(story)

/* Themes. Flexoki Light stands for the page's own light map colors. */

const themes = {   // title, ground, ink, paper, channels, accent
  'flexoki-light': ["Flexoki Light", "#FFFCF0", "#100F0F", "#ffffff", ["#D14D41", "#D0A215", "#879A39", "#CE5D97", "#205EA6", "#d0772b", "#3AA99F"], "#205EA6"],
  'jade-horse': ["Jade Horse", "#142620", "#f0faf4", "#203b31", ["#d88d91", "#c5cc91", "#8bcbb1", "#b7a1c8", "#96b7d0", "#d2ab8d", "#86c7c5"], "#8bcbb1"],
  'tokyo-night': ["Tokyo Night", "#1a1b26", "#c0caf5", "#24283b", ["#f7768e", "#e0af68", "#9ece6a", "#ad8ee6", "#7aa2f7", "#eb927b", "#449dab"], "#7aa2f7"],
  'nord': ["Nord", "#2e3440", "#d8dee9", "#3b4252", ["#bf616a", "#ebcb8b", "#a3be8c", "#b48ead", "#81a1c1", "#d5967a", "#88c0d0"], "#81a1c1"],
  'ristretto': ["Ristretto", "#2c2525", "#e6d9db", "#3d2f2a", ["#fd6883", "#f9cc6c", "#adda78", "#a8a9eb", "#f38d70", "#fb9a77", "#85dacc"], "#f38d70"],
  'catppuccin': ["Catppuccin", "#1e1e2e", "#cdd6f4", "#313244", ["#f38ba8", "#f9e2af", "#a6e3a1", "#f5c2e7", "#89b4fa", "#f6b6ab", "#94e2d5"], "#89b4fa"],
  'everforest': ["Everforest", "#2d353b", "#d3c6aa", "#343f44", ["#e67e80", "#dbbc7f", "#a7c080", "#d699b6", "#7fbbb3", "#e09d7f", "#83c092"], "#7fbbb3"],
  'afterglow': ["Afterglow", "#05182e", "#f6dcac", "#0a2540", ["#f85525", "#e97b3c", "#028391", "#3f8f8a", "#3f8f8a", "#faa968", "#8cbfb8"], "#faa968"],
  'gruvbox': ["Gruvbox", "#282828", "#d4be98", "#3c3836", ["#ea6962", "#d8a657", "#a9b665", "#d3869b", "#7daea3", "#e1875c", "#89b482"], "#7daea3"],
  'rose-pine': ["Rosé Pine", "#faf4ed", "#575279", "#ffffff", ["#b4637a", "#ea9d34", "#286983", "#907aa9", "#56949f", "#cf8057", "#d7827e"], "#56949f"],
}
const file = (view, name) => `screens/${view}-${name}.webp`
function show(name) {
  for (const shot of page.querySelectorAll('.shot')) shot.querySelector('a').href = file(shot.dataset.wide, name)
  for (const button of page.querySelectorAll('[data-theme]')) button.setAttribute('aria-pressed', button.dataset.theme === name)
}
function wear(name) {
  const [, ground, ink, paper, colors] = themes[name]
  const own = name === 'flexoki-light'
  const dark = parseInt(ground.slice(1, 3), 16) < 128
  const values = {ground, ink, paper, on: ground, edge: ground, ...Object.fromEntries(colors.map((c, i) => ['c' + i, c]))}
  // On dark paper a pale tint would hide light text, so the marker goes solid with dark letters.
  if (dark) Object.assign(values, {mark: 'var(--c1)', 'mark-ink': ground})
  page.removeAttribute('style')
  if (!own) for (const [key, value] of Object.entries(values)) page.style.setProperty('--' + key, value)
  page.dataset.picked = name
  document.documentElement.style.background = own ? '#e4ebdd' : ground
  document.documentElement.style.colorScheme = dark ? 'dark' : 'light'
  for (const shot of page.querySelectorAll('.shot')) {
    // The picked theme stays when the system goes light or dark.
    for (const source of shot.querySelectorAll('source[media*=dark]')) source.remove()
    shot.querySelector('source').srcset = file(shot.dataset.narrow, name)
    shot.querySelector('img').src = file(shot.dataset.wide, name)
  }
  show(name)
}
for (const [name, [title, ground, , , , accent]] of Object.entries(themes)) {
  const button = document.createElement('button')
  button.dataset.theme = name
  button.title = title
  button.setAttribute('aria-label', title)
  button.style.cssText = `--one:${ground};--two:${accent}`
  button.onclick = () => { wear(name); say('', title) }
  $('.wears div').append(button)
}
// Until a theme is picked, the page follows the system. The colors for that are in the stylesheet, the screenshots in
// index.html.
const night = matchMedia('(prefers-color-scheme: dark)')
const follow = () => { if (!page.dataset.picked) show(night.matches ? 'jade-horse' : 'flexoki-light') }
night.addEventListener('change', follow)
follow()
stories[0].unread = false
flow(true)
draw()
