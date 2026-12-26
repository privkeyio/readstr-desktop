#include "relaypool.h"

#include <QDateTime>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QHash>
#include <QHostAddress>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QPointer>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>
#include <QWebSocket>
#include <algorithm>
#include <optional>

#include "feedparser.h"
#include "fetcher.h"

QList<QJsonObject> NostrQuery::filters() const {
    QJsonArray kindArray;
    for (int kind : kinds)
        kindArray << kind;
    QJsonObject object{{"authors", QJsonArray{author}}, {"kinds", kindArray}, {"limit", limit}};
    if (since > 0)
        object.insert("since", since);
    if (dTags.isEmpty())
        return {object};
    // One filter per pair, each with its own limit, so the old versions a
    // relay keeps of one pair cannot use up the limit of another.
    QList<QJsonObject> perPair;
    for (const auto &[kind, dTag] : dTags) {
        QJsonObject pair = object;
        pair.insert("kinds", QJsonArray{kind});
        if (kind >= 30000 && kind < 40000)
            pair.insert("#d", QJsonArray{dTag});
        perPair << pair;
    }
    return perPair;
}

std::optional<NostrQuery> NostrQuery::without(const QSet<int> &refused) const {
    NostrQuery rest = *this;
    rest.kinds.removeIf([&refused](int kind) { return refused.contains(kind); });
    rest.dTags.removeIf([&refused](const auto &pair) { return refused.contains(pair.first); });
    // With no pair left it would ask for its kinds whatever their d tag.
    if (rest.kinds.isEmpty() || (rest.dTags.isEmpty() && !dTags.isEmpty()))
        return std::nullopt;
    return rest;
}

namespace {
// The kind a CLOSED says the relay does not serve, or -1. Only the whole
// message strfry sends when a filter asks for a kind outside the ones it is
// set to serve: it names the kind, and depends on nothing but the filter.
// Anything else, a rate limit or an error that only mentions a kind, may be
// a passing trouble of a relay that holds events of it.
int refusedKind(const QString &reason) {
    static const QRegularExpression refusal(
        QStringLiteral("\\AERROR: bad req: filter validation failed: kind not allowed: ([0-9]{1,5})\\z"));
    const QRegularExpressionMatch match = refusal.match(reason);
    return match.hasMatch() ? match.captured(1).toInt() : -1;
}

// The number of filters a CLOSED says is more than the relay takes in one
// REQ, or -1: again only strfry's whole message. It names how many were sent,
// not how many it takes.
int refusedFilterCount(const QString &reason) {
    static const QRegularExpression refusal(
        QStringLiteral("\\AERROR: bad req: filter validation failed: invalid number of filters: ([0-9]{1,5})\\z"));
    const QRegularExpressionMatch match = refusal.match(reason);
    return match.hasMatch() ? match.captured(1).toInt() : -1;
}

// NIP-01: kinds 0, 3, and 10000-19999 keep one event per author and kind,
// and 30000-39999 one per author, kind, and d tag.
QString replaceableKey(const NostrEvent &event) {
    const int kind = event.kind;
    if (kind == 0 || kind == 3 || (kind >= 10000 && kind < 20000))
        return QStringLiteral("%1:%2").arg(kind).arg(event.pubkey);
    if (kind >= 30000 && kind < 40000)
        return QStringLiteral("%1:%2:%3").arg(kind).arg(event.pubkey, event.tag(QStringLiteral("d")));
    return {};
}

// The host in lower case, less a trailing dot, which names the same host.
QString bareHost(const QUrl &url) {
    QString host = url.host().toLower();
    if (host.endsWith('.'))
        host.chop(1);
    return host;
}

// Only in the test build: a relay in RelayPool::publicRelaysForTests whose
// host is a literal address passes the address check too, so a FakeRelay on
// 127.0.0.1 can stand in for a relay someone else named.
bool listedForTests(const QUrl &url) {
#ifdef READSTR_TESTS
    return RelayPool::publicRelaysForTests.contains(url.toString(QUrl::FullyEncoded));
#else
    Q_UNUSED(url);
    return false;
#endif
}

// Whether a socket that failed before connecting could not reach its address
// at all, so another of the relay's checked addresses may still answer. A
// TLS failure is not one: the certificate checked is the name's. Through a
// proxy, the proxy's own errors (ProxyConnectionRefusedError and the like)
// are not either, and end the relay. A handshake the server rejects may be
// reported as refused, and then moves on to the next checked address too.
bool notConnected(QAbstractSocket::SocketError error) {
    return error == QAbstractSocket::ConnectionRefusedError || error == QAbstractSocket::NetworkError
        || error == QAbstractSocket::SocketTimeoutError;
}

QNetworkRequest relayRequest(const QUrl &url) {
    QNetworkRequest request{url};
    request.setHeader(QNetworkRequest::UserAgentHeader, QByteArray("readstr-desktop/" READSTR_VERSION));
    return request;
}

bool isSecure(const QUrl &url) {
    return url.scheme().compare(QLatin1String("wss"), Qt::CaseInsensitive) == 0;
}

// Opens a relay's WebSocket. A relay someone else named (`checked`) is
// looked up first, as Fetcher::Limits::publicHostsOnly does, and refused
// unless every address is public (Fetcher::allPublic); `refused` gets why,
// from the event loop. The socket then goes to a checked address itself, so
// a second answer to the same name (DNS rebinding) cannot move it, with the
// name in the handshake's Host header, and over wss:// as the name TLS
// sends (SNI) and verifies the certificate against. The proxy, if any, is
// the one Qt would pick for the name, not the address, as the user's rules
// name hosts; it is asked for the checked address. The checked addresses
// are tried in turn (Fetcher::connectionCandidates), moving on only when one
// cannot be connected to at all (notConnected), within the caller's connect
// timeout.
class RelayDialer : public QObject {
public:
    RelayDialer(QWebSocket *socket, std::function<void(const QString &)> refused, QObject *parent = nullptr)
        : QObject(parent), m_socket(socket), m_refused(std::move(refused)) {
        connect(socket, &QWebSocket::connected, this, [this] { m_candidates.clear(); });
    }
    ~RelayDialer() override { stop(); }

