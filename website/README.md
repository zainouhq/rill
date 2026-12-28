# rill.zainou.com

A static page without a build step: `public/` is what visitors get. `public/map.js` draws the river and
`public/page.js` runs the keyboard, the highlights and the themes. To work on it with Node.js 26 and pnpm 12, run

```sh
cd website
pnpm install --frozen-lockfile
pnpm dev      # serve the page
pnpm check    # check that no file is missing and that the downloads exist
```

**Merging a change to `master` makes it public.** Merge text about a new feature only once the release that contains
it is out. The [website workflow](../.forgejo/workflows/website.yml) checks the page, deploys it to the `rill` Worker
on Cloudflare and compares the live site with these files. To deploy again, run it by hand on `master`.

After a release, change the version, the download links and their sizes in `public/index.html`.
The commands for Arch there have to match [the ones in the README](../README.md#omarchy-and-arch-linux); `pnpm check` compares them. The shortcuts in
`public/page.js` have to match [the ones in the app](../src/app/qml/KeyMap.qml).

When the app looks different, take the screenshots in `public/screens` again. On Omarchy, with the packages that
[build Rill](../docs/building.md#build), ImageMagick and Python, run this in the root of the repository:

```sh
scripts/website-screens.sh
```

It builds the checked-out commit and takes four pictures in each theme that `public/page.js` offers. Look at them before
you commit. To try it on a few themes, name a folder and the themes: `scripts/website-screens.sh build/screens nord`.
The sample articles are in [seed.py](../scripts/website-screens/seed.py).

The workflow needs two repository secrets, in **Settings → Actions → Secrets**:

- `CLOUDFLARE_API_TOKEN`: a token from the **Edit Cloudflare Workers** template, for the account and the zone `zainou.com`
- `CLOUDFLARE_ACCOUNT_ID`: that account
