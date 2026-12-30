// node check.mjs        checks that the page has all its files and that its downloads exist
// node check.mjs URL    checks that URL serves exactly these files
import { readdirSync, readFileSync } from 'node:fs'
import { setTimeout as wait } from 'node:timers/promises'

const live = process.argv[2]
const read = file => readFileSync(new URL('public/' + file, import.meta.url))
const files = readdirSync(new URL('public', import.meta.url), { recursive: true, withFileTypes: true })
  .filter(entry => entry.isFile())
  .map(entry => (entry.parentPath + '/' + entry.name).split('/public/').pop())
const html = read('index.html').toString()
const fetchFrom = (path, options) => fetch(new URL(path, live), { signal: AbortSignal.timeout(20_000), ...options })

async function checkFiles() {
  const own = 'https://rill.zainou.com/'
  const needed = new Set(['font-licenses.txt'])
  for (const text of [html, read('404.html').toString(), read('site.css').toString()])
    for (const [, path] of text.matchAll(/(?:(?:src|srcset|href|content)="|url\()\/?((?:https:|\w)[^")#]*\.\w+)["#)]/g))
      if (path.startsWith(own)) needed.add(path.slice(own.length))
      else if (!path.includes(':')) needed.add(path)
  // page.js puts these together from a view and the name of a theme.
  const themes = [...read('page.js').toString().matchAll(/^  '([a-z-]+)': \["/gm)].map(match => match[1])
  if (!themes.length) return ['no themes found in page.js']
  for (const theme of themes) for (const view of 'tsrq') needed.add(`screens/${view}-${theme}.webp`)
  const missing = [...needed].filter(file => !files.includes(file)).map(file => `${file} is missing`)

  // The commands for Arch are the ones in the README, which the packaging tests run.
  const commands = readFileSync(new URL('../README.md', import.meta.url), 'utf8').match(/### Omarchy and Arch Linux\n.*?```bash\n(.*?)\n```/s)?.[1]
  const shown = html.match(/<pre[^>]* id="arch"[^>]*><code>(.*?)<\/code>/s)?.[1].replaceAll('&amp;', '&').replaceAll('&lt;', '<').replaceAll('&gt;', '>')
  if (!commands || shown !== commands) missing.push('the commands for Arch differ from the README')

  // Also the addresses in those commands, and what pacman reads first from there: until a release has the complete
  // package repository, this page must not go live.
  const downloads = new Set([...html.matchAll(/https:\/\/downloads\.zainou\.com\/[\w.\/+-]+/g)].map(match => match[0]))
  for (const file of ['rill.db', 'rill.db.sig']) downloads.add('https://downloads.zainou.com/rill/latest/' + file)
  const broken = await Promise.all([...downloads].map(async url => {
    const response = await fetchFrom(url, { method: 'HEAD' })
    return response.ok ? undefined : `${url} returned ${response.status}`
  }))
  return [...missing, ...broken.filter(Boolean)]
}

async function checkLive() {
  const problems = await Promise.all(files.map(async file => {
    const response = await fetchFrom(file === 'index.html' ? '/' : file)
    if (!response.ok) return `${file} returned ${response.status}`
    return Buffer.from(await response.arrayBuffer()).equals(read(file)) ? undefined : `${file} differs`
  }))
  const unknown = await fetchFrom('no-such-page')
  if (unknown.status !== 404) problems.push(`no-such-page returned ${unknown.status} instead of 404`)
  if (!Buffer.from(await unknown.arrayBuffer()).equals(read('404.html'))) problems.push('no-such-page does not show 404.html')
  return problems.filter(Boolean)
}

let problems
// A new version takes a moment to reach every Cloudflare location, and a new domain longer.
for (let attempt = 1; attempt <= (live ? 20 : 1); attempt++) {
  if (attempt > 1) await wait(6000)
  problems = await (live ? checkLive() : checkFiles()).catch(error => [String(error.cause ?? error)])
  if (!problems.length) break
}
for (const problem of problems) console.error(`::error::${problem}`)
if (problems.length) process.exit(1)
console.log(live ? `${live} serves these ${files.length} files` : `The page is complete (${files.length} files)`)
