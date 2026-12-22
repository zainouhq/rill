# Pictures and recording

The [README](../../README.md) uses these files. They show Rill on Hyprland with a dark and a light Omarchy theme. The
feeds, articles, pictures, accounts and servers are made up, and the addresses end in `.example`, which nobody can
register. The articles' text and drawings are original and have the same license as Rill.

| File | What it shows |
| --- | --- |
| [dark.webp](dark.webp) | The whole window in a dark theme: accounts and feeds, the article list and an open article |
| [light.webp](light.webp) | A light theme, with an article in Reader View and two FreshRSS accounts in the sidebar |
| [narrow.webp](narrow.webp) | Two views of a narrow window side by side: the article list, then an article |
| [workflow.webp](workflow.webp) | The recording: half a minute, repeating, with every key named below the picture |

All are WebP, which the README views of GitHub and Forgejo show, the animated one included.

## The recording, step by step

Rill floats over a browser window that is already open.

1. `J` opens the first article in the list, and `J` again the second. `K` goes back to the first.
2. `T` opens Reader View. The feed has only a summary of the article; Rill fetches its page and shows the full text.
3. `→` opens the article's own web page inside Rill, beside the list.
4. `←` closes the page and shows the article again.
5. `L` saves the article to Read Later. The message “Saved to Read Later” confirms it.
6. `B` opens the article in a new browser tab behind Rill.
7. `J` goes on to the next article: Rill still has the keyboard.

## Take them again

With rootless Podman and a graphics card on Linux, in a full clone without uncommitted changes:

```bash
scripts/arch-package.sh
scripts/readme-media.sh
```

The first command builds the Arch package of the checked-out commit. The second runs the packaged program in a
container without a network and writes the four files into this folder. Its desktop, Hyprland on a screen that exists
only in memory, has nothing of yours on it. The first run downloads the packages for the container's image.

To take only some of them, or to put them elsewhere, name the folder and then `light`, `dark`, `narrow` or `recording`
(which makes `workflow.webp`). If one of them fails, its log is left in the folder:

```bash
scripts/readme-media.sh build/media dark recording
```

Set `RENDER_NODE` if your card is not `/dev/dri/renderD128`. [capture.py](../../scripts/readme-media/capture.py) has
the keys and captions, and [site_content.py](../../scripts/readme-media/site_content.py) the feeds, pages and accounts.

Look at every picture and at the whole recording before you commit them, because the repository keeps them for good.
Then update the descriptions here and in the README if something changed.
