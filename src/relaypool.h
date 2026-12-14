#pragma once

#include <QDateTime>
#include <QHash>
#include <QJsonObject>
#include <QList>
#include <QObject>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QUrl>
#include <functional>
#include <memory>
#include <utility>

#include "nostrevent.h"

// Who chose a relay hint. Someone else's may not use a home network name
// (Fetcher::isHomeNetworkName), which would point into the user's network,
// nor a public name that resolves there: the pool looks it up before opening
// it and refuses it unless every address is public, then connects to a
// checked address (RelayPool::isPublicRelay()), unless the hint is one of the
// pool's own relays, which opens as those do. That lookup uses the local
// resolver even when a proxy is set, as Fetcher::Limits::publicHostsOnly
// does: the address is checked before the proxy is asked for it, since
// leaving the name to a proxy on this machine or the local network would let
// it reach the LAN. The user's own hint may use one and is not looked up
// first: the Sync with Nostr nprofile, the account's relay list, which the
// user's key signed, and a pasted bunker:// URI, as a user may run a relay
// at home.
enum class HintSource { Others, Own };

// One author's events of some kinds, as a NIP-01 filter.
struct NostrQuery {
    // 64 lowercase hex characters.
    QString author;
    QList<int> kinds;
    int limit = 50;
    // Unix seconds; 0 asks for everything.
    qint64 since = 0;
    // Relays to ask besides the pool's own, such as an nprofile's hints:
    // only the public ones, and no onion service.
    QStringList extraRelays;
    // Who chose extraRelays. Left at Others, which also refuses a home
    // network name; the sync account's own query sets Own.
    HintSource hintSource = HintSource::Others;
    // Asks only the public ones among extraRelays, not the pool's own, as
    // a follow-up to relays the query before it did not know of.
    bool extraRelaysOnly = false;
    // The relays get only the pool's grace period (Limits::graceMs) from
    // the start, as though one had answered already: for a follow-up to a
    // query that has been answered, which must not wait out a silent relay.
    bool startInGrace = false;
    // When set, only events whose kind and d tag are one of these pairs,
    // asked for with one filter per pair. A careless relay may still send a
    // kind carrying another kind's d tag, which would take up the query's
    // byte cap, so that is dropped here. A kind outside 30000-39999 has no
    // d tag, so its pair has an empty one and its filter names none.
    QList<std::pair<int, QString>> dTags;
    // When set, events whose content is longer are passed over rather than
    // kept, so a huge newer version cannot hide a smaller older one.
    qsizetype maxContentLength = 0;
    // By kind, a cap that takes the place of maxContentLength, for a kind
    // whose content is small, so it cannot take up the query's byte cap.
    QHash<int, qsizetype> maxContentLengthByKind;

    // The NIP-01 filters of its REQ: one, or one per pair of dTags.
    QList<QJsonObject> filters() const;
};

struct NostrResult {
    // Verified, by the query's author, of the query's kinds, no older than
    // its `since`, and of a replaceable event only the newest version, in no
    // particular order.
    QList<NostrEvent> events;
    // How many relays were asked, and how many answered (sent EOSE) in
    // time. A relay that closes the subscription with CLOSED counts as
    // failing, with its reason in `error` when none answers.
    int relays = 0;
    int answered = 0;
    // Relays that failed without ever connecting, which cannot hold
    // anything this pull missed. Also counted: a relay named only in the
    // query's extraRelays, never the pool's own, that refused the
    // subscription with CLOSED "auth-required:" (NIP-42) or "restricted:"
    // before sending any event, as it will not hand this app what it holds
    // however long it waits; and one still connecting when a startInGrace
    // query's grace ends, which may hold something the pull missed but is
    // let go so the pull does not wait on it, and as it never answered gets
    // no publish. Any other relay that did not answer is not counted.
    int unreachable = 0;
    // The relays that answered with EOSE, by RelayPool::relayKey(). Of the
    // relays not configured, a publish after the pull goes only to these,
    // as any other may hold what it would replace unseen.
    QSet<QString> answeredRelays;
    // Set when no relay answered; the reasons, joined.
    QString error;
    // The events were cut off at the query's count or size cap.
    bool truncated = false;
    // The newest version of each replaceable event a relay sent only past
    // the query's maxContentLength, so no version of it was kept. Only its
    // id, author, date, kind and d tag are kept, so it can be judged against
    // a watermark without holding the content that did not fit.
    QList<NostrEvent> oversized;
    // A relay hint was not asked, past the batch's connection cap.
    bool deferred = false;
    // When the query went out.
    QDateTime startedAt;
    bool ok() const { return error.isEmpty(); }
    // Every relay asked answered, nothing was cut off at a cap, and no hint
    // was left out, so nothing they hold was missed.
    bool complete() const { return ok() && answered == relays && !truncated && !deferred; }
    // Every relay that connected answered with EOSE, as the web app asks of
    // a pull before it publishes a replacement, and nothing was cut off or
    // left out. Only the relays someone else named that `unreachable` lets
    // off are spared, which the web app never asks, and a publish after the
    // pull does not reach them either, as they are not in answeredRelays.
    bool settled() const { return ok() && answered + unreachable == relays && !truncated && !deferred; }
};