    void open(const QUrl &url, bool checked) {
        stop();
        m_url = url;
        if (!checked) {
            m_socket->open(relayRequest(url));
            return;
        }
        // A literal address is its own pin.
        const QHostAddress literal(url.host());
        if (!literal.isNull()) {
            if (Fetcher::allPublic({literal}) || listedForTests(url))
                m_socket->open(relayRequest(url));
            else
                QMetaObject::invokeMethod(
                    this,
                    [this, attempt = m_attempt] {
                        if (attempt == m_attempt)
                            m_refused(QStringLiteral("refused an address on this machine or the local network"));
                    },
                    Qt::QueuedConnection);
            return;
        }
        m_lookup = Fetcher::lookUpHost(url.host(QUrl::FullyEncoded), this,
                                       [this, attempt = m_attempt](const QList<QHostAddress> &addresses,
                                                                   const QString &error) {
                                           if (attempt == m_attempt)
                                               lookedUp(addresses, error);
                                       });
    }

    // Lets go of any lookup and of the addresses left to try.
    void stop() {
        ++m_attempt;
        if (m_lookup >= 0)
            QHostInfo::abortHostLookup(m_lookup);
        m_lookup = -1;
        m_candidates.clear();
    }

    // For a socket that failed before it connected: true when another
    // checked address is opened next, from the event loop, so the failure
    // is not the relay's. Called for each of the failure's signals.
    bool next() {
        if (m_candidates.isEmpty() || !notConnected(m_socket->error()))
            return false;
        if (m_retried != m_attempt) {
            m_retried = m_attempt;
            QTimer::singleShot(0, this, [this, attempt = m_attempt] {
                if (attempt == m_attempt && !m_candidates.isEmpty())
                    connectTo(m_candidates.takeFirst());
            });
        }
        return true;
    }

private:
    void lookedUp(const QList<QHostAddress> &addresses, const QString &error) {
        m_lookup = -1;
        if (!error.isEmpty() || addresses.isEmpty())
            return m_refused(QStringLiteral("could not look up %1: %2")
                                 .arg(m_url.host(), error.isEmpty() ? QStringLiteral("no address") : error));
        if (!Fetcher::allPublic(addresses))
            return m_refused(QStringLiteral("refused a name that resolves to this machine or the local network"));
        // The query QWebSocket would make for the name itself, and the first
        // proxy it could use, as QAbstractSocket picks one.
        const bool secure = isSecure(m_url);
        const QList<QNetworkProxy> proxies = QNetworkProxyFactory::proxyForQuery(
            QNetworkProxyQuery(m_url.host(), m_url.port(secure ? 443 : 80),
                               secure ? QStringLiteral("https") : QStringLiteral("http"),
                               QNetworkProxyQuery::TcpSocket));
        const auto proxy = std::find_if(proxies.cbegin(), proxies.cend(), [](const QNetworkProxy &candidate) {
            return candidate.capabilities().testFlag(QNetworkProxy::TunnelingCapability);
        });
        if (proxy == proxies.cend())
            return m_refused(QStringLiteral("no proxy can carry a connection to %1").arg(m_url.host()));
        m_proxy = *proxy;
        m_candidates = Fetcher::connectionCandidates(addresses);
        connectTo(m_candidates.takeFirst());
    }

    void connectTo(const QHostAddress &address) {
        ++m_attempt;
        QUrl target = m_url;
        target.setHost(address.toString());
        QNetworkRequest request = relayRequest(target);
        const QString name = m_url.host(QUrl::FullyEncoded);
        QByteArray host = name.toLatin1();
        if (m_url.port() != -1)
            host += ':' + QByteArray::number(m_url.port());
        request.setRawHeader("Host", host);
        if (isSecure(m_url))
            request.setPeerVerifyName(name);
        m_socket->setProxy(m_proxy);
        m_socket->open(request);
    }

    QWebSocket *m_socket;
    std::function<void(const QString &)> m_refused;
    QUrl m_url;
    QNetworkProxy m_proxy;
    QList<QHostAddress> m_candidates;
    // The system lookup's id, or -1, for QHostInfo::abortHostLookup.
    int m_lookup = -1;
    // Bumped by every open, stop and address tried, so an answer or retry
    // meant for an earlier one is dropped.
    int m_attempt = 0;
    // The attempt whose failure has already scheduled the next address.
    int m_retried = -1;
};
}

struct RelayPool::Batch {
    struct Query {
        NostrQuery query;
        QStringList relays;
        // The relays that answered or failed, by key.
        QSet<QString> done;
        int answered = 0;
        int unreachable = 0;
        QStringList errors;
        // The relays asked only as the query's extraRelays, and those that
        // answered with EOSE (NostrResult::answeredRelays), by key.
        QSet<QString> untrusted;
        QSet<QString> answeredRelays;
        QHash<int, QSet<QString>> refusedKinds;
        QList<std::pair<QString, QString>> unanswered;
        // The relays this query opens checked (RelayDialer): someone else's
        // hints that are not among the pool's own relays.
        QSet<QString> checked;
        // By id, or for a replaceable event by its address, holding only
        // the newest version.
        QHash<QString, NostrEvent> events;
        // By address, the newest verified event passed over for being past
        // the query's maxContentLength, without its content.
        QHash<QString, NostrEvent> oversized;
        qint64 bytes = 0;
        bool truncated = false;
        // A relay hint was left out at the connection cap.
        bool deferred = false;
        bool delivered = false;
        QPointer<QTimer> grace;
        // The grace period was extended (NostrQuery::waitForConnecting).
        bool extended = false;
        QDateTime startedAt;
    };
    QList<Query> queries;
    std::function<void(qsizetype, const NostrResult &, const Release &)> each;
    std::function<void()> finished;
    // By relay and whether it is opened checked, so a query never shares a
    // connection opened under the other rule.
    QHash<std::pair<QString, bool>, QPointer<Connection>> connections;
    int next = 0;
    int open = 0;
    int released = 0;
    bool over = false;
};

