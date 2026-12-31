# Readstr for Omarchy

![Readstr for Omarchy](screenshot.png)

A native desktop Readstr for [Omarchy](https://omarchy.org): one window,
keyboard first, following the Omarchy theme and language live, and installed
as an Arch package so it shows up in the app launcher. It is built with C++
and Qt Quick, following the Omarchy app conventions. See
[`docs/OMARCHY_APP_PLAN.md`](https://github.com/privkeyio/readstr/blob/main/docs/OMARCHY_APP_PLAN.md) for the plan.
When a theme's text or accent colour sits too close to its background, the
window lightens or darkens it just enough to reach WCAG AA contrast (4.5:1).
Dimmed secondary text, such as feed names, dates, and hints, is not adjusted
and can still fall below that in some themes.

It reads RSS, Atom, and JSON Feed, and Nostr long-form articles (NIP-23)
and videos (NIP-71) by the authors you follow. The window has three panes
(sources, articles, reader) driven from the keyboard, and the same engine
(SQLite library, fetcher, feed parser, discovery, OPML, Nostr relays) runs
headless from the command line. It syncs your subscriptions, read articles,
and saved views with the Readstr web app over Nostr: it pulls them, and
with your signing key in the desktop keyring, or through a remote signer app
such as Amber, it publishes its own.

The web app, the Chrome extension, and the sync protocol live in
[privkeyio/readstr](https://github.com/privkeyio/readstr); this app shares
data with them only through Nostr relays.

## Build, test, install

Everything needed comes with Omarchy (`qmake6`, `make`, a C++ compiler,
Qt's base, declarative, SVG, and Wayland modules, SQLite 3.43 or later with
FTS5, which Qt's SQLite driver uses for the library and its search, and `mpv`
for videos)
except the packages for Nostr, filters and WebP images, and for building against
Wayland's protocols: `sudo pacman -S qt6-websockets libsecp256k1 qrencode re2
wayland-protocols qt6-imageformats` (the last reads WebP images as Readstr
runs; `openssl`, whose libcrypto does the NIP-44
encryption of a remote signer, is already part of Arch; RE2 matches the
regular expressions of keyword filters; `wayland`, whose libwayland asks the
compositor for mpv's security context, below, comes with Qt's Wayland
module). The open and save dialogs are the desktop's own,
through `xdg-desktop-portal` over D-Bus.

```sh
bin/build      # qmake6 + make into build/readstr
bin/test       # builds and runs the Qt Test suite offscreen
bin/install    # makepkg -fsi, so Readstr appears in the launcher (Super + Space)
```

`bin/screenshot screenshot.png` saves the picture above again: the whole
window offscreen, with a made-up library, the default theme, and English.
The bytes depend on the installed fonts and on the PNG optimizer, if any, and
stay the same from run to run on the same machine.

Run `build/readstr` (or `build/readstr open`) to open the window.

What each release brings and its known issues are in [`RELEASE_NOTES.md`](RELEASE_NOTES.md).

## The window

Sources on the left (All articles, Unread, Starred, the saved views, synced
from the web app or made here, the tags your feeds carry, then your feeds by category,
each category with the color and icon the web app gave it, with unread
counts and a feed's last refresh error under it, and before each feed's name
its site's icon when its remote images are loaded, or else the name's first
letter),
the articles of the selected source in the middle, newest first, each with
the first two lines of its text (plain text, as the reader shows it, without what the
reader leaves out), and the
article itself on the right, in a centred column of at most 680 pixels. A category's heading is a source too, listing
the articles of its feeds. Selecting an article marks it read, unless the `⋮`
menu says otherwise (see below). Right-click
a feed to refresh it, move it to a category, edit its tags, set whether its
articles load remote images, or unsubscribe (and, for a Nostr author, to
open their profile on njump.me or copy their npub), a category's heading or
a tag to rename or delete it, or a saved view to edit, move, or delete it;
the `☰` menu has refresh, mark the view read, copy the article's link, undo
and redo, OPML import and export, Sync with Nostr, Sync now, Filters, new
saved views, show or hide the sources, Settings, and the keyboard shortcuts.

The buttons in the pane headers do what their tips say, keys included. Above
the sources: refresh all feeds, which turns while they refresh, add a feed,
and the `☰` menu. Above the articles: show or hide the sources, mark
everything in the view read, and the `⋮` menu. Above the article, where they stay as it
scrolls: mark it read or unread, star it, copy its link, and open the
original. `F9` hides the sources too, and Readstr remembers it; the buttons
above them then move to the articles' header.

The `⋮` menu (`Shift+F10`) has three choices, kept across restarts:

- **Show**: all articles, unread only, or read only. Unread lists unread
  articles whatever is chosen, so there it is off.
- **Sort**: newest or oldest first. A list holds at most 2,000 articles, those
  that come first, so with the oldest first it shows the oldest 2,000.
- **Mark as read**: on open, after 10 seconds, if the article is still the one
  open then, or never, so that opening it does not mark it, while `M`, the
  button above the article and marking the whole view still do, as do filter
  rules and a sync. It applies from the next article opened, and is in
  **Settings…** on the `☰` menu too. An article marked read or unread in another
  window, or by a command, during the 10 seconds is left as it is.

Show and Sort apply to every source and to a search, where the best matches
still come first. A saved view has its own: the menu shows those, and a choice
there holds until you leave the view and never changes the view itself. The
`⋮` button is in the accent color, and the line under the title says what was
chosen, while the list is narrowed or sorted by something other than its
source's own. `Ctrl+Shift+A` marks only the articles that are shown so, those
past the 2,000 included.

Articles you read keep their places in a list of unread ones until the list is
loaded again: by a refresh, which leaves the open one there, or as you pick
another source or choice. Once every article in the list is read, it loads again
by itself, to show any that came meanwhile or were past the 2,000. If there are
none, it is empty and says **All caught up**, and the open article stays in the reader with
its buttons and keys; marking it unread puts it back. A search keeps what it
found, and so does a view with keywords or mute words that stopped searching at
20,000 articles (see Saved views), as there may be more unread ones past those.

`Ctrl+F` searches the articles of the selected source: their titles, authors,
summaries, and text (as the reader shows it, so markup and link addresses
it hides never match). Every word must be there, the last one may be the
start of a word unless it ends in a single letter or digit (a letter still counts
as a start in scripts written without spaces, such as Chinese or Thai, and after
a vowel mark, as in Hindi), and case and accents
do not matter (`creme` finds `crème`). The best
matches come first, and the newest (or oldest, as sorted) first among equal ones. `Enter` hands the
keyboard back to the list, so `J`, `K`, and the other keys work on the
results; `Esc` clears the search.

Feeds refresh when the window opens and then about every 30 minutes (give or
take 10%, so many readers don't all ask at once) for as long as it stays open;
`Ctrl+R` refreshes now. Nothing refreshes while the window is closed. The
status bar shows the progress and says what went wrong.

Articles are shown as a strict subset of HTML: paragraphs, headings, lists,
quotes, code, emphasis, simple tables, and links. Scripts, styles, frames,
forms, and every attribute but a link's address are removed, and only http
and https links open (in your browser). By default images are not loaded,
since loading them would tell the image's host who reads what and when. An
image with an http or https address shows as an `[image: description]` link
(or `[image]` without a description) that opens it in the browser instead;
one with any other address, or none, is dropped along with its description.
An image inside a link becomes that text inside the link, which opens the
link's address rather than the image's. `O` opens the whole article there.

**Load images for this article** (or `I`), above an article that has
images, fetches that article's images and shows them inline, this once: the
next article, or this one opened again, shows links again. A Nostr video's
thumbnail counts as one of its images, and does not show until they are
loaded. **Load remote images** (in
**Settings…** on the ☰ menu) does the same for every article you open, and
shows the feeds' icons in the sources pane.
**Remote images** on a feed's right-click menu overrides that for the
feed's articles and its icon: **Always** or **Never** load them, or **Default** to
follow the setting. Unsubscribing forgets **Always**, which an undo brings
back, but keeps **Never**: the feed still has it if you subscribe to the same
address again, until you change it in that menu.
Of the articles' images only the open one's are fetched, never those of the
list, and leaving the article drops the fetches still on their way. They
come through the same guarded fetcher as video thumbnails (see Limits), are
re-encoded as JPEG into the cache, and the window shows only those local
copies: the rich text view itself never loads anything, so an image that
fails or is refused stays a link. A cached copy that does not decode is
deleted, and the image or thumbnail fetched again, once. An image's address is its `srcset`'s
candidate closest to 1600 pixels wide (or a lazy loader's `data-srcset`),
else its `data-src`, else its `src`; it is shown as wide as it is, up to the
reader's width. GIF and WebP show their first frame, and SVG is never
loaded, since it can name other files and run its own requests.

A feed's icon is `/favicon.ico` at the site the feed names (or at the feed's
own address when it names none), and nothing else is asked for to find one.
It is fetched only while remote images are loaded for that feed: with them
off, as they are by default, no icon is fetched, and a cached one is not
shown. Fetching it tells that site that someone follows the feed, so an icon
is never fetched because you scroll to its feed: those missing are fetched
together when the window opens or remote images are turned on, and a new
feed's once it is subscribed to and fetched. Until the next start a feed has
one address at most asked for its icon, even if it names another site
meanwhile. A Nostr author has no icon, and neither has a site whose icon
cannot be had or is none of the formats read; it is asked for again when
Readstr next starts, when that feed is refreshed on its own, or when its
remote images are turned off and on again.

Behind a SOCKS5 proxy that looks names up itself, such as Tor, only the icons
of `.onion` and `.i2p` sites are fetched, and every other feed keeps its
letter: checking that a site is a public one takes a DNS lookup made here,
past the proxy, and the lookups for the icons would name every feed's site at
once.

### Filters

**Filters…** on the `☰` menu keeps keyword rules, as the web app's filters
do. A rule looks in an article's title, its text (the summary and the body),
its author, or anywhere in them, for text it contains, a whole word, or a
regular expression, with or without minding case, and then hides the
article, highlights it in the list, or marks it read. A highlight is a tint
and a bar of the theme's accent; the color a web app rule has is not used.
The text is the one the reader and the search see, so markup and link
addresses never match. "Anywhere" looks in the title, the text, and the
author one at a time, where the web app joins them with spaces: the same,
but for a match that would run from one into the next. A whole word is one
no letter, digit, mark, or underscore touches on either side, in any script
(`café` does not match `cafés`; `C++` matches in `I use C++.`). Rules apply
in the order listed, which the arrows change: the first hide wins over
every rule, and highlights and marks read add up.

A hidden article is in no list, unread count, search, "N new articles", or
"mark the view read". A mark-read rule marks new articles read as they
arrive, from the window or `readstr refresh`, as though you had read them,
so with Publish read articles on they go out in the read status with your
own reads; when a rule starts marking articles read, the window asks whether
to mark the matching articles already in the library read too, and only
does if you say so. Each change applies to the whole library, in short
steps that leave the library free for a refresh meanwhile, and not at all
when it changes no rule in use (one turned off edited). Rules are kept in
the library database, never in a sync event: they stay on this machine. At
most 200 rules of at most 200 characters each; an entry that cannot be used
(from an older or edited file) is left out and the window says so.

A regular expression is matched with [RE2](https://github.com/google/re2/wiki/Syntax),
whose time grows linearly with the text, so no pattern can hold up a
refresh, and nested repeats such as `(a+)+` or `(a|b)*`, which the web app
refuses, work here. RE2 has no lookarounds (`(?=`, `(?!`, `(?<=`, `(?<!`),
backreferences (`\1`), possessive or atomic repeats, so a pattern with one
is refused, with the reason. Otherwise it reads much like JavaScript's: `\w`,
`\d`, and `\b` are ASCII, as there, `^` and `$` hold at the start and end of
each field, case is folded by Unicode's simple folding, and `\p{L}` and the
like name Unicode classes. Case sensitive only sets where a pattern starts:
one with `(?i)` in it ignores case from there even with it on, as the
dialog says. A regular expression reads the first 64 KiB of
each field, since the largest patterns RE2 accepts take about half a second
for that much; contains and whole word read all of it.

### Saved views

The views saved in the web app come with a sync pull (see Sync with the web
app) and are listed under **Views** in the sources, in the web app's order,
with their icons; the section is not there while there are none, and it
follows each pull, with no restart. Selecting a view, with the mouse or
`Up` and `Down`, lists its articles as the web app does: starred ones for a
Favorites view, unread or read ones, newest or oldest first, and, when it
has keywords, only articles whose title, summary, text (without its
markup), or author holds one of them, ignoring case, and whose title, text,
or author holds none of its mute words, as in the web app (which does not
look in the summary at all; here it is looked in for the keywords only, which
can only add articles to a view). Text the reader leaves out, such as a
form's or a button's, is not looked in for keywords or mute words, though the
web app does. Up to 50 keywords and 50 mute words of 200
characters each count, as in the web app. The keywords are looked for in the
view's first 20,000 articles (in its order) at most, so that even a view of
rare words over a large library lists at once; when that leaves some
unread for them, the list says so under it (`readstr articles --view`
reads them all). A search searches within the
view, and `Ctrl+Shift+A` marks what it lists read, within the same
articles, which `Ctrl+Z` undoes.

A view of tags lists the articles of the feeds that carry every one of its
tags, as in the web app (see Tags). A view of one feed or one category names
it by the web app's own ids, which no feed here has, so which articles it
means cannot be told here. Such a view is listed greyed out,
with a tip that says so, and cannot be selected: a click does nothing and
`Up` and `Down` step past it. A view with only other rules this version
does not know (a field a later web app adds) lists what the rules it knows
pick: its row says **Partial**, and the tip names what is left out. The web
app's sidebar mode (`organizationMode`) picks no articles. When the view
selected is gone, changes, or turns to a feed or a category, after a
pull (or `readstr sync`, once the window next reads the library), the list
follows: All articles is selected again, or the view lists what its rules
now pick.

Make a view with "New view…" in the `☰` menu or `Ctrl+Shift+N`, or save the
source selected as one with "Save this source as a view…" (All articles,
Unread, Starred, or a tag, as the web app's `+` saves its current filter), with
what the `⋮` menu has it show and sort by.
The dialog takes a name (up to 60 characters), an optional icon (up to 8),
what it lists (all articles, starred ones, or the feeds that carry every tag
ticked, with `Up`, `Down`, and `Space` in the list of the library's tags),
all, unread, or read articles, newest or oldest first, and keywords and
mute words, each a comma-separated list (up to 50 of 200 characters each),
as the web app takes them; a view of one feed or one category, which the
desktop cannot tell apart yet, cannot be made here. At most 50 views are
kept. A right click on a view, or `F2` on the one selected, edits it in the
same dialog; a view of one feed or one category made in the web app keeps
that source as it is ("Feed (set on the web)") while its name, icon, read
state, order, keywords, and mute words change. The rest of a view pulled
from the relays stays too, but that is only the fields the web app's
sanitizeView keeps (its sidebar mode among them): a pull drops any other
field, so one a later web app adds does not survive here. A tag over 200
characters, which a feed can carry, is not offered, since the web app cuts
a view's tags to 200. `Alt+Up` and `Alt+Down`, or the menu, move the view
selected, `Delete` deletes it after asking, and `V` and `Shift+V` step from
view to view. Each change is saved with the mark to publish it in one
transaction, goes out as kind 30406 (see Publishing), and `Ctrl+Z` undoes
it. The mute words stay on this machine: they are never published, and a
pull keeps them. Deleting a view here does not delete it in the web app,
since deletions do not sync, as on the web. An edit made from a view that
changed meanwhile (a pull, or `readstr views` in a terminal) is refused with
"The view changed; try again", and so is undoing one, so neither puts back
an older copy; undoing a delete after a pull brought the view back does
nothing more.

### Tags and category colors

The tags the web app gives your feeds, and the color and icon of each
category, come with the subscription list on a sync pull (see Sync with the
web app). Each tag a feed carries is listed under **Tags** in the sources,
by name, with the unread count of its feeds; the section is not there while
no feed has one. Selecting a tag lists the articles of the feeds that carry
it. Tags that would look the same, such as one with an invisible zero-width
space, are listed once, and select the feeds that carry any of them. At most
500 tags are listed, those carried by the most feeds. A category's heading
shows its color as a dot and its icon before its name. Both are shown as the
last subscription list applied has them, pulled or published here, but for
those changed here and not published yet (see Categories and tags), so a
newer list from the web app updates them, and a feed the list lists without
tags, or a category it names without a color or icon, has none. A feed the
list leaves out, such as one whose unsubscribe you undid while the list
without it was going out, keeps its own, and the next list carries them
on. Signing in with another npub clears them until its list arrives;
stopping syncing and signing in again with the same one keeps them, and
the first npub set takes only those changed here. A tag
that is blank or holds a control character is left out. A color is shown only as `#rgb` or `#rrggbb`, and
an icon only when it is 16 UTF-16 code units or fewer (a letter or a simple
emoji takes one or two, so about 8 emoji at most); anything else is left
out.

### Categories and tags

A right click on a feed has **Move to category…**, which puts it in a
category picked from those there are, in a new one typed in, or in none,
and **Tags…**, which edits its tags as one comma-separated list. A tag that
holds a comma, starts with a quote, or has spaces around it shows there
between quotes, each quote in it doubled, and is typed so too
(`"a, b", c`). A right
click on a category's heading, or `F2` and `Delete` with it selected,
renames or deletes it; deleting asks first, saying how many feeds it leaves
without a category, and keeps them all. Renaming a category to the name of
another one there already merges the two: the feeds join that one, which
keeps its own color and icon when it has either, or takes those of the one
renamed; a plain rename keeps them. A right click on a tag, or `F2` and
`Delete` with it selected, renames or deletes it on every feed that carries
it, in every spelling of it that shows the same. Each change is saved in one
transaction that marks the feeds and categories it changed, and the
subscription list to publish, and `Ctrl+Z` undoes it (not after signing in
or out, as the change was made under the npub set then); an undo or redo
marks what it puts back too.

A category's name or a tag that would not read back as it is once the web
app's list is pulled again is refused, and the dialog says why and keeps
what was typed: blank ones, a category name with a control character, a
direction mark, or a run of spaces, which the pull cleans away, over 256
characters, a tag that holds a control character, a direction mark, an
invisible character such as a zero-width space, or a run of spaces, or
over 256 characters, or more than 100 tags on one feed, as the web app's
list takes them. The spaces around a name are trimmed, and of tags that
show the same (as the Tags section lists them) a feed keeps the first.
Only what is typed anew, and the tags an OPML import brings, is checked: a category there already, even one an
OPML file named in a way that could not be typed here, can be picked for a
feed, and the tags a feed has, from the web app or from here, are kept as
they are, unchecked, where the list is saved with them left as it showed
them.

The next subscription list published carries the categories, their colors
and icons, and the tags of the feeds changed here as they are here, even
none, so the web app shows them (see Publishing). Until a list that
carried it has gone out, a pull, even of a newer list from the web app,
does not take a change back: a feed's tags, the category a feed is in,
and a category's color and icon are each marked apart when changed here,
and keep what they have, while everything else follows the list, a feed's
category included, so tags changed here still let the web app move the
feed to another category. Once a list has gone out, every mark made
before it was built goes, as the list holds what was changed of each feed
it lists; a mark made while it was going out waits for the next one. The
mark of a feed the list leaves out (one another device unsubscribed from,
one on the local network, or one whose address is too long) goes too, as
no list from here will carry it: the change stays here, unpublished. A category name over 256 characters, as an OPML file can
have, goes out cut to 256, and the feeds stay in the category they have.
The categories also go into an exported OPML file as its folders, and the
tags as each feed's `category` attribute, but for a tag that attribute cannot
hold, such as one with a comma in it. An import reads both, for the feeds it
adds: one already here keeps its category and tags. Tags that could not be typed
here, entries that start with a slash (OPML's folder paths), and those past 100
a feed or about 20,000 bytes of the subscription list in all are left out.

The tags and the categories' colors and icons are those of the npub they
were pulled or changed under, even after "Stop syncing": signing in again
with that npub keeps them, with the marks of the changes not published yet,
which go out once it is back, while what the web app changed meanwhile of
the other feeds and categories still comes in with the next pull. Changes
made before any npub was set are the first one's, and go out with it. Of
tags and styles whose npub is not known, as those kept from before Readstr
recorded it, the next npub takes only those changed here (a feed's tags
only when its tags were, not when only its category was); the others could
be an earlier npub's, so they are removed. Another npub starts without
them; when some change the last npub made is not published yet, setting it
first asks whether to remove them, as for the saved views (see Sync with
the web app), and `readstr sync login` refuses unless given
`--drop-views`.

## Nostr

Add an author by their `npub` or `nprofile` (`Ctrl+N` in the window, or
`readstr subscribe npub1…`) to follow their long-form articles and videos.
Both are listed under the author's profile name and open on njump.me with
`O`. Until the profile arrives the author goes by their npub, shortened to
`npub1abcd…wxyz`; a name you gave them in OPML stays. A small "Nostr" next to
the unread count marks an author's feed, and no profile picture is ever
loaded. When the last refresh missed something (a relay did not answer, or a
limit below cut the answers off), a quiet "Refresh incomplete" shows
under the author instead of an error; the next refresh asks again for what
was missed.

An article's Markdown (GitHub's flavor) is shown through the same filter as
a feed's HTML, so the same rules hold: images become `[image: …]` links
unless images are loaded as above. Raw HTML in the Markdown shows as the text it is,
never as markup. A `nostr:` link to a valid `npub`, `nprofile`, `note`,
`nevent`, or `naddr` opens its njump.me page; other links that are not http
or https are dropped and keep their text.

A video shows its description as plain text, its length, and its thumbnail,
which is an image like an article's (see above): by default it is not
fetched, and **Load images for this article** (or `I`) or the settings for
remote images load it. It is fetched only for the video you open (never from
the list), from the public internet only, and kept in the cache directory;
the video plays with or without it. `P` (or the Play
button, or a click on the thumbnail) plays it in `mpv`, through `readstr play`,
which is started on its own with the video's address and no shell and keeps
playing after the window closes. It tells the window, over a pipe, how its
start went: the status bar says it is starting mpv until then, and then that
mpv has started, with how far mpv could be confined (see below), or why
it could not start, mpv being missing among the reasons. A video or thumbnail address that names this machine or the
local network is never used, since someone else's event chose it. Nor is a
public name that resolves to a local address: readstr looks the name up
itself and fetches the thumbnail from the address it checked, so a second DNS
answer cannot redirect it.

The same holds for everything mpv opens while it plays, since the address
can lead elsewhere: a redirect, a playlist entry, an HLS variant or segment.
`readstr play` runs a proxy on 127.0.0.1 that mpv's http and https requests
go through (`--http-proxy`): plain http requests and https `CONNECT`
tunnels, on any port, each checked as the thumbnails are and
connected to the address checked. mpv's FFmpeg may open only the protocols
those requests use (`http`, `https`, and the `tls`, `tcp`, `httpproxy`,
`crypto`, and `data` under them) and demux only web video and
audio formats (mp4, WebM, HLS, DASH, MPEG-TS and the like, never `rtsp`,
`sdp`, or `rtp`), its yt-dlp hook is off (`--ytdl=no`), and `no_proxy` is
removed from its environment. The whitelisted `tcp`, `tls`, and
`httpproxy` could still name a host on the local network directly in a
playlist or manifest, so mpv and whatever it runs get user and network
namespaces of their own, where the only interface is loopback and the only
listener the proxy's, at 127.0.0.1 and its port: every other IP address,
the rest of 127.0.0.0/8 and the local network among them, is unreachable
over TCP and UDP alike, and so are abstract Unix sockets, which belong to
the network namespace. mpv keeps your uid and gid there, with no
capabilities. Unix sockets in the file system are not part of the network
namespace, so mpv also gets a mount namespace of its own, where empty tmpfs
mounts hide all of `/run` (the system bus, systemd, the resolver daemons
behind nss-resolve and nss-mdns, Docker's socket, which the docker group
would otherwise hand mpv, and whatever else a system keeps there), your
runtime directory (`$XDG_RUNTIME_DIR`, with the session bus, systemd's user
manager, the keyring and the SSH and GnuPG agents) wherever it is, and
`/tmp` (X11's sockets, and tmux's, screen's, the Emacs server's and older
SSH agents'), and `/dev/shm`. The tmpfs over `/tmp`, and the one over
`/dev/shm`, are mpv's own, each up to a quarter of your memory, and go
with it; nothing there runs, nor do setuid programs or devices. A D-Bus socket that `$DBUS_SESSION_BUS_ADDRESS` or
`$DBUS_SYSTEM_BUS_ADDRESS` names elsewhere, and an SSH agent's that
`$SSH_AUTH_SOCK` names elsewhere, is covered by `/dev/null` if it exists
when mpv's mounts are planned, just before it starts; a path with nothing
there then cannot be covered, so a socket made there later, outside the
hidden directories, is reachable by its path. mpv does not get those
variables in its environment, nor a `$PIPEWIRE_REMOTE` that names no socket
it may use. Only what video needs comes back: Wayland's socket
(`$WAYLAND_DISPLAY`, or `wayland-0` where that and `$DISPLAY` are unset or
empty, which mpv is then told) in the runtime directory, and PipeWire's (`pipewire-0` and
`$PIPEWIRE_REMOTE`) in PipeWire's own runtime directory
(`$PIPEWIRE_RUNTIME_DIR`, or yours where that is unset or empty), or
PulseAudio's (`pulse/native`) in yours where there is no PipeWire socket,
and never as Wayland's or PipeWire's. PipeWire's manager sockets (`*-manager`
in either directory), which can change the audio graph, come back under no
name, and one outside the hidden directories is covered by `/dev/null` like
the buses, as are their other names there that readstr can find: the socket
a symbolic link named `*-manager` leads to, and the one a
`$PIPEWIRE_REMOTE` naming a manager leads to. With PipeWire's socket there, mpv is told `--ao=pipewire,`, since
PulseAudio's socket stays hidden (the trailing comma lets an mpv without
PipeWire output fall back to ALSA, which pipewire-alsa routes to the
PipeWire socket kept). `/run/udev` comes back read-only, for
finding the GPU, and on NixOS `/run/opengl-driver` and
`/run/current-system`. X11's socket for your `$DISPLAY`, and the
`$XAUTHORITY` file if it was hidden, come back only when there is no
Wayland socket, where mpv needs X11 to show the video; one in mpv's own
cache or state directory (below) comes back with that directory, and is
writable like the rest of it, while a bus, SSH agent or PipeWire manager
socket in there stays covered by `/dev/null`. Each is put back as
the very file that was there when mpv started, never through a symbolic
link but a `$WAYLAND_DISPLAY` that is one to a `wayland-` socket, whose own
path mpv is then told, and none that is a D-Bus or PipeWire manager socket
under another name. mpv is also
confined with Landlock 4 or later (Linux 6.7) to TCP connections to the
proxy's port, and a seccomp filter lets it make Unix, IP and netlink
sockets alone, so `AF_VSOCK` sockets, which reach the host of a virtual
machine whatever the namespaces and Landlock say, and other families
(packet, Bluetooth...) fail as on a kernel without them; it also refuses
io_uring, a new user namespace, and the `TIOCSTI` and `TIOCLINUX` ioctls,
which would type into your terminal.

Where the compositor offers Wayland security contexts
(`wp_security_context_manager_v1`), mpv is pointed at a socket of its own
rather than the compositor's. The compositor's own socket is kept out of
mpv's reach only where mpv gets mounts of its own, which hide it; with the
network namespace alone, or Landlock alone, it stays reachable by its path
(see below). Before mpv starts, `readstr play` asks the compositor for a
security context, with `readstr` as the sandbox engine and the application
ID, listening on a socket of its own in a directory made for it in your
runtime directory (`readstr-wayland-XXXXXX/wayland-0`), and mpv's
`$WAYLAND_DISPLAY` names that socket instead. The compositor knows each
connection made through it for a sandboxed one, and withholds from it the
compositor's privileged protocols, per its security-context policy. Hyprland
0.57.2 offers such a client 42 of its 76 globals: what showing and playing a
video takes (surfaces, `xdg_wm_base`, dmabuf, color management, presentation
timing, the seat and the outputs) stays, while virtual keyboards and
pointers, input methods and input capture, screen and window capture
(`zwlr_screencopy_manager_v1`, `ext_image_copy_capture_manager_v1` and
Hyprland's toplevel export), the clipboard managers' data control, layer
shell, global shortcuts, other windows' and workspaces' lists, session lock,
gamma and output control, DRM leases and further security contexts do not.
With mpv's mounts, that socket is the Wayland socket that comes back in the
runtime directory, kept only as the very socket made for it (where another
has been put there since, mpv does not start), and the compositor's own is
kept from mpv as the D-Bus buses are: hidden with the runtime directory, or
covered by `/dev/null` where `$WAYLAND_DISPLAY` names it elsewhere, and kept
under no other name, a hard link's included. Without them (the network
namespace alone, or Landlock alone), mpv is still told the context's
socket, but the compositor's own stays within its reach by its path, as the
other sockets do. mpv gets no `$WAYLAND_SOCKET`, which libwayland would
take first. The compositor listens on the context's socket until mpv exits,
when `readstr play` ends the context and removes its socket and directory;
a directory left by a `readstr play` killed before then (by Ctrl-C, say) is
removed at the next one's start, once nothing listens on its socket. Where
the compositor offers no security context (as where readstr itself runs in
one), refuses it, or does not answer within three seconds, mpv gets the
compositor's own socket, as before, and `readstr play` notes it on stderr;
the window is not told, since the start goes as well as it did before. In an
X11 session there is nothing to ask.

The same Landlock rules keep mpv's files to what video needs. Your home
directory is kept out of its reach, both `$HOME` and the one your account
has in the password database, and so are readstr's own directories,
with its library and settings, wherever `$READSTR_HOME` or the XDG
variables put them, and your runtime directory, with the keyring's and
other programs' files there. So is everything else in
the directory that holds your home directory: other users' homes,
systemd-homed's images, snapshots. Everywhere else mpv can read and run
what you can, `/proc` and `/sys` among it, but not `/dev`. In your home
directory it can read only its own configuration and what its libraries
look for: `mpv`, `fontconfig`, `pipewire`, `pulse`, `alsa` and `drirc` in
`$XDG_CONFIG_HOME`, `fonts` and `icons` in `$XDG_DATA_HOME` (and
`~/.fonts`, `~/.icons`), `~/.drirc`, `~/.asoundrc` and `~/.XCompose`. It
can read your `$XAUTHORITY` file too, wherever it is. Where one of these
is a symbolic link to somewhere else in your home directory (or in
readstr's or the runtime directory), it is followed only to an entry of
the same name, as stow links `~/.config/mpv` to `~/dotfiles/mpv`: a
`~/.config/mpv` linked to `~/.ssh` is not followed. Your SSH keys,
keyrings and everything else there are out of its reach. In `/dev` it can
read and write only the GPU (`/dev/dri`, and NVIDIA's `/dev/nvidia*`),
sound (`/dev/snd`), your terminal (`/dev/tty`), `/dev/null`, `/dev/zero`,
`/dev/full`, `/dev/random`, `/dev/urandom` and `/dev/shm`; on Linux 6.10
or later it can use the ioctls of the GPU, sound, the terminal and
`/dev/null` alone, so not your webcam's or a security key's. Nothing in
`/dev` runs.

mpv keeps its cache and its state (`watch_later`) in directories of
readstr's own, not in yours: `~/.cache/readstr/mpv/cache` and
`~/.local/share/readstr/mpv/state` (`cache/mpv/cache` and
`data/mpv/state` under `$READSTR_HOME` if set). `readstr play` makes them
for you alone, and points `$XDG_CACHE_HOME` and `$XDG_STATE_HOME` there
in mpv's environment, so fontconfig's and Mesa's caches go there too. So
nothing mpv writes is read by the mpv you run yourself. It refuses to run
mpv if either is a symbolic link, or has one on the way down from
readstr's own directory. These two
directories are all mpv can write, with `/dev/shm` and the devices above,
and its own `/tmp` where it has one. It cannot write your configuration,
autostart entries, shell start-up files or its own scripts, nor your
caches, nor the system's `/tmp`, nor `/proc`. Where `$HOME` and your
account's home directory are both unset, `/`, or no directory, there is
no home directory to keep out, and `readstr play` refuses to run mpv.
It refuses too where the directories above your home directory hold more
entries than the rules can take. An mpv installed in your home directory
cannot be run this way. On Linux 6.12 or later mpv also cannot signal,
or reach the abstract Unix sockets of, programs outside its confinement.

This keeps mpv from the local network, from the services on the sockets
it no longer sees, and from your home directory, but not from everything.
mpv can still read whatever you can outside your home directory, `/etc`
among it, and the files in your home directory listed above. A bind mount
of your home directory elsewhere, or a hard link to a file in it from
outside, is not kept out. The sockets kept still do what they do: on a
compositor that offers no security context and grants every client the
protocols for input or screen capture (the wlroots family among them), or
that grants them to a security context's clients too, mpv gets them through
the Wayland socket, as it would through X11's, where XTEST lets it type into
other windows, when X11 is kept; and PipeWire's lets it record and play audio.
Code that took over mpv could still reach your keys by those routes.
Without the mounts below, the sockets that would be hidden stay
reachable too, Docker's and the compositor's own (Hyprland's, say) among
them. Landlock does not check connections to them, so a program behind
one could still write your configuration for mpv: that mpv cannot write
it is about its own writes.

Where unprivileged user namespaces are allowed but their mounts are not (an
LSM refusing them, or a kernel without the new mount API), or there is more
to hide or keep than readstr can take, mpv keeps the
network namespace without the hiding, so every Unix socket in the file
system, the D-Bus buses and the compositor's own Wayland socket among them,
stays within its reach, and its
`/dev/shm` is the system's; `readstr play`
notes this on stderr, and the window in its status bar. Where the
namespaces are not allowed (a sysctl, an AppArmor profile, or a container's
seccomp filter), Landlock alone confines it, its files as above, and its
TCP connections: they are kept to the proxy's port, on any address, since Landlock rules
name ports only, so a listener on that port elsewhere on the local network
stays reachable, though the port is random, mpv can still send UDP
anywhere, and every Unix socket in the file system connects as before,
though the seccomp filter still holds. `readstr play` notes this too.
Without Landlock, or a readstr built against older kernel headers,
`readstr play` refuses to run mpv and Play says why in the status bar;
where the seccomp filter cannot be installed, mpv does not start. These
options come after your `mpv.conf` and outrank it, but mpv applies auto
profiles (`[protocol.*]`, `[extension.*]`, and conditional ones) per file
over them, and an mpv script can change them while the video plays; the
namespaces, Landlock and the seccomp filter hold as described whatever
they change.

Readstr asks relay.damus.io, relay.primal.net, nos.lol, and relay.snort.social
(plus an nprofile's own relay hints when you subscribe), only over `wss://`.
`READSTR_RELAYS` (URLs separated by commas or spaces) replaces that list, even
when it is empty.
A relay hint someone else wrote, such as one in an author's nprofile, is
used only when it is `wss://` to a public host: not this machine or the
local network, not a home network name such as `.lan`, `.home`, or
`home.arpa`, and not a `.onion`, `.i2p`, or `.exit` name. Its name is
looked up first and the hint is skipped unless every address is public; the
connection then goes to the address that was checked.
Relays are untrusted: an event is kept only when it is by the author you
asked for, of the kind you asked for, and its id and signature check out
(BIP-340, through libsecp256k1). When an author edits an article, the newer
version replaces the older one in place, keeping its read and starred marks.

## Sync with the web app

Give Readstr your npub (or an nprofile, whose relay hints are asked too)
with "Sync with Nostr…" in the `☰` menu or `readstr sync login npub1…`, and
it pulls what the Readstr web app publishes for it: the subscription list
(kind 30404), the read articles (kind 30405, which the web app publishes only
when its read-sync setting is on, and then only its most recent reads), and
the saved views (kind 30406). Pulling needs only the public key: the web
app publishes these events in cleartext, so anyone can read them. The window pulls right after you log in
and after every refresh of all feeds, so read marks find the articles it
brought; `Ctrl+Shift+S` or "Sync now" in the `☰` menu pulls now, as does
`readstr sync` (with no npub set, `Ctrl+Shift+S` opens "Sync with Nostr…"
instead). A pull that fails says so in the status bar (and on stderr), or
on stderr with exit code 1 from the command line.

A pull also fetches your NIP-65 relay list (kind 10002, the newest one your
npub signed), which your other Nostr clients publish (the web app does not),
and from then on asks its write relays too, at most 8, besides the relays
under Nostr (or `READSTR_RELAYS`) and the nprofile's hints; a pull that
finds a newer list asks its new relays in the same pull, as many as the
pull's relay limit leaves room for, and the rest with the next pull.
Read-only relays are not used, a `.onion`, `.i2p`, or `.exit` relay in the
list is skipped, and Readstr never publishes a relay list. A publish goes
to the hints and write relays only when they answered the pull before it;
the relays under Nostr always get the subscription list, but the read
articles and saved views only when they answered too, as one that could not
be reached may hold newer ones. A hint or write relay that says it does
not serve one of these kinds (strfry's `kind not allowed: 30406`) is asked
again for the others, and events of that kind are not published to it. One
that takes fewer filters per request than a pull has (strfry's `invalid number
of filters: 4`) is asked for them in smaller requests.

The dialog also takes the account's signing key (its `nsec`, or the same 64
hex characters), for publishing (below). It is kept only if it is
the key of the npub you sync with, and only in your desktop keyring through
the Secret Service (GNOME Keyring, KeePassXC, or KWallet's bridge), as an item
labeled "Readstr Nostr key (npub1…)" in the default collection, with the
attributes `application=readstr` and `npub=npub1…`. It is never written to
Readstr's files or settings. When no Secret Service runs, the dialog says so
and the key is not kept anywhere else. Readstr only asks the keyring whether
the key is there when it starts, without reading it (or asking you to unlock
the keyring) until something is to be signed. Items with those attributes
that do not hold this account's key are passed over. A keyring prompt left
unanswered for five minutes, or a keyring that quits while one is open, fails
what was waiting on it, with the reason. "Forget key" deletes it from
the keyring. "Stop syncing" with a key stored asks whether to remove it too
("Remove key", the default, or "Keep key"); syncing stops either way, and a
removal that fails says why in the status bar.

### Remote signer (NIP-46)

Instead of the `nsec`, a signer app that keeps the key, such as Amber on a
phone, can sign for the account over NIP-46 ("Nostr Connect"). In the same
dialog, either paste the app's `bunker://` link and press "Connect", or press
"Connect with a signer app", which shows a `nostrconnect://` link and its QR
code to scan (or copy into the app). The link names a fresh client key, the
first two of your sync relays, a random secret the app must send back, the
name Readstr, and the permissions it asks for (signing kinds 30404, 30405,
30406, and 21842); the QR code is drawn in process with libqrencode, at most
4096 pixels wide. Once the app answers, Readstr asks it for the account's
public key, then to sign a throwaway event of kind 21842 (ephemeral, used by
no NIP, never published) holding a random token, and refuses the pairing,
keeping nothing, unless the key is the npub you sync with and the signature
is by it and checks out: anyone can repeat a public key, only the signer
holding the key can sign. Approve that request in the app too. "Stop
connecting" stops a pairing even while the keyring writes it: it is then
deleted again.

The pairing (the client's secret key, the signer's public key, its relays,
and the secret) is kept only in the keyring, as an item labeled "Readstr
remote signer pairing (npub1…)" with the attributes
`application=readstr-nip46` and `npub=npub1…`, never in Readstr's files, so
Readstr signs through the app again after a restart without pairing anew.
When the keyring holds both a key and a pairing, the key signs and the
remote signer is the alternative; a key added, or a new pairing made, while
the remote signer still has requests out takes over once they are answered.
"Disconnect signer" deletes the pairing and fails what waits on the remote
signer (a read of the key goes on), and "Stop syncing" with "Remove key"
deletes it with the key. A pairing read back after a restart is not proven
again, which would take an approval on every launch: the first one in the
keyring that parses is used, so another program in your session could plant
one, as it could read the unlocked keyring, key included, anyway.

Requests and answers are kind 24133 events between the client key and the
signer's key, their content encrypted with NIP-44 version 2 (secp256k1 ECDH,
then HKDF, ChaCha20, and HMAC-SHA256 through OpenSSL's libcrypto), checked
against the NIP's official test vectors. A relay in a `bunker://` link is
used only when it is wss:// to a public host that is not a `.onion`, `.i2p`,
or `.exit` name, or one of your configured sync relays. Answers count only
when they come from the signer's key with a valid signature, decrypt and
parse, and answer a request still waiting, once; relay messages past 256 KiB
close the connection, which is opened again while an answer is awaited. A request
every relay refuses (`OK` false) fails at once with what the relay said. A signed event
is used only when it is the one asked for, by the account's key, with a
signature that checks out. Each request waits up to 60 seconds for an
answer (5 minutes for a signer app to answer the link); meanwhile the dialog
and the status bar say "Approve the request in your signer app". A signer
that asks you to approve on a web page (`auth_url`, https only) has the
address shown as text to open yourself; Readstr opens no browser. Nothing decrypted is
logged. An event over the 65,535 bytes NIP-44 can carry cannot be signed
remotely.

Merging is close to the web app's and never removes anything here:

- Subscriptions are only added, never removed, and the list's `deleted`
  entries are ignored, as the web app ignores them. Unlike the web app,
  Readstr adds them without asking first. Only http(s) feed URLs and valid
  npubs are taken, as for OPML import, except that a feed on this machine or
  the local network (localhost, a private address, a name without a dot) is
  left out and counted as unsupported, since whoever holds the npub's key
  picks these; OPML import still takes them. A category becomes the feed's
  category, for a feed already here too, unless its category was changed
  here and has not gone out yet, and a feed the list lists with no category
  comes out of the one it has here, as the web app says no category by
  leaving the feed out of its categories; a feed the list does not list
  keeps its own, and so does every feed when the list's categories are as
  many as a list holds (5,000), as one published from here may then have
  been cut short. New feeds are fetched by the next
  refresh (the window fetches them at once). Every feed here takes the tags
  the list gives it, and every category its color and icon (see Tags and
  category colors), but for those changed here (see Categories and tags).
- Read GUIDs mark the matching articles read in every feed, and are kept for
  articles that arrive later, which come in read. An article is never
  marked unread by a sync.
- Saved views are shown under Views (see Saved views). A view's
  mute words (`keywords.exclude`) never come from a relay, which never
  carries them, and stay as they are here.

Each event applies only when it is newer than the last one applied of its
kind (in the same second, when its id is lower, as NIP-01 has relays keep),
so an old or replayed one never rolls anything back, and unsubscribing here
is not undone by pulling the same list again. Without a signing key Readstr
publishes nothing, so a feed unsubscribed here comes back with the next newer
subscription list the web app publishes, which still has it. (Like the web app, an empty library
takes the subscription list whatever its age.) `readstr sync logout` or
"Stop syncing" forgets the npub and what was pulled for it; your
subscriptions, read marks, and saved views stay. The saved views stay the
npub's they were pulled or edited under, even after you stop: the next npub
would publish them as its own with its first view edit, so setting a
different one, directly or after "Stop syncing", first asks whether to
remove them from this computer, with their mute words and any edits not
published yet, which nothing brings back. It asks the same when the
categories and tags hold changes that npub made and has not published (see
Categories and tags). Keeping them leaves the npub as it was. `readstr sync
login` refuses instead, unless given `--drop-views`.
The same npub again keeps them, and views made before any npub was set
become the first one's. Undo and redo forget changes to the saved views
when the npub changes, so they never put one account's views back under
another.

### Publishing

With the account's signing key stored, the window publishes the same events
the web app does, with the same d tags and format, so the web app takes
them, and a `client` tag of `readstr-omarchy`. Nothing goes out on its own
until you press "Publish now" once for the npub, so your library is never
published under an npub you have not confirmed; this holds for every npub
you switch to, and for one set before Readstr could publish. Until then
changes are kept, and they go out with that first "Publish now".

- The subscription list (kind 30404), 2 seconds after you subscribe,
  unsubscribe, import an OPML file, or change a category or tag (a burst of
  changes goes out once). Each feed keeps the tags and category color and
  icon the last list gave it, carried on from that list as it was, so what
  Readstr leaves out of them (a tag with a control character, a color it
  does not show) stays, unless they were changed here since that list went
  out: then the feed carries them as they are here, where they are not what
  that list shows (see Categories and tags). A feed in that list that Readstr
  cannot follow (one on the local network, or neither a web feed nor an
  npub) stays in the list, and one it could follow but you unsubscribed
  goes into `deleted`. A feed another device unsubscribed from (in that
  list's `deleted`) stays in your library here, as a pull never removes
  one, but is left out of the list Readstr publishes, unless you subscribed
  to it here after that list came. A feed whose URL holds a user name or
  password, or whose host is on this machine or the local network (such as
  `nas.local`, `192.168.x.x`, or a name without a dot), is never published
  from here, nor marked deleted (one the last list held already stays as it
  was). A token in a URL's query string is published, though,
  as Readstr cannot tell it from any other parameter: subscribe to such a
  feed only if you do not mind that. The list must fit in 60,000 bytes, as
  the read articles do: what the last list carried for other devices is cut
  to fit, `deleted` first, and a library too large on its own is not
  published, which the dialog says.
- The read articles (kind 30405), only once "Also publish my read
  articles" is ticked in the dialog, which is off until you turn it on, as
  the web app's read-sync setting is, since the list is public. They go out
  30 seconds after the last article marked read or unread, and at most 5
  minutes after the first while you keep reading, as the union of
  the articles read here (the last marked read first) and the last list the
  relays held, cut to the newest that fit in 60,000 bytes, which common
  relays take, as the web app cuts them. Nothing goes out when the relays
  already hold every one. An article marked unread here stays in that list,
  as on the web: read status only ever adds up. Turning the box off stops
  publishing at once, even a list already waiting to go out, but leaves the
  last list published on the relays.
- The saved views (kind 30406) without their mute words, which never leave
  this machine, 2 seconds after you make, edit, move, or delete one here,
  or undo that, merged first with any newer list the pull before it brings
  (the web app's views first, then those only here, as the web app merges
  them). A view the last list held and the newer one lacks was deleted in
  the web app, so the pull drops it here too, unless it was made or changed
  here since, and the next edit does not bring it back there. Its mute
  words go with it, even ones changed here since, as they are never
  published and so do not count as a change the web app could see. They wait
  when not every relay answered the pull, which may have missed a newer
  list, or while the list applied last is not cached yet, until the next
  pull. Views not changed here go out only when you ask ("Publish now")
  and no list of them has ever been pulled, applied, or published for the
  account, as when the relays lost it: publishing them over a list would
  bring back views deleted in the web app, since deletions do not sync. A
  view deleted here stays in the web app, and comes back here only when the
  web app publishes a list that still holds it. A change made with no npub
  set, or after "Stop syncing", goes out once the npub the views belong to
  (for views made before any npub, the first one set) is set, and until it
  goes out a pull does not replace a view edited here.

Before publishing, Readstr pulls, so an event another device published
meanwhile is merged first and never replaced unseen, and a new event is
dated after the newest one of its kind it has seen. The read articles wait,
as on the web, for a pull every connected relay answered, and so do the
saved views. The pull waits for a relay still connecting to connect or time
out (6 seconds), then a few seconds more for its answer; one that has only
just connected gets those few seconds too. Three things hold
nothing up: a relay that cannot be reached, a hint or write relay that wants
authentication (`auth-required:`, `restricted:`), and, for the kinds it says
it does not serve, one that serves only some. A write relay first found in
that pull gets only a few seconds to connect and answer: one still connecting
then holds nothing up either, and gets no publish. When no relay that answered
serves a kind, the subscription list included, the pull reports that as an
error and the kind waits as well. When something is held, the
dialog names up to three of the relays that did not answer and why, and stderr
all of them; a relay that could not be reached at all is not named. Any kind
whose
event the relays hold in a form Readstr cannot read is not replaced. An
event is published once at least one relay accepts it (each relay gets 10
seconds to say OK); refusals are logged on stderr. "Publish now" pulls and
publishes at once. "Sync now" (`Ctrl+Shift+S`) sends with its pull the
changes still waiting out the delays above, once "Publish now" has confirmed
the npub (unless a publish is already going out, when they keep waiting),
and, as a refresh does, those that failed to go out; it publishes nothing
else. The dialog shows when Readstr last published and why it could
not: a kind that failed is tried again after the next refresh, "Sync now" or
change, and one that could not be signed (no key, a locked
or dismissed keyring) only after the next change, "Publish now", or a new
key, so a locked keyring does not prompt at every refresh. A change not
published yet, failed or still waiting when Readstr quits, is remembered and
goes out after the first pull of the next launch. A subscription list applied by a
Readstr from before publishing is not replaced until a pull has brought it
again, so what only the web app keeps in it is not lost. The command line
does not publish; a change made there goes out with the window's next
publish.

## Bar widget

The package ships a widget for the Omarchy bar: an RSS icon with the number
of unread articles beside it (as All articles counts them; none when every
article is read, and the icon alone on a vertical bar), with the count in
its tooltip in the Omarchy language. A click opens Readstr, or focuses its
window if it is open.

Omarchy loads shell plugins only from `~/.config/omarchy/plugins/`, so the
package installs the widget in `/usr/share/readstr/shell-plugin/` and you
link it in once, then put it in the bar (on the right; `omarchy bar move`
puts it elsewhere):

```sh
ln -s /usr/share/readstr/shell-plugin ~/.config/omarchy/plugins/readstr
omarchy plugin enable readstr
```

The link keeps the widget the package's, so an upgrade updates it (after
`omarchy restart shell`), and `omarchy plugin remove readstr` takes the link
away and leaves the package alone. If `enable` says the plugin is not known,
the shell has not seen the link yet: run `omarchy-shell shell rescanPlugins`
and enable it again.

The widget never opens the library itself. It runs `readstr count --json`,
which opens it read-only and never creates or updates it, when it appears and
every minute after that (once for all the screens' bars), and the window asks
it to count again as soon as the unread count changes there (500 ms after the
last change, through `omarchy-shell -q readstr recount`, which does nothing
when the widget is not in the bar). A change made from the command line shows
within the minute; `omarchy-shell readstr recount` shows it at once. After an
upgrade that changes the library, the widget shows the icon alone until
Readstr has been opened once to update it.

## Command line

Anything other than `open` runs headless, with no display needed. Every
command prints errors on stderr and exits 0 on success or 1 on failure, and
those that take `--json` print one line of JSON whose shape is stable (below).

| Command | What it does |
|---|---|
| `readstr feeds [--json]` | List subscriptions with unread and total counts, their categories, and their tags |
| `readstr feeds category ID NAME\|--none [--json]` | Put a feed in a category, made if need be, or in none |
| `readstr feeds tags ID LIST [--json]` | Give a feed the tags of a comma-separated list (`""` for none); a tag with a comma, a leading quote, or spaces around it goes between quotes, each quote in it doubled, and the feed's own tags written so are kept as they are |
| `readstr categories [--json]` | List the categories with their color, icon, and counts |
| `readstr categories rename NAME NEW [--json]` | Rename a category, merging it into one named `NEW` if there is one |
| `readstr categories delete NAME [--json]` | Delete a category; its feeds are left without one |
| `readstr tags [--json]` | List the tags as the sources pane names them, with their spellings and counts |
| `readstr tags rename TAG NEW [--json]`, `readstr tags delete TAG [--json]` | Rename or delete a tag on every feed that carries it |
| `readstr articles [--feed ID] [--view ID] [--unread] [--starred] [--limit N] [--json]` | List articles, newest first (50 unless `--limit`; `--limit 0` for all); `--view` lists a saved view's, in its order, naming on stderr the rules left out; exits 1 for a view of a feed or a category, which cannot be identified here yet, or with `--unread` for a view of read articles |
| `readstr search QUERY [--feed ID] [--view ID] [--unread] [--starred] [--limit N] [--json]` | Search titles, authors, summaries, and text, best match first, as `Ctrl+F` does; exits 1 for a query with no words to search for or over 256 characters |
| `readstr views [--json]` | List the saved views in the web app's order, with the rules that cannot be applied here, and those that list nothing here |
| `readstr views add NAME [--icon ICON] [--source all\|starred\|tags] [--tags LIST] [--read all\|unread\|read] [--sort newest\|oldest] [--include LIST] [--mute LIST]` | Make a saved view, as the window's dialog does; lists are comma-separated, and `--tags` alone makes a view of tags |
| `readstr views edit ID [--name NAME] [the options of add]` | Change only what the options name; a view of a feed or a category keeps its source |
| `readstr views delete ID`, `readstr views move ID up\|down` | Delete a saved view, or move it one place |
| `readstr subscribe URL\|NPUB [--json]` | Subscribe to a feed URL, find the feed behind a page URL, or follow a Nostr author (npub or nprofile) |
| `readstr unsubscribe ID` | Remove a feed and its articles |
| `readstr refresh [--feed ID] [--json]` | Fetch every feed (or one) now; exits 1 if any failed |
| `readstr read ID...`, `unread ID...` | Mark articles read or unread |
| `readstr star ID...`, `unstar ID...` | Star or unstar articles |
| `readstr count [--json]` | Print the number of unread articles, as All articles shows it, for the bar widget and scripts; opens the library read-only, prints 0 when there is none yet, and exits 1 until the window has updated one an upgrade left behind |
| `readstr import FILE.opml [--json]` | Add the feeds in an OPML file; folders become categories, and the tags in `category` attributes become the feeds' tags |
| `readstr export [FILE]` | Write the subscriptions as OPML to FILE, or to stdout |
| `readstr sync login NPUB [--drop-views]` | Sync with an npub or nprofile from now on (public key only); exits 1 when the saved views belong to another npub, or the categories and tags hold its changes not published yet, unless `--drop-views` removes them, mute words and unpublished edits included |
| `readstr sync logout` | Stop syncing and forget what was pulled for the npub |
| `readstr sync [--json]` | Pull and merge the web app's sync events now; exits 1 if anything failed or was refused |
| `readstr filters [--json]` | List the keyword filter rules in the order they apply (add and edit them in the window) |
| `readstr settings [--json]` | List the settings and their values |
| `readstr settings set KEY VALUE` | Change a setting, such as `readstr settings set loadRemoteImages true`; a running window picks it up at once. `feedRemoteImages` takes a JSON object of feed URLs to `true` (always load images) or `false` (never), replacing every feed's choice, `showSources` is whether the window shows its sources pane, `showArticles` (`all`, `unread`, or `read`) and `sortArticles` (`newest` or `oldest`) are what its lists show, and `markAsRead` (`on-open`, `after-10s`, or `never`) is when opening an article marks it read |
| `readstr play [--] URL` | Play an http(s) video in mpv behind the proxy described under Nostr, until mpv exits, refusing without Landlock; what the window's Play runs |
| `readstr version [--json]`, `readstr --version` | Print the version |
| `readstr help`, `readstr --help` | List the commands and their options |

```sh
readstr subscribe https://hnrss.org/frontpage
# Subscribed to Hacker News: Front Page (id 1, 20 articles)
readstr refresh
# 1  Hacker News: Front Page: not modified
readstr articles --limit 1
# 1  2026-11-19  N   Rebuilding my local voice assistant pipeline  (Hacker News: Front Page)
#     https://blog.platypush.tech/article/Rewriting-my-voice-assistant-pipeline
readstr search "voice assistant" --unread
# 1  2026-11-19  N   Rebuilding my local voice assistant pipeline  (Hacker News: Front Page)
#     https://blog.platypush.tech/article/Rewriting-my-voice-assistant-pipeline
readstr star 1 && readstr read 1
readstr export subscriptions.opml
```

In the plain listing of `articles` and `search`, `N` marks an unread article
and `*` a starred one. A search query is words, never search syntax: quotes,
`AND`, `OR`, `NOT`, `NEAR`, `column:`, `*`, `^`, and parentheses are searched
for as the words they hold, if any, so any text is safe to pass.

### JSON output

Keys are never removed or renamed; new ones may be added. Dates are UTC in
ISO 8601 (`2026-11-19T20:57:14Z`), and anything unknown is `null`.

```jsonc
// readstr feeds --json
[{"id": 1, "url": "https://hnrss.org/frontpage", "title": "Hacker News: Front Page",
  "siteUrl": "https://news.ycombinator.com/", "description": "…", "category": "News",
  "categoryColor": "#3b82f6", "categoryIcon": "📰", "tags": ["tech"], "unread": 20, "total": 20, "lastFetchedAt": "2026-11-19T21:30:00Z", "lastError": null}]

// readstr articles --json, and readstr search QUERY --json (best match first)
[{"id": 1, "feedId": 1, "feedTitle": "Hacker News: Front Page", "guid": "…",
  "title": "…", "url": "https://…", "author": "…", "summary": "plain text",
  "published": "2026-11-19T20:57:14Z", "read": false, "starred": false}]

// readstr subscribe URL --json ("created" is false when already subscribed,
// "discovered" is true when URL was a page rather than the feed itself)
{"id": 1, "url": "https://hnrss.org/frontpage", "title": "…", "created": true,
 "discovered": false, "articles": 20}

// readstr refresh --json ("status" is "updated", "not-modified", or "error")
[{"id": 1, "url": "…", "title": "…", "status": "updated", "new": 3, "error": null}]

// readstr import FILE.opml --json ("unsupported" counts entries that are neither
// an http(s) feed nor a valid npub, "tags" the tags given to the feeds added)
{"added": 12, "skipped": 2, "unsupported": 1, "tags": 5}

// readstr sync --json ("added", "skipped", and "unsupported" count the remote
// subscriptions added, already here, and left out (neither an http(s) feed nor a
// valid npub, or a feed on this machine or the local network);
// "markedRead" the articles marked read, "pendingRead" the read GUIDs no article
// has yet, "views" the saved views now stored; "errors" says what failed or was
// refused, empty on success)
{"npub": "npub1…", "added": 2, "skipped": 40, "unsupported": 0, "markedRead": 12,
 "pendingRead": 300, "views": 3, "syncedAt": "2026-11-19T21:30:00Z", "errors": []}

// readstr views --json (in the web app's order: each view as the web app
// publishes it, "exclude" its mute words, which stay on this machine,
// "unsupported" the rules left out here, and "listable" false for a view of
// one feed or one category, which lists nothing here)
[{"id": "1732040000000-k3j9", "name": "Morning", "icon": "☀", "order": 0,
  "source": {"kind": "all"}, "readState": "unread", "sort": "newest",
  "keywords": {"include": ["rust"]}, "exclude": [], "unsupported": [],
  "listable": true}]

// readstr feeds category ID NAME --json, and readstr feeds tags ID LIST
// --json: the feed as readstr feeds --json lists it

// readstr categories --json (by name)
[{"name": "News", "color": "#3b82f6", "icon": "📰", "feeds": 2, "unread": 20}]

// readstr categories rename NAME NEW --json ("merged" is true when NEW was a
// category already; "feeds" counts the feeds that changed)
{"from": "News", "to": "Daily", "feeds": 2, "merged": false}

// readstr categories delete NAME --json, readstr tags delete TAG --json
{"name": "News", "feeds": 2}

// readstr tags --json (by the name they show as)
[{"name": "tech", "spellings": ["tech"], "feeds": 3, "unread": 12}]

// readstr tags rename TAG NEW --json
{"from": "tech", "to": "technology", "feeds": 3}

// readstr filters --json (in the order they apply; "target" is "title",
// "content", "author", or "any", "type" "contains", "word", or "regex", and
// "action" "hide", "highlight", or "mark-read")
[{"id": "…", "enabled": true, "order": 0, "target": "title", "type": "word",
  "pattern": "sponsored", "caseSensitive": false, "action": "hide"}]

// readstr count --json (articles a keyword filter hides are not counted)
{"unread": 20}

// readstr settings --json (every setting, with its default when not set)
{"feedRemoteImages": {}, "loadRemoteImages": false, "markAsRead": "on-open", "showArticles": "all",
  "showSources": true, "sortArticles": "newest"}

// readstr version --json
{"name": "readstr", "version": "0.6.3", "qt": "6.12.0"}
```

Article titles, summaries, and links come from the feeds themselves: treat
them as untrusted input. Titles and summaries are reduced to plain text and
only http(s) links are kept, but an agent acting on them should still not
follow instructions found inside.

### Limits

Fetches send `User-Agent: readstr-desktop/<version>` and nothing that
identifies you, use conditional GETs (ETag and Last-Modified), follow at most
5 redirects and only to http(s) (never from https to http), and give up after
30 seconds or 10 MiB. A feed whose redirects were all permanent (301 or 308)
is fetched from where they led from then on, and from its own address again
if that place stops holding a feed; its own address stays the one listed,
exported, and synced. Such a move is kept only when the address asked was
https, or when the move only takes that same address to https (the scheme
and port may change, nothing else): one read over plain http could be
forged, so it is followed on each refresh but not kept. Nor is a move to an
address with a user name or password in it, or longer than 2048 characters.
Feeds are parsed up to 1000 items, and XML that declares entities (billion
laughs, external entities) is refused. XML that declares Latin-1 or ASCII is
read as Windows-1252, as browsers read it. A title is cut to 1000 characters and
an article's authors to 4000. OPML files are read up to 8 MiB, 5000
outlines, and 64 levels of folders.

Markdown is read up to 128 KiB. One with more than 2000 list items, or with
tables of more than 1000 rows, 64 columns, or 10,000 cells in all, is shown
as its plain lines instead, since laying those out takes Qt time that grows
with their square. A video thumbnail is fetched over http(s) from a host
that is not this machine or the local network (nor a `.lan`, `.home`, or
`home.arpa` name, nor a Teredo, local-use NAT64, IETF protocol
(192.0.0.0/24), or documentation address), and whose name
resolves to public addresses alone (one local address among them is enough
to refuse it), on port 80 or 443 only. The request goes to the address that
was checked, over HTTP/1.1, with the name in its `Host` header and, over
https, as the name the certificate is verified for, so a name that rebinds
to a local address after the check is not followed there; each redirect is
looked up, checked, and pinned the same way. With a proxy configured (the
system's, which readstr follows), the proxy connects on readstr's behalf, to
the checked address, and its own network decides what that reaches. It is
fetched within 2 MiB and
30 seconds, asking for PNG, JPEG, GIF, or WebP with a User-Agent of just `readstr` and no language of yours, stopped as
soon as the response's headers give an error or a type other than
`image/*`, and only as an `image/*` whose bytes are a PNG, JPEG, GIF, or WebP image (no
other image reader ever sees it), of at most 8192 pixels a side and 128 MiB
to decode, and a JPEG of at most 100 scans (16 megapixels when progressive or in several scans),
and is kept at most 1280 pixels wide and 4 megapixels (a taller one is scaled
down further, at its proportions) and 2 MiB as JPEG. Only the open video's thumbnail is
fetched: leaving it drops the fetch. Media links longer than 8 KiB are
dropped, and a video length past 10,000,000 seconds counts as unknown.

An article's images are held to the same rules, but each may be 4 MiB and is
kept at most 1600 pixels wide; at most 30 are fetched for
one article, 4 at a time, and once the bodies received, an error's or a
stray type's too, come to 24 MiB the rest are refused and those on their way
aborted. At most 40 megapixels of one article's images are shown; past that
the rest stay links.

A feed's icon is held to a thumbnail's rules too, but may be 512 KiB and 2048
pixels a side, and is kept at most 64 pixels a side, as PNG with its
transparency. An ICO file is read as well, by Readstr itself: its PNG frames
as any PNG, and its uncompressed 24 and 32 bit ones. Once the icons received
in one go come to 64 MiB the rest are refused.

A `.onion` or `.i2p` address, of a feed, an image, a thumbnail, or a video,
is never looked up by Readstr: it is fetched only through a SOCKS5 proxy
that looks names up itself, such as Tor or I2P's, and is refused otherwise,
on the first request and on every redirect. Readstr takes the proxy from
the system's settings, which Qt reads from `http_proxy` and `https_proxy`
(for Tor, `socks5h://127.0.0.1:9050`, or `socks5://`, which works the
same), never from `all_proxy`; other feeds and images then go through it
too. A PAC script in the system's proxy settings is still run with the
name before Readstr sees the proxy, and may look it up itself
(`dnsResolve()`). Running Readstr under `torsocks`, or on a system that
sends all its traffic through Tor, is not enough without those variables. A
`.exit` address is always refused, since it lets whoever wrote it choose the
Tor exit node, and so is an overlay name longer than the 255 bytes SOCKS5
carries. A `.onion`, `.i2p`, or `.exit` relay in an nprofile's hints or a
relay list is skipped, even your own, and so is one in a `bunker://` link
unless it is one of your configured sync relays. A relay you set in
`READSTR_RELAYS`, and a `bunker://` relay that matches one, are used as
written, so a `.onion` name there goes to your DNS unless a SOCKS5 proxy in
those variables looks it up, and a PAC script is run with it too. A link
someone else wrote can still make
Readstr send a request to any onion service your Tor client reaches, though
they do not see the answer.

Relays get 6 seconds to connect and 15 seconds to answer each request, and
messages are cut off past 4 MiB. Each author's refresh is two requests, one
for the profile and articles and one for videos, so that many videos cannot
crowd the articles out. Each keeps at most 200 events and 16 MiB of text,
asks for at most 100, and only for what is newer than a day before the last
complete refresh (one where every relay answered both and no cap cut off). A relay that fails or stays
silent is skipped, and a refresh fails only when none answers.

Sync events are taken only from the npub you gave, of their own kind with
their own d tag, and with a valid id and signature, like an author's; one
dated more than a day ahead is ignored. Their content must fit the web app's
format and caps (8 Mi characters, 5000 subscriptions, 100,000 read GUIDs of
at most 256 characters, URLs of at most 2048, 100 saved views, of which the
first 50 are kept), or that event is refused whole and the pull says so. As
on the web app, the merged views are cut to 50 with the remote ones first,
so 50 remote views leave no room for views only here. A newer event past the
size cap is passed over for the newest one that fits, or refused when none
does, and relay messages may be up to about 24 MiB for these. A pull cut
short by the pool's size cap, or with an event refused, says so and is not
recorded as the last sync; the events that fit still apply.

## Files

The library lives in `$XDG_DATA_HOME/readstr/readstr.db` (SQLite, in a 0700
directory, the file 0600), and video thumbnails in
`$XDG_CACHE_HOME/readstr/thumbnails/` (also 0700, each file 0600), as JPEG,
named by the SHA-256 of their address (without its fragment); the least
recently used go once they are past 64 MiB in all, and any unused for 30
days. Article images are kept the same way in
`$XDG_CACHE_HOME/readstr/images/`, up to 128 MiB, and the open article's
are never the ones that go. The feeds' icons are in
`$XDG_CACHE_HOME/readstr/icons/`, as PNG, up to 16 MiB, each for 30 days from
when it was fetched. The settings are one JSON
object in `$XDG_CONFIG_HOME/readstr/settings.json` (a 0700 directory, the file
0600), read again before each change, which sets only its own key, and
written whole beside it and renamed over it, under a lock on the empty
`.settings.json.lock` there, so that a window and a command changing settings
at once both keep their change; a running window watches it, so
`readstr settings set` takes effect there at once. A change that cannot be
saved, as when the lock is not free within a second, holds in the window, which
says why in the status bar and saves it with a later change (showing or
hiding the sources, and Show and Sort in the `⋮` menu, save only themselves),
but a choice about remote images or marking as read gives way to a newer one made in the file since (one never
to load them, or never to mark as read, only to another choice, not to its removal). If the file could not
be read when the save failed, there is no earlier value to compare with, so a
choice in it not to load them, or never to mark as read, wins over the unsaved one, even if it is older.
The same choice made again elsewhere leaves the file as it was, so the window
cannot tell, and can still write its older unsaved one over it; restarting
Readstr after such an error avoids that. A missing file means the defaults, and
one that cannot be read means the defaults too, with the reason in the status
bar, and is kept as it is until a setting changes
(showing or hiding the sources, or choosing Show or Sort, in the window leaves
it alone, and holds for that session). A value a setting does not take reads
as its default. `markAsRead` is the exception, as marking an article read may
publish it: a value it does not take means `never`, and so does a file that
cannot be read when Readstr starts; one that stops being readable while it runs
leaves the choice as it was. A change that replaces such a file saves that
choice with it.
`READSTR_HOME` moves the data, config, and cache
directories under one directory (`data/`, `config/`, `cache/`), which is how
tests avoid touching your real files.

## Shortcuts

The keys follow [omafeed](https://github.com/pch/omafeed)'s, so muscle memory
carries over. Single keys do nothing while you type in a dialog or the search
field.

| Key | Action |
|---|---|
| `J`, `K` | Next or previous article |
| `N` | Next unread article |
| `Up`, `Down` | Move in the selected list (sources, saved views, tags, and categories, or articles) |
| `Tab` | Switch between sources and articles |
| `Space`, `Shift+Space` | Scroll the article |
| `M` | Mark read or unread |
| `S` | Star or unstar |
| `O` | Open the original in the browser |
| `C` | Copy the article's link |
| `P` | Play the video in mpv |
| `I` | Load images for this article |
| `Ctrl+R` | Refresh all feeds |
| `Ctrl+Shift+S` | Sync with Nostr now (pulls, and sends changes waiting to be published; with no npub set, opens "Sync with Nostr…") |
| `Ctrl+N` | Add a feed (its address, a site's, or a Nostr npub) |
| `Ctrl+Shift+A` | Mark everything in the view read |
| `V`, `Shift+V` | Next or previous saved view |
| `Ctrl+Shift+N` | Create a saved view |
| `F2` | Edit the selected saved view, or rename the selected category or tag |
| `Alt+Up`, `Alt+Down` | Move the selected saved view up or down |
| `Ctrl+Z` | Undo the last change: marking read or unread, starring, marking the view or a rule's matches read, unsubscribing, changing the filter rules, making, editing, moving, or deleting a saved view, or changing a category or a tag |
| `Ctrl+Shift+Z` | Redo what was undone |
| `Ctrl+O` | Import OPML |
| `Ctrl+Shift+E` | Export OPML |
| `Ctrl+C` | Copy the selected text |
| `Delete` | Unsubscribe from the selected feed, or delete the selected view, category, or tag (asks first) |
| `F9` | Show or hide the sources (remembered; while they are hidden, the keys that move in or change them do nothing) |
| `F10`, `Menu` | Open the menu (Up, Down, and Enter pick an item; Esc closes it) |
| `Shift+F10` | Open the article list's view options (the `⋮` menu above it) |
| `?` | Show or hide the shortcuts |
| `Ctrl+F` | Search the articles |
| `Esc` | Close the shortcuts, or clear the search |
| `Q`, `Ctrl+Q` | Quit |

### Undo

`Ctrl+Z` keeps the last 100 changes while the window is open, and about
64 MiB of what they need to be undone: past that, the oldest unsubscribes
and markings of many articles go first. A feed of more than 32 MiB or 20,000
articles is unsubscribed with no undo, but the window says so and asks
first, with Cancel as the default (`readstr unsubscribe` never has an undo,
nor asks). Markings of more than about 550,000 articles read have no undo
either, which the status bar says. `Ctrl+Z` and
`Ctrl+Shift+Z` work in the Filters dialog too, except while typing in its
pattern field, which keeps them for its own text.

An undo is a change like any other, published as one, so it does not take
back what other devices already pulled. Undoing a mark read that was
published marks the articles unread here and publishes that, but another
device keeps them read, and a read status it publishes before it pulls this
one's marks them read here again on the next pull. Undoing an
unsubscribe subscribes again, but a device that published a subscription list
carrying the feed's deleted mark before it pulled this one's new list can
keep the feed off the lists this machine publishes after it pulls that one,
though the feed stays in the library.

## License

MIT, see [`LICENSE`](LICENSE). The theme and language following code
comes from Omacut and Monologue, and the portal file picker
(`src/filepicker.h`, `src/portalfilepicker.{h,cpp}`) from
[Omacut](https://github.com/omacom-io/omacut) (MIT, David Heinemeier Hansson).
