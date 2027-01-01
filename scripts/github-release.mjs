#!/usr/bin/env node
// Offers a release published on Forgejo on GitHub too: GITHUB_TOKEN=… node scripts/github-release.mjs v1.2.3
// The tag has to be on GitHub already, see scripts/mirror.sh. The files must have the checksums that
// data/update-key.pem signed. The release stays a draft until GitHub has all of them, so after a failure run it again.
// A release that is already public keeps its files, which are only checked, and gets the notes if they changed.
import { createHash, verify } from 'node:crypto'
import { readFileSync } from 'node:fs'
import { setTimeout as wait } from 'node:timers/promises'

// The test puts a server of its own here.
const forgejo = process.env.RILL_FORGEJO_API ?? 'https://git.zainou.com/api/v1/repos/peter/rill'
const github = process.env.RILL_GITHUB_API ?? 'https://api.github.com/repos/zainouhq/rill'
const uploads = process.env.RILL_GITHUB_UPLOADS ?? 'https://uploads.github.com/repos/zainouhq/rill'
const publicKey = readFileSync(process.env.RILL_UPDATE_KEY_FILE ?? new URL('../data/update-key.pem', import.meta.url))
const retryDelay = Number(process.env.RILL_RETRY_MS ?? 5000)

function fail(message) { throw new Error(message) }
const hash = data => createHash('sha256').update(data).digest('hex')

// Asks again when the server or the connection fails, not when the answer is no.
async function request(what, url, options = {}, tries = 4) {
  for (let left = tries - 1; ; left--) {
    let problem
    try {
      const response = await fetch(url, options)
      if (response.ok) return response
      problem = `${response.status} ${(await response.text()).slice(0, 300)}`
      if (response.status < 500) left = 0
    } catch (error) { problem = String(error.cause ?? error) }
    if (left <= 0) fail(`${what}: ${problem}`)
    await wait(retryDelay)
  }
}

const token = process.env.GITHUB_TOKEN
const headers = { Authorization: `Bearer ${token}`, Accept: 'application/vnd.github+json', 'X-GitHub-Api-Version': '2022-11-28', 'User-Agent': 'rill-release' }
const json = (method, body) => ({ method, headers, body: JSON.stringify(body) })