// One relay's WebSocket for one batch: subscriptions go out once it is
// connected, and each ends at EOSE, CLOSED, its deadline, the socket's end,
// or its query finishing elsewhere, reporting to the pool at most once. A
// connection that drops is opened again a couple of times, for the queries
// still waiting; one that sends a forged event, or never answers at all, is
// given up on for the rest of the batch.
class RelayPool::Connection : public QObject {
public:
    // `checked`: the relay was named by someone else, so its addresses are
    // checked before it is opened (RelayDialer).
    Connection(const QString &relay, bool checked, RelayPool *pool, const std::shared_ptr<Batch> &batch)
        : QObject(pool), m_relay(relay), m_checked(checked), m_pool(pool), m_batch(batch),
          m_limits(pool->limits()) {
        m_socket.setParent(this);
        m_socket.setMaxAllowedIncomingMessageSize(quint64(m_limits.maxMessageBytes));
        m_socket.setMaxAllowedIncomingFrameSize(quint64(m_limits.maxMessageBytes));
        m_connectTimer.setSingleShot(true);
        connect(&m_connectTimer, &QTimer::timeout, this, [this] { fail(QStringLiteral("timed out connecting")); });
        connect(&m_socket, &QWebSocket::connected, this, [this] {
            m_connectTimer.stop();
            m_connected = true;
            m_reached = true;
            m_connectedFor.start();
            const QList<Ask> queued = std::exchange(m_queued, {});
            for (const Ask &waiting : queued)
                subscribe(waiting);
        });
        connect(&m_socket, &QWebSocket::disconnected, this, &Connection::dropped);
        connect(&m_socket, &QWebSocket::errorOccurred, this, [this] {
            if (!m_connected && !m_dialer.next())
                fail(m_socket.errorString());
        });
        connect(&m_socket, &QWebSocket::textMessageReceived, this, &Connection::received);
        open();
    }

    ~Connection() override { detach(); }

    // Still opening its first connection, neither connected nor failed.
    bool connecting() const { return !m_reached && m_failure.isEmpty(); }
    // How much longer it may take to answer when the grace period counts from
    // when it connects, or 0 for one that has had it, or failed.
    int graceLeft() const {
        if (connecting())
            return qMax(0, m_connectTimer.remainingTime()) + m_limits.graceMs;
        return m_connected ? int(qMax<qint64>(0, m_limits.graceMs - m_connectedFor.elapsed())) : 0;
    }

    // Lets go of the pool for good. Deleted from the event loop rather than
    // with the pool, since a callback may delete the pool from inside one of
    // this connection's own signals.
    void retire() {
        detach();
        setParent(nullptr);
        deleteLater();
    }

    // Stops every callback into the pool, which may be going away, and
    // closes the socket after what is queued on it (the CLOSEs) has gone.
    void detach() {
        m_pool = nullptr;
        m_dialer.stop();
        m_socket.disconnect(this);
        m_connectTimer.stop();
        if (m_connected) {
            m_socket.flush();
            m_socket.close();
        } else {
            m_socket.abort();
        }
    }

    void add(int query) {
        if (!m_failure.isEmpty()) {
            // Reported from the event loop, so a pump that adds to a failed
            // relay does not recurse into the next delivery.
            QMetaObject::invokeMethod(
                this, [this, query] { report(query, m_failure); }, Qt::QueuedConnection);
        } else if (m_connected) {
            subscribe(firstAsk(query));
        } else {
            m_queued << firstAsk(query);
        }
    }

    // The query finished without this relay: its subscription closes and
    // reports nothing. A relay that has answered nothing in this batch by
    // then is not going to, so it is given up on.
    void cancel(int query) {
        if (m_queued.removeIf([query](const Ask &waiting) { return waiting.query == query; }))
            return;
        for (auto it = m_subscriptions.begin(); it != m_subscriptions.end(); ++it) {
            if (it->ask.query != query)
                continue;
            send(QJsonArray{"CLOSE", it.key()});
            it->timer->stop();
            it->timer->deleteLater();
            m_subscriptions.erase(it);
            if (!m_answered)
                QMetaObject::invokeMethod(
                    this,
                    [this] {
                        if (!m_answered)
                            fail(QStringLiteral("too slow to answer"));
                    },
                    Qt::QueuedConnection);
            return;
        }
    }

private:
    // What the relay is still to be asked for a query, one REQ at a time.
    struct Ask {
        int query = 0;
        // The query without the kinds the relay refused and the pairs of
        // dTags it has answered.
        NostrQuery left;
        QSet<int> refusedKinds;
        // How many filters go in one REQ, or 0 for all of them.
        qsizetype maxFilters = 0;
        // A REQ for some of the pairs ended in EOSE.
        bool answered = false;
        // What was left of the time the first REQ had, which all of them
        // share, so a relay that refuses again and again does not hold the
        // query up longer; -1 for the first.
        int timeoutMs = -1;

        // The part of `left` its next REQ asks for.
        NostrQuery part() const {
            NostrQuery part = left;
            if (maxFilters > 0) {
                part.dTags = left.dTags.first(qMin(maxFilters, left.dTags.size()));
                part.kinds.removeIf([&part](int kind) {
                    return std::none_of(part.dTags.cbegin(), part.dTags.cend(),
                                        [kind](const auto &pair) { return pair.first == kind; });
                });
            }
            return part;
        }
    };
    struct Subscription {
        Ask ask;
        QTimer *timer = nullptr;
        // An event or answer came for it.
        bool heard = false;
        // An EVENT came for it.
        bool sentEvent = false;
    };

    Ask firstAsk(int query) const {
        Ask ask;
        ask.query = query;
        ask.left = m_batch->queries.at(query).query;
        return ask;
    }

