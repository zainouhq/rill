# Read Later sync

Rill can keep Read Later the same on several computers through a WebDAV folder that you choose, for
example on Nextcloud or on a server of your own. It is off until you connect a folder, and there is no
Rill service in between.

## What is sent

Rill sends the saved links with their titles, saved times, tags, read and star state, highlights and
notes. A highlight includes the passage you marked and a few words around it.

It doesn't send the texts and images of pages, your feeds and their articles, or your FreshRSS and
Miniflux accounts. A page saved on one computer appears on the others with its title, and each of them
gets the text from the page's website itself, one page at a time. It tries a page that fails again after an
hour, a day and a week, and whenever you open the page. A page whose address is in your own network stays a
link until you open it, because anyone with access to the folder could have put the link there. If you
[keep saved images offline](using-rill.md#saved-pages-offline), its images are stored when you open the page.
The user name and password in an address you save don't sync. To get such a page's text on another computer, save
it there with them too.

**Rill does not encrypt the files in the folder.** Whoever can read the folder, such as the server's
administrator, can read them.

## Connect

You need the WebDAV address of a folder, your user name and a password. Nextcloud shows the address under
**Files** → **Files settings**; add the name of a folder for Rill to it, for example
`https://cloud.example.org/remote.php/dav/files/me/Rill`. Rill creates that last folder if it is missing.
Use a folder for Rill alone. If your server offers app passwords, make one for Rill.

1. Open Settings (`Ctrl+,`) → **Read Later sync** → **Set up**.
2. Enter the address, the user name and the password, and choose **Preview**. Rill looks at the folder
   and shows how many links are saved here, there and on both sides. Nothing has been written yet.
3. Choose **Connect**. Every link is then on both sides once, with the tags, highlights and notes of
   each.

Do the same on your other computers with the same folder.

The address has to use HTTPS with a certificate your system trusts. Plain HTTP works only for a server on
the same computer. The password is kept in the system keyring and nowhere else. On Linux that needs
`secret-tool`, as [Miniflux does](accounts.md#miniflux).

## While it runs

Rill syncs a few seconds after it starts, every five minutes, and ten seconds after you change something.
It syncs only while its window is open: what you save from the [command line](cli.md) or the
[browser](browser.md) without it is sent the next time you open Rill.

Settings → **Read Later sync** shows the last sync, the next one, how many changes wait to be sent, and
what went wrong. **Sync now** does not wait for the next one. When something needs you, the bottom of the
window says so until it is solved. Click it to open these settings.

- **The server cannot be reached:** Rill tries again by itself, at first after half a minute and then less
  and less often, up to once an hour. Your changes wait in the library.
- **The server refuses the password:** Rill stops asking, because some servers lock an account after a few
  wrong passwords. Choose **Sign in** and enter the new one.
- **Files of another device cannot be used:** the rest still syncs. If they need a newer Rill, update this
  one.

Changes made on two computers without a connection are put together: tags from both stay, and two
different texts of one note are both kept. If you delete an article on one computer while you write a note on
it on another, the article goes and the note is listed under **Recovered notes** in these settings. It stays
there until you dismiss it, and **Copy** takes its text. Dismissing a note removes it on all your computers.

## Disconnect

**Disconnect** stops all requests at once and removes the password from the keyring. Everything saved stays
on this computer. The files in the folder stay too, because your other computers may still need them; delete
the folder yourself once none does. Connecting to the folder again continues where you stopped.

To take everything with you, use Settings → Import & export → **Export Read Later**, or
[`rill export --read-later`](cli.md#read-later-export-version-1). It works without sync too.

## Good to know

- **Copying a library to a second computer.** You don't need to: connect the new computer to the
  same folder and Read Later arrives by itself. If you do copy the library, the copy has no password. Sign
  in there, and it continues as a device of its own. Changes that were not sent before you copied the library exist on both
  computers. If both send them, something you have deleted or rewritten since can come back once, for
  example an older text of a note beside the newer one. Nothing is lost. Choose **Sync now** before you copy
  a library to avoid it.
- **Restoring a backup** is safe. Rill notices it, brings back what the folder has and sends what it lacks.
- **Older versions of Rill cannot open the library** after this version has upgraded it, whether or not
  you use sync. Make a [backup](settings-and-data.md#library-and-upgrades) before you upgrade.
- **The clock matters.** Changes dated more than a day ahead wait until that day has come. Check the date
  on a computer whose changes don't arrive.
- **A very large first sync** can hold up an edit for a few seconds. With many thousands of links Rill may
  ask you to try the edit again.
- **A link with a password in it**, such as `https://name:password@example.org/page`, was saved as it was by Rill 0.1.8
  and older. It stays that way, and syncs, also when you turn on sync later. To get rid of it, delete the page and save
  it again. Its tags, highlights and notes go with it. The folder can keep the deleted link for months, so change the
  password if someone else can read the folder.
- Links longer than 8,192 characters and links that are not web addresses stay on this computer.
- A library opened with `--db :memory:` cannot sync.
