# v0.2.0

The second release of Readstr for Omarchy, a native desktop feed reader built
with C++ and Qt Quick. It finds your sync relays from your NIP-65 relay list,
reaches .onion and .i2p feeds through a SOCKS5 proxy such as Tor, keeps relay
hints that other people wrote off your machine and your local network, and
fixes a set of problems with text, search, tags, and the keyboard.
`readstr version` reports 0.2.0.

The first time 0.2.0 opens a library from 0.1.0, it updates the stored
articles in batches after the window opens, so it does not hold the window
up. The status bar shows the progress, and until it is done a search may miss
some articles. A command line run finishes the update before it answers.

## Changes since v0.1.0

Sync and relays:

- Sync also asks the write relays in your NIP-65 relay list (kind 10002), as
  many as 8, besides the relays you sync with (the defaults, or
  `READSTR_RELAYS` when set). Your other Nostr clients publish this list;
  the web app does not. When a pull finds a newer relay list that names
  relays it did not ask, it asks them in the same pull, as many as the
  pull's relay limit leaves room for; the rest wait for the next pull. A
  publish goes to those relays only if they answered the pull.
- Saved views edited before you signed in, or while sync was stopped, are
  now published once you sign in with the npub they belong to. Until then, a
  web edit of the same view does not replace the one edited here.

Privacy and network:

- A .onion or .i2p address for a feed, an image, or a video is fetched only
  through a SOCKS5 proxy that looks names up itself, such as Tor or I2P's,
  and is refused otherwise. Readstr never looks the name up itself, but a
  PAC script in your system's proxy settings may (a `dnsResolve()` call in
  it runs before Readstr sees the proxy). A .exit address is always
  refused, since it lets whoever wrote it pick the Tor exit node.
  Readstr takes the proxy from the system's proxy settings, which read the
  `http_proxy` and `https_proxy` environment variables, not `all_proxy`. To
  use Tor, start Readstr with both set to `socks5h://127.0.0.1:9050` (or
  `socks5://`, which Qt treats the same). Other feeds and images then go
  through that proxy too, not only the .onion ones.
- A relay hint that someone else wrote, such as one in the nprofile of an
  author you follow, is refused when it names a .onion, .i2p, or .exit
  relay, or a home network name such as `.lan`, `.home`, or `home.arpa`. Its
  name is looked up first, and it is refused unless every address is public.
  The connection then goes to the address that was checked, so a second
  answer cannot move it into your network. Your own hints (the Sync with
  Nostr nprofile, your relay list, a pasted `bunker://` link) may still name
  a relay by a home network name such as `.lan`, but not by a local address
  such as 192.168.1.2, a `.local` or dotless name, or a .onion, .i2p, or
  .exit name (except a `bunker://` relay that is also in `READSTR_RELAYS`).

Feeds and reading:

- A feed that moved for good (HTTP 301 or 308) is fetched from its new
  address from then on, when the address asked was https or the move only
  sends that same address on to https. A move read over plain http
  could be forged, so it is followed on each refresh but not kept. If the
  new address stops holding a feed, Readstr goes back to the old one.
- Latin-1 named entities such as `&eacute;` and `&Uuml;` are decoded, in new
  articles and in those stored before. `&#128;` to `&#159;` read as the
  Windows-1252 characters they stand for, as browsers read them.
- Text that Qt dropped after table and row start tags is shown.
- Control characters, U+FFFC, and lone surrogates show as the spaces or
  replacement characters that filter rules and search read them as, and words
  are parted around images and at block ends the same way in the reader,
  filter rules, and search.
- Filter rules are worked out again when a refresh rewrites an article's
  stored text, even when it reads the same.

Search and filters:

- Filter rules, search, and saved views ignore soft hyphens and invisible
  characters such as zero-width spaces, and match on the NFKC form of the
  text, so `ﬁ` matches `fi` and a full-width `Ａ` matches `A`.
- Search finds emoji, symbols, and other characters the index keeps in words,
  such as 🦀 or ₿, instead of dropping them from the query.
- Marking a searched keyword view read runs the search once, not once for
  each article.