    void open() {
        m_connected = false;
        m_connectTimer.start(m_limits.connectTimeoutMs);
        m_dialer.open(QUrl(m_relay), m_checked);
    }

    void subscribe(const Ask &ask) {
        // Random, so the ids say nothing about which app asks or how often.
        const QString id = QString::number(QRandomGenerator::global()->generate64(), 36);
        auto *timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this, id] {
            if (!m_subscriptions.contains(id))
                return;
            send(QJsonArray{"CLOSE", id});
            finish(id, QStringLiteral("timed out"));
            // A relay that sits on a request will sit on the next one too.
            fail(QStringLiteral("timed out"));
        });
        timer->start(ask.timeoutMs < 0 ? m_limits.subscriptionTimeoutMs : ask.timeoutMs);
        Subscription subscription;
        subscription.ask = ask;
        subscription.timer = timer;
        m_subscriptions.insert(id, subscription);
        QJsonArray request{"REQ", id};
        for (const QJsonObject &filter : ask.part().filters())
            request << filter;
        send(request);
    }

    // Asks for what is left in a new subscription, once the relay has ended
    // this one. Each time there are fewer filters in a REQ, fewer kinds, or
    // fewer pairs left than before, so a relay cannot keep it going.
    void askAgain(const QString &id) {
        Subscription last = m_subscriptions.take(id);
        if (!last.timer)
            return;
        last.ask.timeoutMs = qMax(0, last.timer->remainingTime());
        last.timer->stop();
        last.timer->deleteLater();
        subscribe(last.ask);
    }

    void send(const QJsonArray &message) {
        if (m_connected)
            m_socket.sendTextMessage(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)));
    }

    void received(const QString &text) {
        QByteArray bytes = text.toUtf8();
        // QJsonDocument drops a byte order mark that starts a string, which
        // would change the event's hash. Valid JSON has one only inside a
        // string, where the escape means the same.
        bytes.replace("\xEF\xBB\xBF", "\\ufeff");
        const QJsonArray message = QJsonDocument::fromJson(bytes).array();
        bytes.clear();
        if (message.size() < 2 || !message.at(0).isString() || !message.at(1).isString())
            return;
        const QString type = message.at(0).toString(), id = message.at(1).toString();
        const auto subscription = m_subscriptions.find(id);
        if (subscription == m_subscriptions.end())
            return;
        subscription->heard = true;
        if (type == QLatin1String("EVENT") && message.size() >= 3) {
            subscription->sentEvent = true;
            const auto event = NostrEvent::fromJson(message.at(2));
            if (event && m_pool && !m_pool->accept(m_batch, subscription->ask.query, *event)) {
                m_hostile = true;
                fail(QStringLiteral("sent an event with a bad id or signature"));
            }
        } else if (type == QLatin1String("EOSE")) {
            m_answered = true;
            Ask &ask = subscription->ask;
            const qsizetype pairs = ask.part().dTags.size();
            const bool more = pairs < ask.left.dTags.size();
            if (more) {
                ask.left.dTags.remove(0, pairs);
                ask.answered = true;
            }
            send(QJsonArray{"CLOSE", id});
            if (more)
                askAgain(id);
            else
                finish(id, {});
        } else if (type == QLatin1String("CLOSED")) {
            m_answered = true;
            const QString reason =
                message.size() >= 3 ? FeedParser::cleanText(message.at(2).toString().left(400)).left(200) : QString();
            // A relay that wants authentication (NIP-42) or keeps the
            // events to some will not send them to this app, which never
            // authenticates; one that sent an event first or gives another
            // reason, such as "rate-limited:", may still hold more, and so
            // may one that answered for some of the pairs, or that was asked
            // for only some of those left and so never refused the rest.
            Ask &ask = subscription->ask;
            const NostrQuery part = ask.part();
            bool refused = !subscription->sentEvent && !ask.answered && part.dTags.size() == ask.left.dTags.size()
                && (reason.startsWith(QLatin1String("auth-required:"))
                    || reason.startsWith(QLatin1String("restricted:")));
            // A relay that does not serve one kind refuses the whole
            // request, though it may hold a newer event of the others, so it
            // is asked again without that kind, until it answers or no kind
            // is left; one that takes fewer filters in a REQ is asked for
            // half as many at a time. Only a relay not the pool's own: one
            // that is is a setup to fix (relayDone()).
            if (!subscription->sentEvent && m_batch->queries.at(ask.query).untrusted.contains(m_relay)) {
                if (part.dTags.size() > 1 && refusedFilterCount(reason) == part.dTags.size()) {
                    ask.maxFilters = part.dTags.size() / 2;
                    askAgain(id);
                    return;
                }
                if (const int kind = refusedKind(reason); kind >= 0 && part.kinds.contains(kind)) {
                    ask.refusedKinds.insert(kind);
                    if (const auto rest = ask.left.without({kind})) {
                        ask.left = *rest;
                        askAgain(id);
                        return;
                    }
                    // It answered for every kind it did not refuse.
                    if (ask.answered) {
                        finish(id, {});
                        return;
                    }
                    refused = true;
                }
            }
            finish(id, reason.isEmpty() ? QStringLiteral("closed the subscription") : reason, refused);
        }
    }

    void finish(const QString &id, const QString &error, bool refused = false) {
        const auto subscription = m_subscriptions.take(id);
        if (!subscription.timer)
            return;
        subscription.timer->stop();
        subscription.timer->deleteLater();
        report(subscription.ask.query, error, refused, subscription.ask.refusedKinds);
    }

    // The relay closed the connection or it broke. Subscriptions it had
    // already answered in part fail, since asking again might bring the same
    // message that broke it; the rest, and the queries still waiting, go out
    // again on a new connection, a couple of times.
    void dropped() {
        if (!m_failure.isEmpty() || (!m_connected && m_dialer.next()))
            return;
        if (!m_connected || m_hostile || m_reconnects >= maxReconnects) {
            fail(m_socket.closeReason().isEmpty() ? QStringLiteral("connection closed") : m_socket.closeReason());
            return;
        }
        ++m_reconnects;
        m_connected = false;
        const auto subscriptions = std::exchange(m_subscriptions, {});
        for (Subscription subscription : subscriptions) {
            // As when it is asked again on the same connection.
            if (subscription.ask.timeoutMs >= 0)
                subscription.ask.timeoutMs = qMax(0, subscription.timer->remainingTime());
            subscription.timer->stop();
            subscription.timer->deleteLater();
            if (subscription.heard)
                report(subscription.ask.query, QStringLiteral("connection closed"));
            else
                m_queued << subscription.ask;
        }
        // Not from inside the socket's own signal, and not once the pool
        // (perhaps deleted by a report above) has let go of this connection.
        QTimer::singleShot(0, this, [this] {
            if (m_pool && m_failure.isEmpty() && !m_connected)
                open();
        });
    }

    void fail(const QString &error) {
        if (!m_failure.isEmpty())
            return;
        m_failure = FeedParser::cleanText(error.left(400)).left(200);
        if (m_failure.isEmpty())
            m_failure = QStringLiteral("connection failed");
        m_connectTimer.stop();
        m_dialer.stop();
        // Nothing more is wanted from this relay in this batch.
        m_socket.disconnect(this);
        m_socket.abort();
        m_connected = false;
        const QList<Ask> queued = std::exchange(m_queued, {});
        const auto subscriptions = std::exchange(m_subscriptions, {});
        for (const Subscription &subscription : subscriptions) {
            subscription.timer->stop();
            subscription.timer->deleteLater();
        }
        // The pool may end the batch while these run; the connection itself
        // is only ever deleted later, so its members stay valid.
        for (const Ask &waiting : queued)
            report(waiting.query, m_failure);
        for (const Subscription &subscription : subscriptions)
            report(subscription.ask.query, m_failure);
    }

    void report(int query, const QString &error, bool refused = false, const QSet<int> &refusedKinds = {}) {
        if (m_pool)
            m_pool->relayDone(m_batch, query, m_relay, error, m_reached, refused, refusedKinds);
    }

    static constexpr int maxReconnects = 2;
    QString m_relay;
    const bool m_checked;
    RelayPool *m_pool;
    std::shared_ptr<Batch> m_batch;
    const Limits m_limits;
    QWebSocket m_socket;
    RelayDialer m_dialer{&m_socket, [this](const QString &error) { fail(error); }};
    QTimer m_connectTimer;
    bool m_connected = false;
    // Since it last connected.
    QElapsedTimer m_connectedFor;
    // Connected at least once in this batch.
    bool m_reached = false;
    // Sent an EOSE or CLOSED in this batch.
    bool m_answered = false;
    bool m_hostile = false;
    int m_reconnects = 0;
    QString m_failure;
    // Waiting for the connection.
    QList<Ask> m_queued;
    QHash<QString, Subscription> m_subscriptions;
};