async function publish(tag) {
  const version = tag.slice(1).replaceAll('.', '\\.')
  // What people download themselves. The patches and the repository for Arch are read from downloads.zainou.com.
  // Up to 0.1.9 a release also had a universal DMG, and running this again corrects their notes.
  const offered = new RegExp(`^(Rill-${version}-(x86_64\\.AppImage|macos-(arm64|x86_64|universal)\\.dmg|windows-x64\\.exe)|LICENSE-[\\w-]+\\.txt|SHA256SUMS(\\.sig)?)$`)

  const source = await (await request(`${tag} on Forgejo`, `${forgejo}/releases/tags/${tag}`)).json()
  if (source.tag_name !== tag || source.draft || source.prerelease) fail(`${tag} is not a public, stable release on Forgejo`)
  const urls = new Map(source.assets.map(asset => [asset.name, asset.browser_download_url]))
  const download = async name => Buffer.from(await (await request(name, urls.get(name) ?? fail(`the release on Forgejo lacks ${name}`))).arrayBuffer())
  const sums = await download('SHA256SUMS')
  const signature = await download('SHA256SUMS.sig')
  if (!verify(null, sums, publicKey, signature)) fail('the signature of SHA256SUMS is not valid')

  const files = new Map([['SHA256SUMS', hash(sums)], ['SHA256SUMS.sig', hash(signature)]])    // name to checksum
  for (const line of sums.toString().trimEnd().split('\n')) {
    const [, sha256, name] = line.match(/^([0-9a-f]{64}) [ *](\S+)$/) ?? fail(`SHA256SUMS has the line ${line}`)
    if (offered.test(name)) files.set(name, sha256)
  }
  // scripts/assemble-release.sh allows a release without Windows.
  for (const needed of ['x86_64.AppImage', 'macos-arm64.dmg', 'macos-x86_64.dmg'])
    if (!files.has(`Rill-${tag.slice(1)}-${needed}`)) fail(`SHA256SUMS lacks Rill-${tag.slice(1)}-${needed}`)

  // Without its tag, GitHub would make one at the newest commit.
  await request(`${tag} on GitHub`, `${github}/git/ref/tags/${tag}`, { headers })
  // Only the list has drafts.
  const existing = (await (await request('the releases on GitHub', `${github}/releases?per_page=100`, { headers })).json())
    .filter(release => release.tag_name === tag)
  const same = asset => asset.state === 'uploaded' && asset.digest === `sha256:${files.get(asset.name)}`
  const check = release => {
    const wrong = release.assets.filter(asset => !same(asset)).map(asset => asset.name)
    const missing = [...files.keys()].filter(name => !release.assets.some(asset => asset.name === name))
    if (wrong.length || missing.length) fail(`${tag} on GitHub differs. Wrong: ${wrong.join(', ') || 'none'}. Missing: ${missing.join(', ') || 'none'}`)
  }
  if (existing.length > 1) fail(`GitHub has ${existing.length} releases of ${tag}. Delete the drafts`)
  let release = existing[0]
  // The notes link to files of the project on Forgejo. GitHub has the same ones for this tag and master.
  const body = source.body.replaceAll(`https://git.zainou.com/peter/rill/src/tag/${tag}/`, `https://github.com/zainouhq/rill/blob/${tag}/`)
    .replaceAll('https://git.zainou.com/peter/rill/src/branch/master/', 'https://github.com/zainouhq/rill/blob/master/')
  const text = { name: source.name, body }
  if (release && !release.draft) {
    check(release)
    if (release.name === text.name && release.body === text.body) return `${release.html_url} already has these ${files.size} files`
    await request('the notes', `${github}/releases/${release.id}`, json('PATCH', text))
    return `${release.html_url} has new notes`
  }

  // Not asked again: the first try may have made one.
  release ??= await (await request('a new draft', `${github}/releases`, json('POST', { tag_name: tag, draft: true, ...text }), 1)).json()
  // What an earlier run left unfinished keeps its name taken.
  for (const asset of release.assets.filter(asset => !same(asset)))
    await request(`deleting ${asset.name}`, `${github}/releases/assets/${asset.id}`, { method: 'DELETE', headers })
  const there = new Set(release.assets.filter(same).map(asset => asset.name))
  for (const [name, sha256] of files) {
    if (there.has(name)) continue
    const data = await download(name)
    if (hash(data) !== sha256) fail(`${name} does not match its checksum`)
    console.log(`Uploading ${name}`)
    // Not asked again either: a broken upload keeps the name. The next run deletes it.
    await request(`uploading ${name}`, `${uploads}/releases/${release.id}/assets?name=${encodeURIComponent(name)}`,
      { method: 'POST', headers: { ...headers, 'Content-Type': 'application/octet-stream' }, body: data }, 1)
  }
  release = await (await request('the draft', `${github}/releases/${release.id}`, { headers })).json()
  if (release.tag_name !== tag || !release.draft) fail(`the draft of ${tag} changed meanwhile`)
  check(release)
  // GitHub calls the highest version the latest, also when an older one is published later.
  release = await (await request('publishing', `${github}/releases/${release.id}`, json('PATCH', { draft: false, make_latest: 'legacy', ...text }))).json()
  return `${release.html_url} is public with ${files.size} files`
}

const tag = process.argv[2] ?? ''
try {
  if (process.argv.length !== 3 || !/^v\d+\.\d+\.\d+$/.test(tag)) fail('usage: node scripts/github-release.mjs v1.2.3')
  if (!token) fail('GITHUB_TOKEN is empty. Set the secret RILL_GITHUB_RELEASE_TOKEN, see docs/releasing.md')
  console.log(await publish(tag))
} catch (error) {
  console.error(`github-release: ${error.message}`)
  process.exitCode = 1
}