// What the relays said to an event sent to them.
struct PublishResult {
    struct Relay {
        QString relay;
        bool accepted = false;
        // The relay's OK message, or why it gave no answer.
        QString message;
    };
    QList<Relay> relays;
    // Not sent to some relay, as it was no longer wanted when it connected.
    bool cancelled = false;
    int accepted() const;
    // At least one relay accepted it, as the web app counts a publish.
    bool ok() const { return accepted() > 0; }
    // Why no relay accepted it, each relay's reason joined; empty when one did.
    QString error() const;
};

// Asks Nostr relays over WebSockets for the events of a list of queries.
// Each relay gets one connection per batch, carrying a few subscriptions at
// a time, and only a few queries are open across the batch at once, so the
// events held in memory stay bounded however many authors there are.
// Relays are untrusted: only wss:// relays are used (ws:// only on loopback,
// for tests, and only from the configured list, never a query's hints), each
// message and each query's events are capped, every event is checked against
// the query and its signature before it is kept, and a relay that sends a
// forged event, or is slow to connect or to answer, is given up on for the
// rest of the batch.
class RelayPool : public QObject {
    Q_OBJECT

public:
    struct Limits {
        int connectTimeoutMs = 6 * 1000;
        // From REQ to EOSE or CLOSED for one subscription.
        int subscriptionTimeoutMs = 15 * 1000;
        qint64 maxMessageBytes = 4 * 1024 * 1024;
        // Kept per query, across relays: events and bytes in memory.
        int maxEventsPerQuery = 200;
        qint64 maxBytesPerQuery = 16 * 1024 * 1024;
        // Queries open at once across a batch, and subscriptions open at
        // once on one relay (relays commonly refuse more than ten or so).
        int maxOpenQueries = 4;
        int maxRelays = 12;
        // Connections across a batch: relay hints beyond this are skipped.
        int maxConnections = 24;
        // How much longer the other relays get once one has answered.
        int graceMs = 4 * 1000;
        // From EVENT to the relay's OK.
        int publishTimeoutMs = 10 * 1000;
    };
    // Events dated further ahead than this are refused, so one cannot stay
    // the newest version of an article forever.
    static constexpr qint64 maxClockSkew = 24 * 3600;

    explicit RelayPool(QObject *parent = nullptr);
    ~RelayPool() override;

    void setLimits(const Limits &limits) { m_limits = limits; }
    Limits limits() const { return m_limits; }
    // The relays every query goes to. Empty means configuredRelays().
    void setRelays(const QStringList &relays) { m_relays = relays; }
    QStringList relays() const { return m_relays.isEmpty() ? configuredRelays() : m_relays; }