RelayPool::RelayPool(QObject *parent) : QObject(parent) {}

RelayPool::~RelayPool() {
    // A callback may be deleting the pool from inside a connection's own
    // signal, so the connections outlive it a little, detached.
    for (const auto &batch : std::as_const(m_batches)) {
        batch->over = true;
        for (const QPointer<Connection> &connection : std::as_const(batch->connections))
            if (connection)
                connection->retire();
    }
}

QStringList RelayPool::defaultRelays() {
    // The web app's fallback relays.
    return {QStringLiteral("wss://relay.damus.io"), QStringLiteral("wss://relay.primal.net"),
            QStringLiteral("wss://nos.lol"), QStringLiteral("wss://relay.snort.social")};
}

QStringList RelayPool::configuredRelays() {
    if (!qEnvironmentVariableIsSet("READSTR_RELAYS"))
        return defaultRelays();
    // A list that is empty or names no usable relay is a mistake, and
    // falling back to the public relays would send every followed author to
    // them; it is used as it is, so queries fail and say why.
    const QString configured = qEnvironmentVariable("READSTR_RELAYS");
    QStringList relays;
    static const QRegularExpression separator(QStringLiteral("[\\s,]+"));
    for (const QString &entry : configured.split(separator, Qt::SkipEmptyParts))
        if (isUsableRelay(QUrl(entry, QUrl::StrictMode)) && !relays.contains(entry))
            relays << entry;
    return relays;
}

bool RelayPool::isUsableRelay(const QUrl &url) {
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty())
        return false;
    const QString scheme = url.scheme().toLower();
    if (scheme == QLatin1String("wss"))
        return true;
    // Cleartext only where nothing on the network can see or change it.
    return scheme == QLatin1String("ws")
        && (url.host() == QLatin1String("localhost") || QHostAddress(url.host()).isLoopback());
}

bool RelayPool::isPublicRelay(const QUrl &url, HintSource source) {
#ifdef READSTR_TESTS
    if (publicRelaysForTests.contains(url.toString(QUrl::FullyEncoded)))
        return true;
#endif
    const QString host = bareHost(url);
    return url.isValid() && url.scheme().toLower() == QLatin1String("wss") && url.userInfo().isEmpty()
        && !host.isEmpty() && !Fetcher::isLocalHost(host) && Fetcher::overlayNetwork(host).isEmpty()
        && (source == HintSource::Own || !Fetcher::isHomeNetworkName(host));
}

QUrl RelayPool::relayUrl(const QString &relay) {
    QUrl url(relay.trimmed(), QUrl::StrictMode);
    if (url.path() == QLatin1String("/"))
        url.setPath({});
    if (url.scheme() == QLatin1String("wss") && url.port() == 443)
        url.setPort(-1);
    QString host = url.host();
    if (host.endsWith('.')) {
        while (host.endsWith('.'))
            host.chop(1);
        url.setHost(host);
    }
    return url;
}

QString RelayPool::relayKey(const QString &relay) {
    return relayUrl(relay).toString(QUrl::FullyEncoded);
}

QString RelayPool::shownRelay(const QString &relay) {
    return QUrl(relay).toString(QUrl::FullyEncoded | QUrl::RemoveQuery | QUrl::RemoveFragment);
}

