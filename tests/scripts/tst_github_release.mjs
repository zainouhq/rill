// Rehearses scripts/github-release.mjs against a server that stands in for Forgejo and GitHub.
import assert from 'node:assert/strict'
import { spawn } from 'node:child_process'
import { createHash, generateKeyPairSync, sign } from 'node:crypto'
import { mkdtempSync, rmSync, writeFileSync } from 'node:fs'
import { createServer } from 'node:http'
import { tmpdir } from 'node:os'
import { join } from 'node:path'
import { after, beforeEach, test } from 'node:test'

const script = new URL('../../scripts/github-release.mjs', import.meta.url).pathname
const work = mkdtempSync(join(tmpdir(), 'rill-github-test-'))
const { publicKey, privateKey } = generateKeyPairSync('ed25519')
writeFileSync(join(work, 'public.pem'), publicKey.export({ type: 'spki', format: 'pem' }))
const sha256 = data => createHash('sha256').update(data).digest('hex')

const people = ['LICENSE-Qt-LGPL-3.txt', 'Rill-1.2.3-macos-arm64.dmg', 'Rill-1.2.3-macos-x86_64.dmg', 'Rill-1.2.3-windows-x64.exe',
  'Rill-1.2.3-x86_64.AppImage', 'SHA256SUMS', 'SHA256SUMS.sig']
const machines = ['Rill-1.2.3-x86_64-from-1.2.2.patch', 'rill.db', 'rill.db.sig', 'rill-package-key.asc', 'rill-reader-1.2.3.r9.gabc1234-1-x86_64.pkg.tar.zst']

let forgejo, github, broken, log
beforeEach(() => {
  const files = new Map([...people.filter(name => !name.startsWith('SHA256')), ...machines].map(name => [name, Buffer.from(`${name}\n`.repeat(50000))]))
  files.set('SHA256SUMS', Buffer.from([...files].map(([name, data]) => `${sha256(data)}  ${name}\n`).join('')))
  files.set('SHA256SUMS.sig', sign(null, files.get('SHA256SUMS'), privateKey))
  forgejo = { files, release: { tag_name: 'v1.2.3', name: 'Rill 1.2.3', body: '- **New.** “Notes”', draft: false, prerelease: false } }
  github = { tags: ['v1.2.3'], releases: [], next: 1 }
  broken = () => 0          // the status to fail a request with
  log = []
})

const server = createServer(async (request, response) => {
  const chunks = []
  for await (const chunk of request) chunks.push(chunk)
  const body = Buffer.concat(chunks), url = new URL(request.url, base), line = `${request.method} ${url.pathname}`
  const answer = (status, data) => { response.writeHead(status); response.end(data instanceof Buffer ? data : JSON.stringify(data ?? '')) }
  log.push(line + url.search)
  const secret = request.headers.authorization
  if (url.pathname.startsWith('/github') !== (secret === 'Bearer sesame')) return answer(401, `unexpected authorization for ${line}`)
  const status = broken(line, url)     // 'late': only after doing it
  if (status && status !== 'late') return answer(status, 'broken')
  let match
  if (line === 'GET /forgejo/releases/tags/v1.2.3')
    return answer(200, { ...forgejo.release, assets: [...forgejo.files.keys()].map(name => ({ name, browser_download_url: `${base}/files/${name}` })) })
  if ((match = line.match(/^GET \/files\/(.+)$/))) return forgejo.files.has(match[1]) ? answer(200, forgejo.files.get(match[1])) : answer(404)
  if ((match = line.match(/^GET \/github\/git\/ref\/tags\/(.+)$/))) return answer(github.tags.includes(match[1]) ? 200 : 404)
  if (line === 'GET /github/releases') return answer(200, github.releases)
  if (line === 'POST /github/releases') {
    const release = { ...JSON.parse(body), id: github.next++, assets: [], html_url: 'https://github.example/v1.2.3' }
    github.releases.push(release)
    return answer(201, release)
  }
  if ((match = line.match(/^POST \/github\/releases\/(\d+)\/assets$/))) {
    const release = github.releases.find(release => release.id === Number(match[1])), name = url.searchParams.get('name')
    if (release.assets.some(asset => asset.name === name)) return answer(422, 'already_exists')
    // A broken upload leaves its name behind.
    release.assets.push({ id: github.next++, name, ...(status ? { state: 'starter', digest: null } : { state: 'uploaded', digest: `sha256:${sha256(body)}` }) })
    return answer(status ? 502 : 201)
  }
  if ((match = line.match(/^DELETE \/github\/releases\/assets\/(\d+)$/))) {
    for (const release of github.releases) release.assets = release.assets.filter(asset => asset.id !== Number(match[1]))
    response.writeHead(204)
    return response.end()
  }
  if ((match = line.match(/^(GET|PATCH) \/github\/releases\/(\d+)$/))) {
    const release = github.releases.find(release => release.id === Number(match[2]))
    if (match[1] === 'PATCH') Object.assign(release, JSON.parse(body))
    return status ? answer(502, 'done, but the answer got lost') : answer(200, release)
  }
  answer(404, `no ${line}`)
})
await new Promise(resolve => server.listen(0, '127.0.0.1', resolve))
const base = `http://127.0.0.1:${server.address().port}`
after(() => { server.close(); rmSync(work, { recursive: true }) })

