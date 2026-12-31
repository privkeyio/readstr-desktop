# v0.6.3

The twelfth release of Readstr for Omarchy, a native desktop feed reader built
with C++ and Qt Quick. It is a small release of fixes for Nostr long-form
articles: the keywords and mute words of a saved view read code as the reader
shows it, as search has since 0.6.2, and a very long link label no longer makes
search miss words after it. `readstr version` reports 0.6.3.

**Quit Readstr before you update, or restart it right after.** A window left
running stays the version it was, without these fixes. 0.6.3 uses the same
schema (26) as every release since 0.4.1, so those versions can still open the
library afterwards. From 0.6.1 or 0.6.2, nothing in your library or settings
changes when you update, but a saved view with keywords or mute words may list
other articles than before (see below).

From 0.6.1 or earlier, the
[0.6.2 release notes](https://github.com/privkeyio/readstr-desktop/releases/tag/v0.6.2)
list what else changed in that release, such as the warning before you
unsubscribe from a feed too large to bring back with undo.

From 0.6.0 or earlier, 0.6.3 adds to the library what 0.6.1 added: a count of how
often each article was marked read or unread, which "After 10 seconds" needs to
leave alone an article you marked elsewhere meanwhile. The
[0.6.1 release notes](https://github.com/privkeyio/readstr-desktop/releases/tag/v0.6.1)
say more about it, and list what else changed in that release.

- It is added once, the first time the 0.6.3 window, or a `readstr` command that
  uses the library (other than `readstr count`), opens it. Your articles and
  their marks do not change.
- That first time, Readstr must be able to write to the library. If it cannot,
  because the disk is full or another program keeps the library locked for more
  than 5 seconds, the window says "Cannot open the library" and lists nothing,
  and a command fails. Start Readstr again once that is over.
- A 0.6.0 window left running does not look at the count: with "After 10
  seconds" it still marks the article read whatever you did elsewhere.

From 0.5.2 or earlier, the
[0.6.0 release notes](https://github.com/privkeyio/readstr-desktop/releases/tag/v0.6.0)
describe the `⋮` menu above the articles, and what changed in the lists and the
settings without a choice of yours. 0.5.2 and earlier do not know the choices in
that menu: they keep them in the settings file, and still mark an article read
as soon as you open it, even if you chose "Never automatically". If you have
Readstr publish your read articles, they publish that too. This goes for an
older window left running and for going back to an older version.

A window left running of 0.5.1 or earlier also syncs by its old rules. A window
or `readstr` command of 0.5.0 or earlier that is still running does not take the
lock that Readstr has taken since 0.5.1 to change the settings, so if both
change a setting at the same moment, one of the changes can be lost. A window of
0.4.1 or earlier also still forgets a feed's "Never" when you unsubscribe in it.

From 0.5.1 or earlier, the
[0.5.2 release notes](https://github.com/privkeyio/readstr-desktop/releases/tag/v0.5.2)
list what else changed in sync, and from 0.5.0 or earlier, the
[0.5.1 release notes](https://github.com/privkeyio/readstr-desktop/releases/tag/v0.5.1)
list what changed before that in sync and in how settings are saved.

**From 0.4.1 or earlier: if "Load remote images" is on, or a feed is set to
"Always" load them, Readstr now also fetches feed icons,** as it has since
0.5.0. Each time the window opens, it asks the site of every feed whose remote
images are loaded, and whose icon it does not have yet, for `/favicon.ico`,
which tells the site that someone follows the feed. A site with no icon Readstr
can read is asked again at every start. To prevent that, before you update,
turn the setting off and set no feed to "Always". From 0.3.0 or later you can
instead set **Remote images** on a feed's right-click menu to **Never**, for
that feed alone. Its articles' images then stay links too. With the setting
off, which is the default, and no feed set to "Always", no icon is fetched.
Also since 0.5.0, a feed set to "Never" stays so after you unsubscribe, so
Readstr keeps its address in its settings file; the
[0.5.0 release notes](https://github.com/privkeyio/readstr-desktop/releases/tag/v0.5.0)
say how to remove it, and list what else changed in that release.

From 0.4.0 or earlier, the first time 0.6.3 opens a library it moves it to
schema version 26, as every release since 0.4.1 has. What a window left running
does then depends on its version:

- 0.4.0 notices, and stops writing. It still shows what is there, but it saves
  no new articles, and a change you make, such as starring an article, fails
  with "the library was updated by a newer Readstr; restart Readstr to go on
  using it".
- 0.3.0 and older do not notice, and keep writing to the library by their old
  rules. Articles they save then keep the old search words and filter results.
  They also still fetch a video's thumbnail when you open it, whatever your
  image settings.

After that move, Readstr goes through the stored articles in batches after the
window opens, and works out the filter rules and the search index again only
for articles with many tags, quotes, lists, or descriptions, and every Nostr
long-form article. From 0.1.0, every article is updated. The status bar shows
the progress, and until it is done a search may miss some articles. Your rules
may then hide or highlight some of those articles that they did not before, or
the other way around. Read and starred marks do not change. A command that
opens the library finishes the update before it answers, except `readstr
count`, which fails until the library has been updated.

There is no way back from that move: 0.4.0 and earlier refuse to open the
library afterwards, saying it "was written by a newer readstr". If you may
want to go back to one of them, close Readstr and copy
`~/.local/share/readstr` before you upgrade.

## Changes since v0.6.2

Saved views:

- In a Nostr long-form article, the keywords and mute words of a saved view now
  read a character reference in code, such as `&eacute;`, as the reader shows it:
  as written. Before, they took it for the character, so a view for "é" listed the
  article and one for "eacute" did not, and a mute word "é" hid it. The same goes
  for one after a backslash, or in an address between `<` and `>`. Elsewhere in
  the text it is still the character. The views do so at once, for the articles
  already in your library too.
- Telling such references apart takes time, so each time a view is listed,
  Readstr does it for about 4 million characters of the articles that need it, in
  the view's order. It reads the rest as 0.6.2 did. See Known issues.
- They no longer look past the first 131,072 characters of a Nostr long-form
  article, where the reader and search stop too, except in the articles past
  those 4 million characters. Before, a view could list an article for a word
  the reader does not show.

Search:

- A very long link label in a Nostr long-form article, in a definition such as
  `[label]: https://example.com`, no longer makes search read the text after it
  otherwise than the reader. In 0.6.2, a label of hundreds of characters with many
  character references or private-use characters in it, and a backtick, could make
  search take the text after it for code, and so miss a word with a character
  reference in it. For articles already in your library, see Known issues.

## What it does

- Reads RSS, Atom, and JSON Feed, plus Nostr long-form articles (NIP-23) and
  videos (NIP-71) by the authors you follow by npub or nprofile.
- One window with three panes (sources, articles, reader), driven from the
  keyboard with the same keys as [omafeed](https://github.com/pch/omafeed)
  where they overlap, or with the buttons above each pane. `?` lists every
  shortcut, `F10` opens the menu, and `F9` hides the sources.
  The window follows the Omarchy theme and language as they change, in
  English, Danish, Portuguese, Brazilian Portuguese, and Russian.
- Lists all articles, only unread, or only read ones, newest or oldest first,
  and marks an article read when you open it, after 10 seconds, or only when you
  say so.
- Shows articles as a strict subset of HTML, with no scripts, styles, frames,
  or forms. Images in articles, and the thumbnails of videos, are not loaded
  unless you ask for them, per article (`I`), per feed (its right-click menu),
  or for every article (Settings), because loading them tells the image's host
  what you read. The last two also load the feeds' icons, which tells their
  sites that you follow them.
- Plays Nostr videos in mpv through `readstr play`, which sends mpv's
  traffic through a local proxy that refuses addresses on this machine or the
  local network, and confines mpv as far as your system allows.
- Full-text search of the selected source (`Ctrl+F`), keyword filters that
  hide, highlight, or mark articles read (with RE2 regular expressions),
  saved views, categories with colors and icons, tags, OPML import and
  export, and undo and redo (`Ctrl+Z`, `Ctrl+Shift+Z`) for the last 100
  changes.
- Syncs with the web app over Nostr. It asks the default relays (or those in
  `READSTR_RELAYS`) and the write relays in your NIP-65 relay list. It pulls
  the subscription list, read articles, and saved views (kinds 30404, 30405,
  30406) with only your npub.
  It publishes the subscription list and saved views too once you store your
  signing key in the desktop keyring (Secret Service) or pair a NIP-46 remote
  signer such as Amber, and press "Publish now" once for that npub. Read
  articles are published only if you also tick "Also publish my read
  articles (public)" in the Sync dialog, which is off by default because the
  list is public. Nothing is published before that.
- Refreshes feeds when the window opens and about every 30 minutes while it
  stays open. Nothing refreshes while the window is closed.
- Has a headless command line (`readstr feeds`, `articles`, `search`,
  `subscribe`, `refresh`, `import`, `export`, `sync`, `count`, and more), most
  of it with stable `--json` output for scripts and agents.
- Ships a bar widget for the Omarchy shell that shows the unread count and
  opens Readstr when clicked.

See [README.md](https://github.com/privkeyio/readstr-desktop/blob/v0.6.3/README.md)
for the details and the limits of each feature.

## Requirements

- Omarchy, or Arch Linux with a Wayland session. The package is built for
  x86_64 and aarch64.
- The PKGBUILD's runtime dependencies: `qt6-base`, `qt6-declarative`,
  `qt6-svg`, `qt6-wayland`, `qt6-websockets`, `qt6-imageformats`,
  `sqlite>=3.43`, `libsecp256k1`, `openssl`, `qrencode`, `re2`,
  `xdg-desktop-portal`, `mpv`, and `wayland>=1.23`. SQLite must be 3.43 or later
  because search needs FTS5's contentless deletes, and Readstr refuses to open
  the library without them.
- To build: `base-devel` (which brings `pkgconf`, needed to find the
  libraries), `qmake6` from `qt6-base`, and `wayland-protocols>=1.32`, which
  `makepkg -s` installs.
- To play videos: Linux 6.7 or later with Landlock (ABI 4) and seccomp
  filters, because `readstr play` refuses to run mpv without them. For mpv to
  have a network and mounts of its own, the system must also allow
  unprivileged user namespaces. Without those the video still plays, with
  mpv less confined. Linux 6.10 also limits what mpv can ask of devices, and
  Linux 6.12 keeps it from signalling your other programs.
- To store a signing key or a remote signer pairing: a Secret Service
  provider, such as GNOME Keyring, KeePassXC, or KWallet's bridge. Without
  one, Readstr can still pull with an npub but cannot publish.
- To read .onion or .i2p feeds: a SOCKS5 proxy for that network, such as
  Tor, set in `http_proxy` and `https_proxy`.

## Install from source

Readstr is not in the Omarchy package repository yet, so
`omarchy pkg add readstr` does not work for this release. Build and install
the package from the release's source code with makepkg:

```sh
curl -L -o readstr-desktop-0.6.3.tar.gz https://github.com/privkeyio/readstr-desktop/archive/refs/tags/v0.6.3.tar.gz
tar -xzf readstr-desktop-0.6.3.tar.gz
cd readstr-desktop-0.6.3/pkgbuild
makepkg -si
```

Readstr then appears in the app launcher (`Super + Space`), and `readstr` is
on your PATH.

The package installs the bar widget in `/usr/share/readstr/shell-plugin/`,
because Omarchy loads shell plugins only from `~/.config/omarchy/plugins/`,
which a package cannot write. Link it in once and enable it:

```sh
ln -s /usr/share/readstr/shell-plugin ~/.config/omarchy/plugins/readstr
omarchy plugin enable readstr
```

If `enable` says the plugin is not known, the shell has not seen the link
yet: run `omarchy-shell shell rescanPlugins` and enable it again.

## Known issues

The bar widget:

- The bar widget has not yet been tried in a live Omarchy shell. Please
  report anything that looks wrong.
- After upgrading the package, the widget keeps running the old code until
  you run `omarchy restart shell`.
- After upgrading from 0.4.0 or earlier, the widget shows its icon without a
  count until Readstr has been opened once and has updated the library.
- Clicking the widget focuses the first window whose app id or title is
  exactly "Readstr" (in any letter case), so another window titled "Readstr"
  can be focused instead of the app.

The library:

- 0.3.0 and older do not check for a newer library once they are running, so
  one left open keeps writing after 0.6.3 has upgraded it. Quit it, or restart
  it. Articles it saved in between keep the old search words and filter
  results.

Video playback:

- The confinement narrows what a video that takes over mpv could do, but does
  not make that harmless. mpv can still read most of what you can outside your
  home directory, `/etc` included, record and play sound through PipeWire, use
  whatever the compositor grants it, and connect to Unix sockets that programs
  keep elsewhere, such as in your home directory.
- Where the compositor offers no security context, refuses it, or does not
  answer in three seconds, mpv connects to the compositor as any other window
  does. `readstr play` notes this on stderr, but the window does not show it.
  In an X11 session mpv gets X11's socket, through which it could type into
  other windows.
- Where unprivileged user namespaces are not allowed, Landlock and the seccomp
  filter alone confine mpv. It can then reach a service on the proxy's port
  (chosen at random each time) at any address, send UDP anywhere, and connect
  to every Unix socket in the file system. Where only the mounts are not
  allowed, its network is still its own, but those sockets stay reachable. In
  both cases `/dev/shm` is the system's own, and the status bar says what mpv
  is missing.
- mpv cannot write to your home directory, so it cannot save a screenshot
  there. An mpv installed in your home directory cannot be used, and a
  configuration file or script that `mpv.conf` names elsewhere in your home
  directory is not read.
- mpv gets no D-Bus address, so a script that needs D-Bus, such as one for
  media keys (MPRIS), is unlikely to work. Where mpv has mounts of its own and
  PipeWire is running, Readstr also asks for PipeWire output, over any `ao=`
  in your `mpv.conf`.

Tor and I2P:

- Running Readstr under `torsocks`, or on a system that sends all its
  traffic through Tor, is not enough for .onion feeds: Readstr refuses them
  unless `http_proxy` and `https_proxy` name a SOCKS5 proxy. `all_proxy` is
  not read.
- A PAC script in the system's proxy settings is run with a .onion or .i2p
  name before Readstr sees the proxy, for a feed, image, or video address
  and for a relay you set, and a `dnsResolve()` call in it sends the name
  to your DNS.
- A feed, image, or video link that someone else wrote, or the site a feed
  names when its icon is fetched, can still make Readstr send a request to any
  onion service your Tor client reaches, though whoever wrote it does not see
  the answer.
- A .onion, .i2p, or .exit relay in an nprofile or a relay list is skipped,
  even your own.
- A .onion relay you set in `READSTR_RELAYS` is used as written, and so is
  one in a `bunker://` link that matches it. Its name goes to your DNS
  unless a SOCKS5 proxy in `http_proxy` and `https_proxy` looks it up.

Sync:

- Readstr asks a fixed list of relays (relay.damus.io, relay.primal.net,
  nos.lol, relay.snort.social), unless you set `READSTR_RELAYS`, plus at
  most 8 write relays from your NIP-65 relay list. It does not use the
  list's read relays, and it does not publish a relay list.
- One relay can still keep your saved views and read articles from being
  published, though not the subscription list: one that connects but does not
  answer in time, or drops the connection; a default relay (or one in
  `READSTR_RELAYS`) that refuses the request for any reason; or another relay
  that refuses it for any reason but a kind it does not serve or too many
  filters, both in strfry's words, or authentication (`auth-required:` or
  `restricted:`). A relay that is asked in smaller requests still holds your
  saved views and read articles back if it refuses even one filter as too many,
  or if it asks for authentication for only part of what it was asked. The
  Sync dialog names up to three of the relays that hold them back. What to do
  depends on where the relay comes from, which can be more than one of these:
  - Your relay list: take it out there with another Nostr client.
  - The nprofile you gave Readstr: enter your npub instead in the Sync dialog,
    or run `readstr sync login` with it. Your signing key and what you chose to
    publish stay as they are.
  - The default relays: set `READSTR_RELAYS` to all the relays to ask instead,
    separated by commas or spaces. It replaces the whole list, for the Nostr
    authors you follow too. Readstr opened from the app launcher sees it only
    if it is set in the environment of your session, not just in a terminal;
    log out and in again after you set it there.
- Saved views of one feed or one category made in the web app are listed
  greyed out and cannot be opened, because they name the feed or category by
  the web app's own ids. Such views cannot be made on the desktop either.
- Deletions do not sync: deleting a saved view here leaves it in the web app.
  Without a signing key or remote signer, a feed unsubscribed here comes back
  with the next newer subscription list the web app publishes.
- The command line does not publish. A change made there goes out with the
  window's next publish.

Feeds and reading:

- A feed that moved for good is fetched from its new address, but keeps its
  old one in the sources, in OPML exports, and in the subscription list it
  publishes, so other devices still know it by the address they have.
- Named entities outside Latin-1 and a few common ones (`&mdash;`,
  `&hellip;`, `&euro;` and the like), such as `&rarr;` or `&alpha;`, show as
  written instead of as the character, and search finds them only as
  written. In a Nostr long-form article the reader shows the character, but
  search and saved views still find it only as written.
- A Nostr long-form article that 0.4.1 to 0.6.1 saved, or updated the library
  for, keeps its old search words for character references in code or after a
  backslash, such as `&eacute;`, until Readstr gets a newer version of it from
  its author. So does one with a very long link label that 0.6.2 saved, or updated
  the library for, for the references after the label. Updating from 0.4.0 or
  earlier straight to 0.6.3 corrects them all.
- Past about 4 million characters of Nostr long-form articles with character
  references and what may be code, a saved view with keywords or mute words
  still takes the references in code for the characters in the rest of its
  articles: a view for "é" lists one with `&eacute;` in code, and one for
  "eacute" does not. Search reads them all as the reader does.
- In a Nostr long-form article, a reference-style link inside another link, such
  as `[one [two][label] three](https://example.com)`, can make search and saved
  views read a character reference otherwise than the reader shows it, when the
  label holds a character reference too.
- Search cannot find emoji and symbols that Unicode 6.1 already had, such as
  `©` or 😀, because the index reads them as spaces between words. Newer
  ones, such as 🦀, are found.
- An article that 0.2.0 or older saved with the wrong characters from a
  Latin-1 feed is corrected only when Readstr downloads the feed again with
  that article still in it. A feed that has not changed is not downloaded
  again, and an article that has left the feed stays as it was.
- A saved view can list other articles here than in the web app, which also
  looks for its words in text the reader leaves out, such as a form's, and
  not in the summary.
- In a Nostr long-form article, Markdown emphasis inside a word, such as
  `cry**pt**o`, parts the word in saved views, though the reader shows it
  whole.
- Some markup does not render: MathML is dropped, KaTeX shows its flattened
  copy, and MathJax shows its TeX source. Table cells lose `colspan` and
  `rowspan`, and a table's caption shows as ordinary text. Code blocks have
  no background or highlighting, task-list checkboxes lose their state,
  Markdown footnotes show as `[^1]`, and links to a `#fragment` in the same
  article open the browser instead of scrolling. `O` opens the original in the
  browser.

The window:

- A feed keeps its letter when its site has no icon at `/favicon.ico`, even if
  its pages name one elsewhere, or when that file is of a kind Readstr does not
  read, such as SVG, or an ICO file that holds only bitmaps of 256 colours or
  fewer.
- With "After 10 seconds", an article stays unread after the wait if you opened
  it while marking many articles read at once, such as the whole view, and the
  undo of that were still being saved. Press `M`, or open it again.
- If you choose what to show while such a mark, or its undo, is still being
  saved, and before it is, undo one or have a filter rule mark the articles
  already in the library, the open article can drop out of the list. It stays in
  the reader.
- When the window could not save a choice about remote images, or about when to
  mark articles read, it can still save it later over a newer one in these
  cases: the newer choice is the one the settings file already held, so that
  making it again with `readstr settings set` changes nothing there; the file
  could not be read when the save failed, and the newer choice is not "Never";
  or the unsaved choice is "Never" for a feed's images, and the newer one puts
  the feed back to "Default". If the file could not be read, a "Never" in it also
  wins when it is the older one. Restart Readstr after such an error, and check
  the choice. For "Load remote images" itself, off counts as "Never".
- Settings cannot be saved in a directory whose file system does not support
  `flock`, as some network file systems do not. A change in the window then
  lasts until you close it, and `readstr settings set` fails. 0.5.0 could save
  there.
- When a theme's text or accent colour is too close to its background,
  Readstr adjusts it to reach WCAG AA contrast, but dimmed secondary text,
  such as feed names, dates, and hints, is not adjusted and can fall below
  that in some themes.