void RelayPool::queryEachHeld(const QList<NostrQuery> &queries,
                              std::function<void(qsizetype, const NostrResult &, const Release &)> each,
                              std::function<void()> finished) {
    auto batch = std::make_shared<Batch>();
    for (const NostrQuery &query : queries) {
        Batch::Query state;
        state.query = query;
        batch->queries << state;
    }
    batch->each = std::move(each);
    batch->finished = std::move(finished);
    m_batches << batch;
    if (queries.isEmpty()) {
        QMetaObject::invokeMethod(
            this,
            [this, batch] {
                m_batches.removeOne(batch);
                if (batch->finished && !batch->over)
                    batch->finished();
            },
            Qt::QueuedConnection);
        return;
    }
    pump(batch);
}

void RelayPool::queryEach(const QList<NostrQuery> &queries,
                          const std::function<void(qsizetype, const NostrResult &)> &each) {
    QEventLoop loop;
    queryEachHeld(
        queries,
        [&each](qsizetype index, const NostrResult &result, const Release &release) {
            each(index, result);
            release();
        },
        [&loop] { loop.quit(); });
    loop.exec();
}

NostrResult RelayPool::query(const NostrQuery &query) {
    NostrResult out;
    queryEach({query}, [&out](qsizetype, const NostrResult &result) { out = result; });
    return out;
}

void RelayPool::pump(const std::shared_ptr<Batch> &batch) {
    // The pool's own relays, which a query of the same batch may also name
    // as someone else's hint, and whose connection is never checked.
    std::optional<QSet<QString>> own;
    const auto isOwn = [&](const QString &key) {
        if (!own) {
            own.emplace();
            for (const QString &mine : relays())
                own->insert(relayKey(mine));
        }
        return own->contains(key);
    };
    while (!batch->over && batch->open < qMax(1, m_limits.maxOpenQueries) && batch->next < batch->queries.size()) {
        const int index = batch->next++;
        ++batch->open;
        Batch::Query &state = batch->queries[index];
        state.startedAt = QDateTime::currentDateTimeUtc();
        // Connections this query would add, which exist only after the loop.
        int opening = 0;
        auto add = [&](const QString &candidate, bool trusted) {
            const QUrl url = relayUrl(candidate);
            const QString key = url.toString(QUrl::FullyEncoded);
            if (!(trusted ? isUsableRelay(url) : isPublicRelay(url, state.query.hintSource))
                || state.relays.contains(key) || state.relays.size() >= m_limits.maxRelays)
                return;
            const bool checked = !trusted && state.query.hintSource == HintSource::Others && !isOwn(key);
            const bool known = batch->connections.contains({key, checked});
            if (!trusted && !known && batch->connections.size() + opening >= m_limits.maxConnections) {
                // It may hold what the others lack, so the result cannot
                // count as complete.
                state.deferred = true;
                return;
            }
            opening += !known;
            state.relays << key;
            if (!trusted)
                state.untrusted.insert(key);
            if (checked)
                state.checked.insert(key);
        };
        if (!state.query.extraRelaysOnly)
            for (const QString &relay : relays())
                add(relay, true);
        for (const QString &relay : std::as_const(state.query.extraRelays))
            add(relay, false);
        if (state.relays.isEmpty()) {
            QMetaObject::invokeMethod(
                this, [this, batch, index] { deliver(batch, index, QStringLiteral("no usable relays")); },
                Qt::QueuedConnection);
            continue;
        }
        if (state.query.startInGrace)
            startGrace(batch, index);
        for (const QString &relay : std::as_const(state.relays)) {
            const bool checked = state.checked.contains(relay);
            QPointer<Connection> &connection = batch->connections[{relay, checked}];
            if (!connection)
                connection = new Connection(relay, checked, this, batch);
            connection->add(index);
        }
    }
}

bool RelayPool::accept(const std::shared_ptr<Batch> &batch, int queryIndex, const NostrEvent &event) {
    Batch::Query &state = batch->queries[queryIndex];
    // Not what was asked for: a careless relay, or one ignoring the filter.
    // Dropped before anything costly.
    if (state.delivered || event.pubkey != state.query.author || !state.query.kinds.contains(event.kind)
        || event.createdAt < state.query.since
        || event.createdAt > QDateTime::currentSecsSinceEpoch() + maxClockSkew
        || (!state.query.dTags.isEmpty()
            && !state.query.dTags.contains(std::pair(event.kind, (event.kind >= 30000 && event.kind < 40000)
                                                                     ? event.tag(QStringLiteral("d"))
                                                                     : QString()))))
        return true;
    const QString address = replaceableKey(event);
    const qsizetype maxContentLength =
        state.query.maxContentLengthByKind.value(event.kind, state.query.maxContentLength);
    if (maxContentLength > 0 && event.content.size() > maxContentLength) {
        // Noted so the result can say it was refused, should no version of
        // its address that fits come. Only the newest one per address is
        // kept, since the sync judges it against its watermark, and only a
        // version newer than the one held is verified, which keeps a relay
        // from claiming a refusal with a forged event without hashing every
        // oversized copy.
        if (address.isEmpty() || state.events.contains(address))
            return true;
        const auto held = state.oversized.constFind(address);
        if (held != state.oversized.cend() && (held->id == event.id || !event.isNewerThan(*held)))
            return true;
        if (!event.verify())
            return false;
        NostrEvent stripped;
        stripped.id = event.id;
        stripped.pubkey = event.pubkey;
        stripped.createdAt = event.createdAt;
        stripped.kind = event.kind;
        stripped.tags = {{QStringLiteral("d"), event.tag(QStringLiteral("d"))}};
        state.oversized.insert(address, stripped);
        return true;
    }
    const QString key = address.isEmpty() ? event.id : address;
    const auto existing = state.events.constFind(key);
    if (existing != state.events.cend() && (existing->id == event.id || !event.isNewerThan(*existing)))
        return true;
    if (!event.verify())
        return false;
    const qint64 size = event.size();
    const qint64 freed = existing != state.events.cend() ? existing->size() : 0;
    if ((existing == state.events.cend() && state.events.size() >= m_limits.maxEventsPerQuery)
        || state.bytes - freed + size > m_limits.maxBytesPerQuery) {
        state.truncated = true;
        return true;
    }
    state.bytes += size - freed;
    state.events.insert(key, event);
    return true;
}