    // The web app's default relays that still answer.
    static QStringList defaultRelays();
    // The usable relays READSTR_RELAYS names (URLs separated by commas or
    // spaces), which may be none, or defaultRelays() when it is unset.
    static QStringList configuredRelays();
    // wss:// with a host and no credentials, or ws:// to a loopback host.
    static bool isUsableRelay(const QUrl &url);
    // wss:// to a host that is not this machine or the local network: what
    // a relay hint from someone else's nprofile may name. A .onion, .i2p or
    // .exit name, which only a proxy resolves, is refused, as the app has no
    // such proxy and the name would leak to DNS. Those names are refused
    // even where the system routes through Tor, as the app has no Tor proxy
    // of its own. A home network name (.lan, .home, home.arpa) is refused
    // too, unless `source` is Own (HintSource). This judges the name alone;
    // when a query or publish opens a relay that passed it with `source`
    // Others and is not one of the pool's own relays, the name is looked up
    // first, as Fetcher::Limits::publicHostsOnly does, and the relay is
    // refused, failing as one that cannot be reached, unless every address
    // is public. The socket then
    // goes to a checked address, with the name in the Host header and, over
    // wss://, as the name TLS sends and verifies the certificate against, so
    // a second answer to the name cannot move it into the local network.
    static bool isPublicRelay(const QUrl &url, HintSource source = HintSource::Others);
    // `relay` as the pool tells relays apart: "wss://host/" and "wss://host"
    // are the same endpoint, and so are an explicit :443 on wss:// and a
    // trailing dot on the host, but "/nostr/" and "/nostr" need not be.
    static QUrl relayUrl(const QString &relay);
    // relayUrl(relay) as a string: the relay's key, by which a query asks it
    // once.
    static QString relayKey(const QString &relay);
    // An onion service, which cannot be reached without Tor and whose name
    // would leak to DNS, so a relay someone else named is never one
    // (isPublicRelay()).
    static bool isOnion(const QUrl &url);
#ifdef READSTR_TESTS
    // Only in the test build: relays isPublicRelay() takes as public, as
    // they are written, so a FakeRelay on loopback can stand in for a relay
    // someone else named. One whose host is a literal address passes the
    // address check when opened too; a name is still looked up, with the
    // test resolver (Fetcher::setResolverForTests).
    static inline QStringList publicRelaysForTests;
#endif

    using Release = std::function<void()>;
    // Runs the queries and returns at once. `each` runs on this object's
    // thread once per query with its result, and the query keeps its open
    // slot until `each` calls the Release it gets. `finished` runs after the
    // last release.
    void queryEachHeld(const QList<NostrQuery> &queries,
                       std::function<void(qsizetype, const NostrResult &, const Release &)> each,
                       std::function<void()> finished = {});
    // Runs the queries and waits for them in a local event loop, for the
    // headless commands.
    void queryEach(const QList<NostrQuery> &queries, const std::function<void(qsizetype, const NostrResult &)> &each);
    NostrResult query(const NostrQuery &query);

    // Sends a signed event to the pool's relays and the public ones among
    // `extraRelays`, as `source` chose them, and returns at once. `done`
    // runs later on this object's thread, once every relay has answered
    // with OK or given up, and never once the pool is gone. When given, `stillWanted` is asked as
    // each relay connects, right before the event is sent to it, and a
    // false answer ends that relay unsent (PublishResult::cancelled).
    void publish(const NostrEvent &event, const QStringList &extraRelays,
                 std::function<void(const PublishResult &)> done, std::function<bool()> stillWanted = {},
                 HintSource source = HintSource::Others);

private:
    struct Batch;
    class Connection;
    class Publication;
    friend class Connection;
    void pump(const std::shared_ptr<Batch> &batch);
    // `reached` is false for a relay that never connected; `refused` is set
    // for one that closed the subscription with "auth-required:" or
    // "restricted:" before any event, which counts as unreachable
    // (NostrResult::unreachable) only for a relay not the pool's.
    void relayDone(const std::shared_ptr<Batch> &batch, int queryIndex, const QString &relay, const QString &error,
                   bool reached, bool refused = false);
    void startGrace(const std::shared_ptr<Batch> &batch, int queryIndex);
    void deliver(const std::shared_ptr<Batch> &batch, int queryIndex, const QString &error);
    // False when the event is forged; true when it was kept or is simply
    // not wanted.
    bool accept(const std::shared_ptr<Batch> &batch, int queryIndex, const NostrEvent &event);

    Limits m_limits;
    QStringList m_relays;
    QList<std::shared_ptr<Batch>> m_batches;
};
