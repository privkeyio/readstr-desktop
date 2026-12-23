# v0.4.0

The fourth release of Readstr for Omarchy, a native desktop feed reader built
with C++ and Qt Quick. A Nostr video's thumbnail now follows the same choice
as an article's images, so nothing is fetched for it unless you ask, and
articles with long runs of unclosed tags keep their paragraphs apart. From
this version on, a Readstr left running stops writing to a library that a
newer one has upgraded. `readstr version` reports 0.4.0.

**Quit Readstr before you update, or restart it right after.** A 0.3.0 or
older window that is left running does not notice that 0.4.0 has upgraded the
library, and keeps writing to it by its old rules. Articles it saves then keep
the old search words and filter results, and it still fetches a video's
thumbnail when you open it, whatever your image settings.

The first time 0.4.0 opens a library, it moves it to a new schema version
(25). It then goes through the stored articles in batches after the window
opens, and works out the filter rules and the search index again only for
those that the fix for unclosed tags may affect: articles with many tags, and
every Nostr article. The status bar shows the progress, and until it is done a
search may miss some articles. Your rules may then hide or highlight some of
those articles that they did not before, or the other way around. Read and
starred marks do not change. From 0.1.0, every article is updated. A command
that opens the library finishes the update before it answers, except
`readstr count`, which fails until the library has been updated.

There is no way back: 0.3.0 and earlier refuse to open a library that 0.4.0
has opened, saying it "was written by a newer readstr". If you may want to go
back, close Readstr and copy `~/.local/share/readstr` before you upgrade.

## Changes since v0.3.0

Images:

- A Nostr video's thumbnail is loaded only when its article may load images:
  with "Load images for this article" (`I`), the feed's **Remote images**
  choice, or the "Load remote images" setting. Before, opening a video always
  fetched it. With images off, which is the default, a thumbnail that is
  already cached is not shown either. The video plays with or without it.
- A cached video thumbnail that is damaged and does not decode is deleted and
  fetched again, once, when images are shown. Before, it stayed in the cache
  and the video had no thumbnail.
- Holding `I` loads the images of one article, not also those of the next one
  you move to.
- Unsubscribing from the command line while the window shows an article of that
  feed no longer makes the window fetch the article's images when the feed's
  choice was "Never" and "Load remote images" is on.

Feeds and reading:

- An article that never closes its paragraphs or list items keeps each one
  apart, however many there are. Before, those past the 64th could run on in
  the last one, with their words joined. The same goes for descriptions
  (`<dd>`) outside a list (`<dl>`), which ran together past the 8th. The
  reader, filter rules, and search all read the text the new way.

The library:

- From this version on, a running Readstr refuses to write once a newer one
  has upgraded the library's schema. It still shows what is there, and
  a change you make fails with "the library was updated by a newer Readstr;
  restart Readstr to go on using it".
- Publishing to Nostr stops then too, at the first change it cannot record.
- If you turn off publishing your read articles and that cannot be saved, they
  are still not published until Readstr restarts, and the status bar says so.
  Before, it could go back on at once. The library still has it on, so turn it
  off again after the restart.
- When a library from a newer version cannot be opened, the error now suggests
  restarting Readstr if it was just updated.

## What it does

- Reads RSS, Atom, and JSON Feed, plus Nostr long-form articles (NIP-23) and
  videos (NIP-71) by the authors you follow by npub or nprofile.
- One window with three panes (sources, articles, reader), driven from the
  keyboard with the same keys as [omafeed](https://github.com/pch/omafeed)
  where they overlap. `?` lists every shortcut, and `F10` opens the menu.
  The window follows the Omarchy theme and language as they change, in
  English, Danish, Portuguese, Brazilian Portuguese, and Russian.
- Shows articles as a strict subset of HTML, with no scripts, styles, frames,
  or forms. Images in articles, and the thumbnails of videos, are not loaded
  unless you ask for them, per article (`I`), per feed (its right-click menu),
  or for every article (Settings), because loading them tells the image's host
  what you read.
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

See [README.md](https://github.com/privkeyio/readstr-desktop/blob/v0.4.0/README.md)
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
curl -L -o readstr-desktop-0.4.0.tar.gz https://github.com/privkeyio/readstr-desktop/archive/refs/tags/v0.4.0.tar.gz
tar -xzf readstr-desktop-0.4.0.tar.gz
cd readstr-desktop-0.4.0/pkgbuild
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
- After upgrading from an earlier version, the widget shows its icon without a
  count until Readstr has been opened once and has updated the library.
- Clicking the widget focuses the first window whose app id or title is
  exactly "Readstr" (in any letter case), so another window titled "Readstr"
  can be focused instead of the app.

The library:

- 0.3.0 and older do not check for a newer library once they are running, so
  one left open keeps writing after 0.4.0 has upgraded it. Quit it, or restart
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
- A feed, image, or video link that someone else wrote can still make
  Readstr send a request to any onion service your Tor client reaches,
  though whoever wrote it does not see the answer.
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
  written.
- Search cannot find emoji and symbols that Unicode 6.1 already had, such as
  `©` or 😀, because the index reads them as spaces between words. Newer
  ones, such as 🦀, are found.
- An article that 0.2.0 or older saved with the wrong characters from a
  Latin-1 feed is corrected only when Readstr downloads the feed again with
  that article still in it. A feed that has not changed is not downloaded
  again, and an article that has left the feed stays as it was.
- Some markup does not render: MathML is dropped, KaTeX shows its flattened
  copy, and MathJax shows its TeX source. Table cells lose `colspan` and
  `rowspan`, and a table's caption shows as ordinary text. Code blocks have
  no background or highlighting, task-list checkboxes lose their state,
  Markdown footnotes show as `[^1]`, and links to a `#fragment` in the same
  article open the browser instead of scrolling. `O` opens the original in the
  browser.

The window:

- When a theme's text or accent colour is too close to its background,
  Readstr adjusts it to reach WCAG AA contrast, but dimmed secondary text,
  such as feed names, dates, and hints, is not adjusted and can fall below
  that in some themes.