void RelayPool::relayDone(const std::shared_ptr<Batch> &batch, int queryIndex, const QString &relay,
                          const QString &error, bool reached, bool refused, const QSet<int> &refusedKinds) {
    if (batch->over)
        return;
    Batch::Query &state = batch->queries[queryIndex];
    if (state.delivered)
        return;
    state.done.insert(relay);
    for (int kind : refusedKinds)
        state.refusedKinds[kind].insert(relay);
    if (error.isEmpty()) {
        ++state.answered;
        state.answeredRelays.insert(relay);
    } else {
        state.errors << shownRelay(relay) + ": " + error;
        // A relay of the pool's own that refuses is a setup to fix, and may
        // hold what this pull missed, so it is not let off.
        if (!reached || (refused && state.untrusted.contains(relay)))
            ++state.unreachable;
        else
            state.unanswered << std::pair(relay, error);
    }
    if (state.done.size() >= state.relays.size()) {
        deliver(batch, queryIndex, {});
        return;
    }
    // Once one relay has answered, the rest get a little longer rather than
    // the whole timeout, so one slow relay does not hold up every author.
    if (state.answered == 1 && error.isEmpty())
        startGrace(batch, queryIndex);
}

void RelayPool::startGrace(const std::shared_ptr<Batch> &batch, int queryIndex) {
    Batch::Query &state = batch->queries[queryIndex];
    if (state.grace)
        return;
    state.grace = new QTimer(this);
    state.grace->setSingleShot(true);
    connect(state.grace, &QTimer::timeout, this, [this, batch, queryIndex] {
        Batch::Query &state = batch->queries[queryIndex];
        if (state.delivered)
            return;
        int left = 0;
        if (state.query.waitForConnecting && !state.query.startInGrace && !std::exchange(state.extended, true))
            for (const QString &relay : std::as_const(state.relays))
                if (const QPointer<Connection> connection =
                        batch->connections.value({relay, state.checked.contains(relay)});
                    connection && !state.done.contains(relay))
                    left = qMax(left, connection->graceLeft());
        if (left > 0)
            state.grace->start(left);
        else
            deliver(batch, queryIndex, {});
    });
    state.grace->start(m_limits.graceMs);
}

void RelayPool::deliver(const std::shared_ptr<Batch> &batch, int queryIndex, const QString &error) {
    if (batch->over)
        return;
    Batch::Query &state = batch->queries[queryIndex];
    if (state.delivered)
        return;
    state.delivered = true;
    if (state.grace)
        state.grace->deleteLater();
    for (const QString &relay : std::as_const(state.relays))
        if (const QPointer<Connection> connection = batch->connections.value({relay, state.checked.contains(relay)})) {
            // A follow-up's grace ends before a connection times out, so a
            // relay still connecting then is counted as one that failed to.
            // Should it connect later, it still never answered this pull, so
            // a publish after it leaves the relay out (answeredRelays).
            if (state.query.startInGrace && connection->connecting())
                ++state.unreachable;
            else if (!state.done.contains(relay))
                state.unanswered << std::pair(relay, QString());
            connection->cancel(queryIndex);
        }

    NostrResult result;
    result.startedAt = state.startedAt;
    result.events = state.events.values();
    result.relays = int(state.relays.size());
    result.answered = state.answered;
    result.unreachable = state.unreachable;
    result.answeredRelays = state.answeredRelays;
    result.refusedKinds = state.refusedKinds;
    result.unanswered = state.unanswered;
    result.truncated = state.truncated;
    result.deferred = state.deferred;
    for (auto it = state.oversized.cbegin(); it != state.oversized.cend(); ++it)
        if (!state.events.contains(it.key()))
            result.oversized << it.value();
    if (!error.isEmpty())
        result.error = error;
    else if (!state.answered)
        result.error = state.errors.isEmpty() ? QStringLiteral("no relay answered") : state.errors.join("; ");
    state.events.clear();
    auto released = std::make_shared<bool>(false);
    QPointer<RelayPool> self(this);
    const Release release = [self, batch, released] {
        if (*released || !self || batch->over)
            return;
        *released = true;
        --batch->open;
        if (++batch->released < batch->queries.size()) {
            self->pump(batch);
            return;
        }
        batch->over = true;
        self->m_batches.removeOne(batch);
        // Detached before `finished`, which may delete the pool and would
        // otherwise take the connections, perhaps one still running, with it.
        for (const QPointer<Connection> &connection : std::as_const(batch->connections))
            if (connection)
                connection->retire();
        if (batch->finished)
            batch->finished();
    };
    batch->each(queryIndex, result, release);
}

int PublishResult::accepted() const {
    int count = 0;
    for (const Relay &relay : relays)
        count += relay.accepted;
    return count;
}

QString PublishResult::error() const {
    if (ok())
        return {};
    if (relays.isEmpty())
        return QStringLiteral("no usable relays");
    QStringList reasons;
    for (const Relay &relay : relays)
        reasons << RelayPool::shownRelay(relay.relay) + ": " + relay.message;
    return reasons.join(QStringLiteral("; "));
}