function run(args = ['v1.2.3'], env = {}) {
  return new Promise(resolve => {
    const child = spawn(process.execPath, [script, ...args], { env: { ...process.env, RILL_FORGEJO_API: `${base}/forgejo`, RILL_GITHUB_API: `${base}/github`,
      RILL_GITHUB_UPLOADS: `${base}/github`, RILL_UPDATE_KEY_FILE: join(work, 'public.pem'), RILL_RETRY_MS: '1', GITHUB_TOKEN: 'sesame', TMPDIR: work, ...env } })
    let output = ''
    child.stdout.on('data', data => { output += data })
    child.stderr.on('data', data => { output += data })
    child.on('close', status => resolve({ status, output }))
  })
}
async function refuses(message, ...how) {
  const { status, output } = await run(...how)
  assert.equal(status, 1, output)
  assert.match(output, message)
  assert.doesNotMatch(output, /sesame/)
  assert.ok(github.releases.every(release => release.draft), 'nothing became public')
}
function complete() {
  assert.equal(github.releases.length, 1)
  const [release] = github.releases
  assert.equal(release.draft, false)
  assert.equal(release.make_latest, 'legacy')
  assert.deepEqual([release.tag_name, release.name, release.body], ['v1.2.3', 'Rill 1.2.3', '- **New.** “Notes”'])
  assert.deepEqual(release.assets.map(asset => asset.name).sort(), people)
  for (const asset of release.assets) assert.equal(asset.digest, `sha256:${sha256(forgejo.files.get(asset.name))}`)
}

