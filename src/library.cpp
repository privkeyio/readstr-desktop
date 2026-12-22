#include "library.h"

#include <QHash>
#include <QSaveFile>

#include "nostrsource.h"
#include "smallfile.h"
#include "sync.h"

namespace Library {
bool isWebUrl(const QUrl &url) {
    const QString scheme = url.scheme().toLower();
    return url.isValid() && (scheme == "http" || scheme == "https") && !url.host().isEmpty();
}

Subscription subscribe(Store &store, const Discovery::Result &found) {
    Subscription subscription;
    if (!found.found) {
        subscription.error = found.error;
        return subscription;
    }
    const QString feedUrl = found.feedUrl.toString(QUrl::FullyEncoded);
    subscription.id = store.addFeed(feedUrl, found.feed.title, {}, &subscription.created);
    if (!subscription.id) {
        subscription.error = store.lastError();
        return subscription;
    }
    if (subscription.created) {
        subscription.added = store.saveItems(subscription.id, found.feed.items, &subscription.markedRead);
        if (subscription.added < 0 || !store.updateFeedDetails(subscription.id, found.feed)
            || !store.recordFetch(subscription.id, found.fetch.etag, found.fetch.lastModified, {})) {
            subscription.error = store.lastError();
            store.removeFeed(subscription.id);
            subscription.id = 0;
            subscription.created = false;
            subscription.added = 0;
            subscription.markedRead = 0;
        }
    }
    return subscription;
}

std::optional<Nip19::Profile> nostrAuthor(const QString &text) {
    return Nip19::decodeProfile(text);
}

bool isNostrFeed(const Feed &feed) {
    return feed.url.startsWith(QLatin1String("npub1"));
}

namespace {
QList<NostrQuery> authorQueries(const QString &pubkey) {
    NostrQuery articles;
    articles.author = pubkey;
    articles.kinds = {NostrSource::profileKind, NostrSource::longFormKind};
    articles.limit = 100;
    NostrQuery videos = articles;
    videos.kinds = {NostrSource::videoKind, NostrSource::shortVideoKind};
    return {articles, videos};
}

// Saves what the relays returned for an author's feed: new and newer
// articles and videos, and the profile when one came.
bool saveNostr(Store &store, qint64 feedId, const QString &pubkey, const NostrResult &articles,
               const NostrResult &videos, int *added, int *markedRead) {
    const QList<NostrEvent> events = articles.events + videos.events;
    const auto profile = NostrSource::profile(events, pubkey);
    if (profile && !store.updateProfile(feedId, profile->feed, profile->revision, profile->eventId))
        return false;
    const auto feed = store.feed(feedId);
    if (!feed)
        return false;
    const QString author =
        feed->title != feed->url ? FeedParser::limited(feed->title, FeedParser::maxAuthorLength) : QString();
    *added = store.saveItems(feedId, NostrSource::articles(events, author), markedRead);
    if (*added < 0 || !store.recordFetch(feedId, {}, {}, {}))
        return false;
    // A refresh that some relay missed, for either query, asks again from
    // the last one they all answered, so what only that relay holds is not
    // skipped for good, and the window says it missed something. The
    // earlier start covers both.
    const bool complete = articles.complete() && videos.complete();
    if (!store.setIncomplete(feedId, !complete))
        return false;
    if (!complete)
        return true;
    return store.recordComplete(feedId, qMin(articles.startedAt, videos.startedAt));
}

// Where `fetched` moved the feed for good, ready to store, or empty when it
// did not, or when the move is not one to keep. A permanent redirect read
// over plain http could be forged by anyone on the network, and a move
// kept would carry that over to every later refresh, so it counts only
// when the URL fetched was https, or when it sends the very same URL on to
// https, which TLS then vouches for; only the scheme and port may change
// then, as anything more could send the feed to another page on a shared
// host. A target with a user name or password in it, or longer than a
// subscription list takes (Sync::maxUrlLength), is not kept either; the
// fragment, which no server sees, is dropped.
QString movedUrl(const FetchResult &fetched) {
    const QUrl target = fetched.permanentUrl.adjusted(QUrl::RemoveFragment);
    if (target.isEmpty() || !target.userInfo().isEmpty())
        return {};
    const auto isHttps = [](const QUrl &url) {
        return url.scheme().compare(QLatin1String("https"), Qt::CaseInsensitive) == 0;
    };
    const bool secure = isHttps(fetched.url);
    const bool upgraded = isHttps(target) && target.host().compare(fetched.url.host(), Qt::CaseInsensitive) == 0
                          && target.path() == fetched.url.path() && target.query() == fetched.url.query();
    if (!secure && !upgraded)
        return {};
    const QString url = target.toString(QUrl::FullyEncoded);
    return url.size() > Sync::maxUrlLength ? QString() : url;
}

// Whether a failed fetch says the URL holds no feed any more, as a 404 or
// a 410 does, rather than that its server is down or busy for a while: a
// timeout or a refused connection (no status), a 5xx, a 408 or a 429. A
// move is dropped only for the first kind, since the old URL is often the
// one being retired, and one outage must not send the feed back to it.
bool noFeedThere(int status) {
    return status >= 400 && status < 500 && status != 408 && status != 429;
}
}

std::optional<std::pair<NostrResult, NostrResult>> NostrPairs::take(qsizetype index, const NostrResult &result) {
    const auto other = m_waiting.constFind(index ^ 1);
    if (other == m_waiting.cend()) {
        m_waiting.insert(index, result);
        return std::nullopt;
    }
    std::pair<NostrResult, NostrResult> both = index % 2 ? std::pair(*other, result) : std::pair(result, *other);
    m_waiting.erase(other);
    return both;
}

QList<NostrQuery> nostrQueries(const Feed &feed) {
    const auto author = Nip19::decodeProfile(feed.url);
    QList<NostrQuery> queries = authorQueries(author ? author->pubkey : QString());
    for (NostrQuery &query : queries) {
        query.extraRelays = feed.relayHints;
        // A day's margin for relays' clocks and for events that reach them late.
        if (feed.completeAt.isValid())
            query.since = qMax<qint64>(0, feed.completeAt.toSecsSinceEpoch() - 24 * 3600);
    }
    return queries;
}

QList<NostrQuery> nostrQueries(const Nip19::Profile &author) {
    QList<NostrQuery> queries = authorQueries(author.pubkey);
    for (NostrQuery &query : queries)
        query.extraRelays = author.relays;
    return queries;
}

Subscription subscribeNostr(Store &store, const Nip19::Profile &author, const NostrResult &articles,
                            const NostrResult &videos) {
    Subscription subscription;
    if (!articles.ok()) {
        subscription.error = articles.error;
        return subscription;
    }
    const QString npub = Nip19::npub(author.pubkey);
    // Titled by its npub, a placeholder the profile's name replaces.
    subscription.id = store.addFeed(npub, npub, {}, &subscription.created);
    if (!subscription.id) {
        subscription.error = store.lastError();
        return subscription;
    }
    if (subscription.created
        && (!store.setRelayHints(subscription.id, author.relays)
            || !saveNostr(store, subscription.id, author.pubkey, articles, videos, &subscription.added,
                          &subscription.markedRead))) {
        subscription.error = store.lastError();
        store.removeFeed(subscription.id);
        subscription.id = 0;
        subscription.created = false;
        subscription.added = 0;
        subscription.markedRead = 0;
    }
    return subscription;
}

Refresh applyNostr(Store &store, const Feed &feed, const NostrResult &articles, const NostrResult &videos) {
    Refresh row;
    row.title = feed.title;
    const auto author = Nip19::decodeProfile(feed.url);
    if (!author) {
        row.error = QStringLiteral("not an npub: %1").arg(feed.url);
    } else if (!articles.ok()) {
        row.error = articles.error;
    } else {
        row.status = QStringLiteral("updated");
        if (!saveNostr(store, feed.id, author->pubkey, articles, videos, &row.added, &row.markedRead))
            row.error = store.lastError();
        if (const auto updated = store.feed(feed.id))
            row.title = updated->title;
    }
    if (!row.error.isEmpty()) {
        row.status = QStringLiteral("error");
        row.added = 0;
        store.recordFetch(feed.id, {}, {}, row.error);
    }
    return row;
}

Refresh apply(Store &store, const Feed &feed, const FetchResult &fetched) {
    Refresh row;
    row.title = feed.title;
    // Whether the URL fetched holds no feed now (noFeedThere(), or a body
    // that is not one), rather than having failed for a while or the
    // library failing to keep what it gave.
    bool noFeed = false;
    if (!fetched.ok()) {
        row.error = fetched.error;
        noFeed = noFeedThere(fetched.status);
    } else if (fetched.notModified) {
        row.status = QStringLiteral("not-modified");
        // A 304 may leave out the validators; the stored ones still hold.
        if (!store.recordFetch(feed.id, fetched.etag.isEmpty() ? feed.etag : fetched.etag,
                               fetched.lastModified.isEmpty() ? feed.lastModified : fetched.lastModified, {}))
            row.error = store.lastError();
    } else if (const auto parsed = FeedParser::parse(fetched.body, fetched.finalUrl, &row.error)) {
        row.status = QStringLiteral("updated");
        row.added = store.saveItems(feed.id, parsed->items, &row.markedRead);
        // Moved only now that the new URL gave a feed, not an error page or
        // something else that a broken server redirected everything to. A
        // move back to the feed's own URL, spelled as movedUrl() spells
        // one, undoes the one before. The move and the validators are kept
        // together or not at all, so a move never stays with the validators
        // of the URL before it.
        const QString moved = movedUrl(fetched);
        const QString home = QUrl(feed.url).adjusted(QUrl::RemoveFragment).toString(QUrl::FullyEncoded);
        const auto keep = [&] {
            return store.updateFeedDetails(feed.id, *parsed)
                   && (moved.isEmpty()
                       || (moved == home ? store.clearFeedMove(feed.id, feed.fetchUrl)
                                         : store.moveFeed(feed.id, moved)))
                   && store.recordFetch(feed.id, fetched.etag, fetched.lastModified, {});
        };
        if (row.added < 0 || !store.transaction(keep))
            row.error = store.lastError();
        if (const auto updated = store.feed(feed.id))
            row.title = updated->title;
    } else {
        noFeed = true;
    }
    if (!row.error.isEmpty()) {
        row.status = QStringLiteral("error");
        row.added = 0;
        // A feed moved somewhere that no longer gives one goes back to its
        // own URL, which, if it still redirects, moves it again. One that
        // only failed for a while stays where it moved, as does one moved
        // on elsewhere since this fetch asked.
        const bool moveBack = noFeed && !feed.fetchUrl.isEmpty() && feed.fetchUrl != feed.url;
        // Should that fail, the error is still recorded on its own, which
        // leaves the validators alone, so the feed shows why it failed.
        if (!store.transaction([&] {
                return (!moveBack || store.clearFeedMove(feed.id, feed.fetchUrl))
                       && store.recordFetch(feed.id, {}, {}, row.error);
            }))
            store.recordFetch(feed.id, {}, {}, row.error);
    }
    return row;
}

std::optional<QList<Opml::Outline>> readOpml(const QString &path, QString *error) {
    const QByteArray data = readSmallFile(path, Opml::maxBytes);
    if (data.isNull()) {
        *error = QStringLiteral("cannot read %1 (missing, not a regular file, or larger than %2 MiB)")
                     .arg(path)
                     .arg(Opml::maxBytes / (1024 * 1024));
        return std::nullopt;
    }
    QString parseError;
    const QList<Opml::Outline> outlines = Opml::parse(data, &parseError);
    if (!parseError.isEmpty()) {
        *error = parseError;
        return std::nullopt;
    }
    return outlines;
}

Import importFile(Store &store, const QString &path) {
    Import result;
    const auto outlines = readOpml(path, &result.error);
    return outlines ? importOutlines(store, *outlines) : result;
}

Import importOutlines(Store &store, const QList<Opml::Outline> &outlines,
                      const std::function<bool(bool *proceed)> &gate) {
    Import result;
    // Unsupported outlines are set aside before de-duplication, so one
    // cannot shadow a supported one with the same key. An nprofile or a
    // "nostr:" link is stored as the plain npub, and an nprofile's relay
    // hints are kept for the feed, from the first outline of each author as
    // the plan keeps that one.
    QList<Opml::Outline> supported;
    QHash<QString, QStringList> hints;
    for (Opml::Outline outline : outlines) {
        if (!outline.npub.isEmpty()) {
            const auto author = Nip19::decodeProfile(outline.npub);
            if (!author) {
                ++result.unsupported;
                continue;
            }
            outline.npub = Nip19::npub(author->pubkey);
            outline.xmlUrl = outline.npub;
            if (!hints.contains(outline.npub))
                hints.insert(outline.npub, author->relays);
            supported << outline;
        } else if (isWebUrl(QUrl(outline.xmlUrl, QUrl::StrictMode))) {
            supported << outline;
        } else {
            ++result.unsupported;
        }
    }

    // One transaction, so a failure part way leaves no feeds behind that
    // nothing would fetch, and the subscriptions it reads cannot change
    // before it writes.
    const bool saved = store.transaction([&] {
        if (gate) {
            bool proceed = true;
            if (!gate(&proceed))
                return false;
            if (!proceed) {
                result = Import{};
                result.stopped = true;
                return true;
            }
        }
        const QList<Feed> feeds = store.feeds();
        if (!store.lastError().isEmpty())
            return false;
        QStringList existing, npubs;
        for (const Feed &feed : feeds)
            (isNostrFeed(feed) ? npubs : existing) << feed.url;
        const Opml::Plan plan = Opml::plan(supported, existing, npubs);
        result.skipped = plan.skipped;
        QList<Store::ImportedTags> tags;
        for (const Opml::Outline &outline : plan.toAdd) {
            bool created = false;
            const qint64 id = store.addFeed(outline.xmlUrl, outline.title, outline.folder, &created);
            if (!id)
                return false;
            const QStringList relays = hints.value(outline.npub);
            if (created && !relays.isEmpty() && !store.setRelayHints(id, relays))
                return false;
            if (created && !outline.tags.isEmpty())
                tags.append({id, outline.xmlUrl, outline.tags});
            result.added += created;
        }
        return store.tagImportedFeeds(tags, &result.tags);
    });
    if (!saved) {
        result = Import{};
        result.error = store.lastError();
    }
    return result;
}

QByteArray exportOpml(Store &store, QString *error) {
    const QList<Feed> feeds = store.feeds();
    if (!store.lastError().isEmpty()) {
        if (error)
            *error = store.lastError();
        return {};
    }
    QList<Opml::ExportFeed> exported;
    for (const Feed &feed : feeds)
        exported << Opml::ExportFeed{isNostrFeed(feed) ? QStringLiteral("NOSTR") : QStringLiteral("RSS"), feed.url,
                                     feed.title, feed.category, feed.tags};
    return Opml::build(exported);
}

bool writePrivately(const QString &path, const QByteArray &data, QString *error) {
    QSaveFile file(path);
    if (file.open(QIODevice::WriteOnly) && file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)
        && file.write(data) == data.size() && file.commit())
        return true;
    if (error)
        *error = QStringLiteral("cannot write %1: %2").arg(file.fileName(), file.errorString());
    return false;
}
}