// One event sent to a few relays, each on its own WebSocket, which ends at
// the relay's OK for it, a failure to connect, the socket's end, or the
// timeout, whichever comes first. Once every relay has ended, `done` runs
// from the event loop, and the publication lets go of the pool and goes.
class RelayPool::Publication : public QObject {
public:
    // `checked`: the relays someone else named, whose addresses are checked
    // before they are opened (RelayDialer).
    Publication(RelayPool *pool, const NostrEvent &event, const QStringList &relays, const QSet<QString> &checked,
                std::function<void(const PublishResult &)> done, std::function<bool()> stillWanted)
        : QObject(pool), m_pool(pool), m_id(event.id), m_done(std::move(done)),
          m_stillWanted(std::move(stillWanted)) {
        const Limits limits = pool->limits();
        const QString message = QString::fromUtf8(
            QJsonDocument(QJsonArray{"EVENT", event.toJson()}).toJson(QJsonDocument::Compact));
        // Every relay is listed before any socket opens, as one may fail
        // there and then, and the publication must not end before the rest.
        for (const QString &relay : relays)
            m_result.relays << PublishResult::Relay{relay, false, {}};
        for (qsizetype i = 0; i < relays.size(); ++i) {
            auto *socket = new QWebSocket(QString(), QWebSocketProtocol::VersionLatest, this);
            // Only OK and NOTICE are wanted, both short.
            socket->setMaxAllowedIncomingMessageSize(64 * 1024);
            socket->setMaxAllowedIncomingFrameSize(64 * 1024);
            auto *timer = new QTimer(this);
            timer->setSingleShot(true);
            m_sockets << socket;
            m_timers << timer;
            m_dialers << new RelayDialer(socket, [this, i](const QString &error) { end(i, false, error); }, this);
            connect(timer, &QTimer::timeout, this, [this, i] {
                end(i, false,
                    m_sockets.at(i)->state() == QAbstractSocket::ConnectedState ? QStringLiteral("timed out")
                                                                                : QStringLiteral("timed out connecting"));
            });
            connect(socket, &QWebSocket::connected, this, [this, i, message, limits] {
                if (m_stillWanted && !m_stillWanted()) {
                    m_result.cancelled = true;
                    end(i, false, QStringLiteral("no longer wanted"));
                    return;
                }
                m_timers.at(i)->start(limits.publishTimeoutMs);
                m_sockets.at(i)->sendTextMessage(message);
            });
            connect(socket, &QWebSocket::disconnected, this, [this, i] {
                if (m_dialers.at(i)->next())
                    return;
                const QString reason = m_sockets.at(i)->closeReason();
                end(i, false, reason.isEmpty() ? QStringLiteral("connection closed") : reason);
            });
            connect(socket, &QWebSocket::errorOccurred, this, [this, i] {
                if (!m_dialers.at(i)->next())
                    end(i, false, m_sockets.at(i)->errorString());
            });
            connect(socket, &QWebSocket::textMessageReceived, this,
                    [this, i](const QString &text) { received(i, text); });
            timer->start(limits.connectTimeoutMs);
            m_dialers.at(i)->open(QUrl(relays.at(i)), checked.contains(relays.at(i)));
        }
        if (relays.isEmpty())
            finish();
    }

private:
    void received(qsizetype index, const QString &text) {
        const QJsonArray message = QJsonDocument::fromJson(text.toUtf8()).array();
        // ["OK", <event id>, <accepted>, <message>], NIP-01; anything else,
        // a NOTICE or another event's OK, is not the answer.
        if (message.size() < 3 || message.at(0).toString() != QLatin1String("OK")
            || message.at(1).toString() != m_id || !message.at(2).isBool())
            return;
        const QString reason = FeedParser::cleanText(message.at(3).toString().left(400)).left(200);
        const bool accepted = message.at(2).toBool();
        end(index, accepted, reason.isEmpty() && !accepted ? QStringLiteral("refused the event") : reason);
    }

    void end(qsizetype index, bool accepted, const QString &message) {
        if (m_ended.contains(index))
            return;
        m_ended.insert(index);
        PublishResult::Relay &relay = m_result.relays[index];
        relay.accepted = accepted;
        relay.message = FeedParser::cleanText(message.left(400)).left(200);
        if (relay.message.isEmpty() && !accepted)
            relay.message = QStringLiteral("connection failed");
        m_timers.at(index)->stop();
        m_dialers.at(index)->stop();
        QWebSocket *socket = m_sockets.at(index);
        socket->disconnect(this);
        if (socket->state() == QAbstractSocket::ConnectedState)
            socket->close();
        else
            socket->abort();
        if (m_ended.size() == m_result.relays.size())
            finish();
    }

    void finish() {
        // Let go of the pool first, so `done` may delete it.
        setParent(nullptr);
        QTimer::singleShot(0, this, [this] {
            const QPointer<RelayPool> pool = m_pool;
            const auto done = std::move(m_done);
            const PublishResult result = m_result;
            deleteLater();
            if (pool && done)
                done(result);
        });
    }

    QPointer<RelayPool> m_pool;
    QString m_id;
    std::function<void(const PublishResult &)> m_done;
    std::function<bool()> m_stillWanted;
    PublishResult m_result;
    QList<QWebSocket *> m_sockets;
    QList<QTimer *> m_timers;
    QList<RelayDialer *> m_dialers;
    QSet<qsizetype> m_ended;
};

void RelayPool::publish(const NostrEvent &event, const QStringList &extraRelays,
                        std::function<void(const PublishResult &)> done, std::function<bool()> stillWanted,
                        HintSource source, const std::optional<QSet<QString>> &only) {
    // As a query picks them: the configured relays, then the public ones
    // an nprofile named, each once.
    QStringList chosen;
    QSet<QString> checked;
    const auto add = [&](const QString &candidate, bool trusted) {
        const QUrl url = relayUrl(candidate);
        const QString key = url.toString(QUrl::FullyEncoded);
        if ((trusted ? isUsableRelay(url) : isPublicRelay(url, source)) && !chosen.contains(key)
            && (!only || only->contains(key)) && chosen.size() < m_limits.maxRelays) {
            chosen << key;
            if (!trusted && source == HintSource::Others)
                checked.insert(key);
        }
    };
    for (const QString &relay : relays())
        add(relay, true);
    for (const QString &relay : extraRelays)
        add(relay, false);
    new Publication(this, event, chosen, checked, std::move(done), std::move(stillWanted));
}