test('offers the files for people, and only checks them the next time', async () => {
  const first = await run()
  assert.equal(first.status, 0, first.output)
  complete()
  assert.equal(log.at(-1), 'PATCH /github/releases/1')
  log = []
  const second = await run()
  assert.equal(second.status, 0, second.output)
  assert.match(second.output, /already has these 7 files/)
  assert.ok(log.every(line => line.startsWith('GET ')), log.join('\n'))
})
test('goes on after a broken upload', async () => {
  broken = (line, url) => /POST .*assets/.test(line) && url.searchParams.get('name').endsWith('.exe') ? 'late' : 0
  await refuses(/uploading Rill-1\.2\.3-windows-x64\.exe: 502/)
  const uploaded = github.releases[0].assets.filter(asset => asset.state === 'uploaded').length
  assert.ok(uploaded > 0)
  broken = () => 0
  log = []
  const { status, output } = await run()
  assert.equal(status, 0, output)
  complete()
  assert.equal(log.filter(line => line.startsWith('POST ')).length, people.length - uploaded)
})
test('asks again when a server is down for a moment', async () => {
  let down = 2
  broken = line => line === 'GET /github/releases' && down-- > 0 ? 503 : 0
  const { status, output } = await run()
  assert.equal(status, 0, output)
  complete()
})
test('publishes once when the answer gets lost', async () => {
  let lost = 1
  broken = line => line.startsWith('PATCH ') && lost-- > 0 ? 'late' : 0
  const { status, output } = await run()
  assert.equal(status, 0, output)
  complete()
})
test('does not publish a draft that someone changed meanwhile', async () => {
  broken = line => {
    if (line === 'GET /github/releases/1') github.releases[0].assets.shift()
    return 0
  }
  await refuses(/differs\. Wrong: none\. Missing: SHA256SUMS$/m)
})
test('corrects the notes of a release from when there was a universal DMG', async () => {
  const name = 'Rill-1.2.3-macos-universal.dmg', data = Buffer.from('both')
  forgejo.files.set(name, data)
  forgejo.files.set('SHA256SUMS', Buffer.concat([forgejo.files.get('SHA256SUMS'), Buffer.from(`${sha256(data)}  ${name}\n`)]))
  forgejo.files.set('SHA256SUMS.sig', sign(null, forgejo.files.get('SHA256SUMS'), privateKey))
  assert.equal((await run()).status, 0)
  assert.ok(github.releases[0].assets.some(asset => asset.name === name))
  forgejo.release.body = '- **Corrected.**'
  const { status, output } = await run()
  assert.equal(status, 0, output)
  assert.equal(github.releases[0].body, '- **Corrected.**')
})
test('needs every installer but the one for Windows', async () => {
  const without = name => {
    forgejo.files.delete(name)
    forgejo.files.set('SHA256SUMS', Buffer.from(forgejo.files.get('SHA256SUMS').toString().split('\n').filter(line => !line.endsWith(name)).join('\n')))
    forgejo.files.set('SHA256SUMS.sig', sign(null, forgejo.files.get('SHA256SUMS'), privateKey))
  }
  without('Rill-1.2.3-windows-x64.exe')
  const { status, output } = await run()
  assert.equal(status, 0, output)
  assert.match(output, /public with 6 files/)
  github.releases = []
  without('Rill-1.2.3-macos-x86_64.dmg')
  await refuses(/SHA256SUMS lacks Rill-1\.2\.3-macos-x86_64\.dmg/)
})
test('refuses files that the key did not sign', async () => {
  forgejo.files.set('Rill-1.2.3-windows-x64.exe', Buffer.from('other'))
  await refuses(/windows-x64\.exe does not match its checksum/)
  forgejo.files.set('SHA256SUMS', Buffer.concat([forgejo.files.get('SHA256SUMS'), Buffer.from('\n')]))
  github.releases = []
  await refuses(/signature of SHA256SUMS is not valid/)
  assert.equal(github.releases.length, 0)
})
test('needs a public release, its tag on GitHub, a token and a version', async () => {
  github.tags = []
  await refuses(/v1\.2\.3 on GitHub: 404/)
  forgejo.release.draft = true
  await refuses(/not a public, stable release/)
  await refuses(/GITHUB_TOKEN is empty/, ['v1.2.3'], { GITHUB_TOKEN: '' })
  await refuses(/usage/, ['1.2.3'])
  assert.equal(github.releases.length, 0)
})
test('links to the project on GitHub, also in a release that is already public', async () => {
  const link = 'https://git.zainou.com/peter/rill/src/tag/v1.2.3/README.md#arch'
  // GitHub has the release's tag and master only.
  const other = '[Branch](https://git.zainou.com/peter/rill/src/branch/release/1.2.3/README.md). [Site](https://rill.zainou.com/)'
  forgejo.release.body = `[Add it](${link}). [Guide](https://git.zainou.com/peter/rill/src/branch/master/docs/a.md). ${other}`
  assert.equal((await run()).status, 0)
  const [release] = github.releases
  const right = `[Add it](https://github.com/zainouhq/rill/blob/v1.2.3/README.md#arch). [Guide](https://github.com/zainouhq/rill/blob/master/docs/a.md). ${other}`
  assert.equal(release.body, right)
  Object.assign(release, { name: 'Edited on GitHub', body: forgejo.release.body })
  const before = structuredClone(release)
  log = []
  const { status, output } = await run()
  assert.equal(status, 0, output)
  assert.match(output, /has new notes/)
  assert.deepEqual(release, { ...before, name: 'Rill 1.2.3', body: right })
  assert.deepEqual(log.filter(line => !line.startsWith('GET ')), ['PATCH /github/releases/1'])
})
test('leaves a public release with other files alone', async () => {
  assert.equal((await run()).status, 0)
  github.releases[0].assets.pop()
  github.releases[0].assets[0].digest = 'sha256:0'
  forgejo.release.body = 'Other notes'
  log = []
  const { status, output } = await run()
  assert.equal(status, 1)
  assert.match(output, /differs\. Wrong: \S+\. Missing: \S+/)
  assert.ok(log.every(line => line.startsWith('GET ')), log.join('\n'))
})