The window:

- `F10` or the Menu key opens the menu. Up, Down, and Enter pick an item, and
  Esc closes it.
- Tab reaches the buttons at the bottom of dialogs and the buttons in the
  Sync dialog, "Publish now" included. Space or Enter presses the button that
  has the keyboard.
- Typing a tag that shows as nothing or hides other text (Unicode tag
  characters, a lone zero-width joiner, combining marks alone) is refused,
  and tags that show the same are matched as one in saved views.

## What it does

- Reads RSS, Atom, and JSON Feed, plus Nostr long-form articles (NIP-23) and
  videos (NIP-71) by the authors you follow by npub or nprofile.
- One window with three panes (sources, articles, reader), driven from the
  keyboard with the same keys as [omafeed](https://github.com/pch/omafeed)
  where they overlap. `?` lists every shortcut, and `F10` opens the menu.
  The window follows the Omarchy theme and language as they change, in
  English, Danish, Portuguese, Brazilian Portuguese, and Russian.
- Shows articles as a strict subset of HTML, with no scripts, styles, frames,
  or forms. Remote images are not loaded unless you ask for them, per article
  (`I`) or for every article (Settings), because loading them tells the
  image's host what you read.
- Plays Nostr videos in mpv through `readstr play`, which sends mpv's
  traffic through a local proxy that refuses addresses on this machine or the
  local network.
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

See [README.md](https://github.com/privkeyio/readstr-desktop/blob/v0.2.0/README.md)
for the details and the limits of each feature.

## Requirements

- Omarchy, or Arch Linux with a Wayland session. The package is built for
  x86_64 and aarch64.
- The PKGBUILD's runtime dependencies: `qt6-base`, `qt6-declarative`,
  `qt6-svg`, `qt6-wayland`, `qt6-websockets`, `qt6-imageformats`,
  `sqlite>=3.43`, `libsecp256k1`, `openssl`, `qrencode`, `re2`,
  `xdg-desktop-portal`, and `mpv`. SQLite must be 3.43 or later because
  search needs FTS5's contentless deletes, and Readstr refuses to open the
  library without them.
- To build: `base-devel` (which brings `pkgconf`, needed to find re2), plus
  `qmake6` from `qt6-base`.
- To play videos: Linux 6.7 or later with Landlock (ABI 4), because
  `readstr play` refuses to run mpv when it cannot confine mpv's network
  connections.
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
curl -L -o readstr-desktop-0.2.0.tar.gz https://github.com/privkeyio/readstr-desktop/archive/refs/tags/v0.2.0.tar.gz
tar -xzf readstr-desktop-0.2.0.tar.gz
cd readstr-desktop-0.2.0/pkgbuild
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
- Clicking the widget focuses the first window whose app id or title is
  exactly "Readstr" (in any letter case), so another window titled "Readstr"
  can be focused instead of the app.

Video playback:

- mpv's TCP connections are confined to the video proxy's port, not to its
  address, because Landlock rules can name only ports. A service listening
  on that same port elsewhere on your local network stays reachable by mpv,
  although the port is chosen at random each time. Landlock does not limit
  UDP or local sockets at all.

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
- There is no keyboard shortcut that only syncs. `Ctrl+R` refreshes the
  feeds and then pulls, and `readstr sync` pulls from a terminal.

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
- "Load remote images" is one setting for every feed; it cannot be turned on
  or off per feed.
- Some markup does not render: MathML is dropped, KaTeX shows its flattened
  copy, and MathJax shows its TeX source. Table cells lose `colspan` and
  `rowspan`, and a table's caption is lost. Code blocks have no background
  or highlighting, task-list checkboxes lose their state, Markdown footnotes
  show as `[^1]`, and links to a `#fragment` in the same article open the
  browser instead of scrolling. `O` opens the original in the browser.

The window:

- When a theme's text or accent colour is too close to its background,
  Readstr adjusts it to reach WCAG AA contrast, but dimmed secondary text,
  such as feed names, dates, and hints, is not adjusted and can fall below
  that in some themes.
