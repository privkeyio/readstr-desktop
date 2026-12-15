#include "videoproxy.h"

#include <QHostInfo>
#include <QNetworkProxy>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>

#include "fetcher.h"

#include <atomic>
#include <cctype>
#include <cerrno>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <utility>
#include <fcntl.h>
#include <linux/capability.h>
#include <linux/securebits.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>
#if __has_include(<linux/landlock.h>)
#include <linux/landlock.h>
#endif

// Built against headers that know Landlock's network rules (Linux 6.7), or
// mpv cannot be confined however new the kernel, and landlockAbi() says so
// rather than report an ABI this build cannot use.
#if defined(SYS_landlock_create_ruleset) && defined(SYS_landlock_add_rule) && defined(SYS_landlock_restrict_self) \
    && defined(LANDLOCK_CREATE_RULESET_VERSION) && defined(LANDLOCK_ACCESS_NET_CONNECT_TCP)
#define READSTR_LANDLOCK_NET 1
#endif

namespace {
QByteArray reasonPhrase(int status) {
    switch (status) {
    case 400: return "Bad Request";
    case 403: return "Forbidden";
    case 408: return "Request Timeout";
    case 431: return "Request Header Fields Too Large";
    case 502: return "Bad Gateway";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default: return "Error";
    }
}

QByteArray response(int status, const QByteArray &why) {
    const QByteArray body = why + '\n';
    return "HTTP/1.1 " + QByteArray::number(status) + ' ' + reasonPhrase(status)
        + "\r\nContent-Type: text/plain\r\nContent-Length: " + QByteArray::number(body.size())
        + "\r\nConnection: close\r\n\r\n" + body;
}

// A token's characters (RFC 9110), which a method and a header's name are
// made of.
bool isToken(const QByteArray &text) {
    if (text.isEmpty())
        return false;
    static const QByteArray marks = "!#$%&'*+-.^_`|~";
    for (const char c : text)
        if (!(std::isalnum(static_cast<unsigned char>(c)) || marks.contains(c)))
            return false;
    return true;
}

// Whether `text` holds a control character other than a tab, which no
// request line or header value may carry.
bool hasControl(const QByteArray &text) {
    for (const char c : text)
        if ((static_cast<unsigned char>(c) < 0x20 && c != '\t') || c == 0x7f)
            return true;
    return false;
}

// The port `authority` (host:port, or [IPv6]:port) names: 0 when it names
// none, and -1 when what follows its colon is not a port. A port is the
// digits of a number from 1 to 65535 alone, without a sign, white space or a
// leading zero, so no two spellings name the same port.
int authorityPort(const QByteArray &authority) {
    const qsizetype bracket = authority.startsWith('[') ? authority.indexOf(']') : 0;
    if (bracket < 0)
        return -1;
    const qsizetype colon = authority.indexOf(':', bracket);
    if (colon < 0)
        return bracket > 0 && bracket != authority.size() - 1 ? -1 : 0;
    const QByteArray digits = authority.mid(colon + 1);
    if (digits.isEmpty() || digits.size() > 5 || digits.front() == '0')
        return -1;
    for (const char c : digits)
        if (c < '0' || c > '9')
            return -1;
    const int port = digits.toInt();
    return port <= 65535 ? port : -1;
}

// Headers about this hop alone, which are not sent on: the client's to the
// proxy, and the ones the proxy sets itself.
bool isHopHeader(const QByteArray &name) {
    static const QList<QByteArray> hop = {"host", "connection", "proxy-connection", "keep-alive",
                                          "proxy-authorization", "te", "trailer", "upgrade"};
    return hop.contains(name.toLower());
}
}

// One client connection: its request head is read and checked, the host is
// looked up and checked, and the connection to one of its checked addresses
// is relayed, until either side closes.
class VideoProxy::Connection : public QObject {
public:
    Connection(QTcpSocket *client, const Limits &limits, std::shared_ptr<int> count, QObject *parent)
        : QObject(parent), m_client(client), m_limits(limits), m_count(std::move(count)) {
        ++*m_count;
        m_client->setParent(this);
        m_client->setReadBufferSize(m_limits.bufferBytes);
        m_timer.setSingleShot(true);
        connect(&m_timer, &QTimer::timeout, this, &Connection::timedOut);
        connect(m_client, &QTcpSocket::readyRead, this, &Connection::clientReadable);
        connect(m_client, &QTcpSocket::bytesWritten, this, [this] {
            if (m_state == State::Relaying) {
                moved();
                pump(m_upstream, m_client);
            }
        });
        connect(m_client, &QTcpSocket::disconnected, this, &Connection::finish);
        connect(m_client, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
            if (error != QAbstractSocket::RemoteHostClosedError)
                finish();
        });
        m_timer.start(m_limits.headTimeoutMs);
        clientReadable();
    }

    ~Connection() override {
        if (m_lookup >= 0)
            QHostInfo::abortHostLookup(m_lookup);
        --*m_count;
    }

private:
    enum class State { Head, LookingUp, Connecting, Relaying, Done };

    void clientReadable() {
        switch (m_state) {
        case State::Head:
            readHead();
            break;
        case State::Relaying:
            if (m_tunnel)
                pump(m_client, m_upstream);
            else
                // A plain request is sent on whole, and nothing that follows
                // it on this connection goes to the same host: it may be
                // meant for another one.
                m_client->readAll();
            break;
        default:
            // Held in the read buffer, which stops filling at its limit,
            // until the tunnel is open.
            break;
        }
    }

    void readHead() {
        m_head += m_client->read(m_limits.maxHeadBytes - m_head.size());
        const qsizetype end = m_head.indexOf("\r\n\r\n");
        if (end < 0) {
            if (m_head.size() >= m_limits.maxHeadBytes)
                refuse(431, "the request's head is too large");
            return;
        }
        // What came after the head, which only a tunnel sends on.
        m_early = m_head.mid(end + 4);
        m_head.truncate(end);
        parse();
    }

    void parse() {
        // The head was cut before its final CRLF, so its last line has none.
        const QList<QByteArray> lines = m_head.split('\n');
        QList<QByteArray> clean;
        for (qsizetype i = 0; i < lines.size(); ++i) {
            const QByteArray &line = lines.at(i);
            const bool last = i == lines.size() - 1;
            if (!last && !line.endsWith('\r'))
                return refuse(400, "a line of the request does not end with CRLF");
            // The last line keeps any CR, which the control check refuses.
            clean << (last ? line : line.chopped(1));
        }

        const QList<QByteArray> request = clean.constFirst().split(' ');
        if (request.size() != 3 || !isToken(request.at(0)) || request.at(1).isEmpty() || hasControl(request.at(1))
            || (request.at(2) != "HTTP/1.1" && request.at(2) != "HTTP/1.0"))
            return refuse(400, "the request line is not HTTP");
        QList<QPair<QByteArray, QByteArray>> headers;
        for (qsizetype i = 1; i < clean.size(); ++i) {
            const QByteArray &line = clean.at(i);
            const qsizetype colon = line.indexOf(':');
            // A line that starts with white space continues the one before
            // (obsolete folding), which RFC 9112 has a proxy refuse.
            if (colon <= 0 || !isToken(line.left(colon)) || hasControl(line))
                return refuse(400, "a header of the request is not HTTP");
            headers.append({line.left(colon), line.mid(colon + 1).trimmed()});
        }

        const QByteArray &method = request.at(0);
        const QByteArray &target = request.at(1);
        if (method == "CONNECT")
            return parseConnect(target);
        if (method != "GET" && method != "HEAD")
            return refuse(403, "only GET, HEAD and CONNECT are taken");
        parsePlain(method, target, request.at(2), headers);
    }

    void parseConnect(const QByteArray &target) {
        // host:port, with an IPv6 address in brackets, as an https URL's
        // authority is.
        const QUrl url = QUrl::fromEncoded("https://" + target + '/', QUrl::StrictMode);
        const int port = authorityPort(target);
        if (!url.isValid() || url.host().isEmpty() || port < 1 || url.port() != port || !url.userInfo().isEmpty()
            || url.path() != QLatin1String("/") || target.contains('/') || target.contains('@'))
            return refuse(400, "CONNECT needs a host and a port");
        // Any port, since what makes a host safe to reach is its address,
        // checked below, and video is served on ports other than 443 too.
        m_port = quint16(port);
        m_tunnel = true;
        check(url);
    }

    void parsePlain(const QByteArray &method, const QByteArray &target, const QByteArray &version,
                    const QList<QPair<QByteArray, QByteArray>> &headers) {
        if (!target.toLower().startsWith("http://"))
            return refuse(403, "only http URLs in absolute form are taken; https goes through CONNECT");
        const QUrl url = QUrl::fromEncoded(target, QUrl::StrictMode);
        if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() || url.hasFragment())
            return refuse(400, "the request's URL is not valid");
        for (const auto &[name, value] : headers) {
            const QByteArray lower = name.toLower();
            // The body would go nowhere: nothing but the head is sent on.
            if (lower == "transfer-encoding" || (lower == "content-length" && value != "0"))
                return refuse(400, "a GET or HEAD with a body is not taken");
        }

        // The path and query as given, in origin form.
        const qsizetype authorityEnd = [&target] {
            for (qsizetype i = 7; i < target.size(); ++i)
                if (target.at(i) == '/' || target.at(i) == '?')
                    return i;
            return target.size();
        }();
        // Any port, as for CONNECT, but spelled as one.
        const int port = authorityPort(target.mid(7, authorityEnd - 7));
        if (port < 0 || url.port(80) != (port == 0 ? 80 : port))
            return refuse(400, "the request's URL is not valid");
        m_port = port == 0 ? 80 : quint16(port);
        QByteArray path = target.mid(authorityEnd);
        if (!path.startsWith('/'))
            path.prepend('/');
        QByteArray host = url.host(QUrl::FullyEncoded).toLatin1();
        if (host.contains(':'))
            host = '[' + host + ']';
        if (m_port != 80)
            host += ':' + QByteArray::number(m_port);

        // A Connection header names more headers that are for this hop alone
        // (RFC 9110 7.6.1), which go no further than the hop headers do.
        QList<QByteArray> named;
        for (const auto &[name, value] : headers)
            if (name.compare("connection", Qt::CaseInsensitive) == 0
                || name.compare("proxy-connection", Qt::CaseInsensitive) == 0)
                for (const QByteArray &token : value.split(','))
                    named << token.trimmed().toLower();
        m_send = method + ' ' + path + ' ' + version + "\r\nHost: " + host + "\r\n";
        for (const auto &[name, value] : headers)
            if (!isHopHeader(name) && !named.contains(name.toLower()))
                m_send += name + ": " + value + "\r\n";
        m_send += "Connection: close\r\n\r\n";
        m_early.clear();
        check(url);
    }

    void check(const QUrl &url) {
        const QString host = url.host();
        // Judging an overlay name asks for its proxy, which can block, so
        // the time to connect counts from before it.
        m_timer.start(m_limits.connectTimeoutMs);
        if (const QString overlay = Fetcher::refusedOverlayHost(url, &m_proxy); !overlay.isEmpty())
            return refuse(403, "refused " + overlay.toUtf8());
        if (Fetcher::isLocalHost(host) || Fetcher::isHomeNetworkName(host))
            return refuse(403, "refused a host on this machine or the local network");
        // A timer past due has not run yet, and a connection made before it
        // runs would restart it.
        if (m_timer.remainingTime() == 0)
            return refuse(504, "could not reach the host in time");
        // An overlay name goes by name to the SOCKS5 proxy that passed it,
        // which looks it up: a lookup here would leak it.
        if (m_proxy) {
            m_byName = url.host(QUrl::FullyEncoded);
            return connectNext();
        }
        // A literal address was judged above, and is its own pin.
        const QHostAddress literal(host);
        if (!literal.isNull()) {
            m_candidates = {literal};
            return connectNext();
        }
        m_state = State::LookingUp;
        m_lookup = Fetcher::lookUpHost(url.host(QUrl::FullyEncoded), this,
                                       [this](const QList<QHostAddress> &addresses, const QString &error) {
                                           lookedUp(addresses, error);
                                       });
    }

    void lookedUp(const QList<QHostAddress> &addresses, const QString &error) {
        m_lookup = -1;
        if (m_state != State::LookingUp)
            return;
        if (!error.isEmpty() || addresses.isEmpty())
            return refuse(502, "could not look the host up");
        if (!Fetcher::allPublic(addresses))
            return refuse(403, "refused a name that resolves to this machine or the local network");
        m_candidates = Fetcher::connectionCandidates(addresses);
        connectNext();
    }

    // Tries the checked addresses in turn, moving on only when one cannot
    // be connected to at all.
    void connectNext() {
        if (m_upstream) {
            m_upstream->disconnect(this);
            m_upstream->deleteLater();
            m_upstream = nullptr;
        }
        if (m_candidates.isEmpty() && !m_proxy)
            return refuse(502, "could not connect to the host");
        m_state = State::Connecting;
        m_upstream = new QTcpSocket(this);
        m_upstream->setReadBufferSize(m_limits.bufferBytes);
        connect(m_upstream, &QTcpSocket::connected, this, &Connection::upstreamConnected);
        connect(m_upstream, &QTcpSocket::readyRead, this, [this] {
            if (m_state == State::Relaying)
                pump(m_upstream, m_client);
        });
        connect(m_upstream, &QTcpSocket::bytesWritten, this, [this] {
            if (m_state != State::Relaying)
                return;
            moved();
            if (m_tunnel)
                pump(m_client, m_upstream);
        });
        connect(m_upstream, &QTcpSocket::disconnected, this, &Connection::upstreamClosed);
        connect(m_upstream, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError error) {
            if (m_state == State::Connecting)
                connectNext();
            else if (m_state == State::Relaying && error != QAbstractSocket::RemoteHostClosedError)
                finish();
        });
        if (m_proxy) {
            m_upstream->setProxy(*std::exchange(m_proxy, std::nullopt));
            m_upstream->connectToHost(m_byName, m_port);
        } else {
            m_upstream->connectToHost(m_candidates.takeFirst(), m_port);
        }
    }

    void upstreamConnected() {
        m_state = State::Relaying;
        m_timer.start(m_limits.idleTimeoutMs);
        if (m_tunnel) {
            m_client->write("HTTP/1.1 200 Connection established\r\n\r\n");
            m_upstream->write(m_early);
            m_early.clear();
            pump(m_client, m_upstream);
        } else {
            m_upstream->write(m_send);
            m_client->readAll();
        }
    }

    // Moves what `from` has read to `to`, as much as `to` has room for, so
    // neither direction holds more than the limit in memory; the read
    // buffer's own limit then stops `from` reading from its peer.
    void pump(QTcpSocket *from, QTcpSocket *to) {
        while (from->bytesAvailable() > 0 && to->bytesToWrite() < m_limits.bufferBytes) {
            const QByteArray chunk = from->read(m_limits.bufferBytes - to->bytesToWrite());
            if (chunk.isEmpty())
                break;
            to->write(chunk);
            moved();
        }
        if (m_upstreamClosed && from == m_upstream && from->bytesAvailable() == 0)
            m_client->disconnectFromHost();
    }

    // A byte moved, read from one side or written to the other, so the idle
    // interval starts again: a client still taking what is queued for it,
    // however slowly, is not idle, while one that takes nothing still
    // expires once the whole interval passes.
    void moved() { m_timer.start(m_limits.idleTimeoutMs); }

    void upstreamClosed() {
        if (m_state != State::Relaying)
            return;
        // What it sent before closing still goes to the client, which is
        // then closed too.
        m_upstreamClosed = true;
        pump(m_upstream, m_client);
    }

    void timedOut() {
        switch (m_state) {
        case State::Head:
            return refuse(408, "the request did not arrive in time");
        case State::LookingUp:
        case State::Connecting:
            return refuse(504, "could not reach the host in time");
        default:
            return finish();
        }
    }

    void refuse(int status, const QByteArray &why) {
        if (m_state == State::Done)
            return;
        if (m_upstream)
            m_upstream->abort();
        m_state = State::Done;
        m_client->write(response(status, why));
        m_client->disconnectFromHost();
        // A client that never reads the answer is not waited for long.
        m_timer.start(m_limits.headTimeoutMs);
    }

    void finish() {
        // Aborting a socket can report its disconnection, and so come back.
        if (m_finished)
            return;
        m_finished = true;
        m_state = State::Done;
        m_timer.stop();
        if (m_upstream)
            m_upstream->abort();
        m_client->abort();
        deleteLater();
    }

    QTcpSocket *m_client;
    QTcpSocket *m_upstream = nullptr;
    const Limits m_limits;
    std::shared_ptr<int> m_count;
    QTimer m_timer;
    State m_state = State::Head;
    QByteArray m_head;
    QByteArray m_early;
    QByteArray m_send;
    bool m_tunnel = false;
    bool m_upstreamClosed = false;
    bool m_finished = false;
    quint16 m_port = 0;
    QList<QHostAddress> m_candidates;
    // An overlay name and the proxy it goes to, once, instead of candidates.
    QString m_byName;
    std::optional<QNetworkProxy> m_proxy;
    int m_lookup = -1;
};

VideoProxy::VideoProxy(QObject *parent) : QObject(parent) {
    for (QTcpServer *server : {&m_server, &m_adopted})
        connect(server, &QTcpServer::pendingConnectionAvailable, this, [this, server] { accept(*server); });
}

VideoProxy::~VideoProxy() = default;

bool VideoProxy::listen() { return m_server.listen(QHostAddress::LocalHost, 0); }

bool VideoProxy::adopt(qintptr descriptor, QString *error) {
    const auto failed = [error](const QString &reason) {
        if (error)
            *error = reason;
        return false;
    };
    if (m_adopted.isListening())
        return failed(QStringLiteral("the proxy has taken a listener already"));
    // Qt closes a descriptor it fails to take on some of its failures and
    // not on others, so it gets a duplicate, and only once it has nothing
    // left to refuse: a TCP socket over IPv4, listening, and not blocking.
    const int fd = int(descriptor);
    const auto option = [fd](int name, int *value) {
        socklen_t length = sizeof *value;
        return getsockopt(fd, SOL_SOCKET, name, value, &length) == 0;
    };
    int domain = 0, type = 0, listening = 0;
    if (!option(SO_DOMAIN, &domain) || !option(SO_TYPE, &type) || !option(SO_ACCEPTCONN, &listening))
        return failed(qt_error_string(errno));
    if (domain != AF_INET || type != SOCK_STREAM || !listening)
        return failed(QStringLiteral("it is not a TCP socket listening"));
    const int flags = fcntl(fd, F_GETFL);
    if (flags < 0 || fcntl(fd, F_SETFL, flags | O_NONBLOCK) != 0)
        return failed(qt_error_string(errno));
    const int copy = fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0)
        return failed(qt_error_string(errno));
    // Left open when Qt refuses it anyway, rather than closed, since Qt may
    // have closed it, and another thread been given the number since.
    if (!m_adopted.setSocketDescriptor(copy))
        return failed(m_adopted.errorString());
    return true;
}

void VideoProxy::accept(QTcpServer &server) {
    while (QTcpSocket *client = server.nextPendingConnection()) {
        if (*m_connections >= m_limits.maxConnections) {
            client->write(response(503, "too many connections"));
            client->disconnectFromHost();
            connect(client, &QTcpSocket::disconnected, client, &QObject::deleteLater);
            QTimer::singleShot(m_limits.headTimeoutMs, client, [client] {
                client->abort();
                client->deleteLater();
            });
            continue;
        }
        new Connection(client, m_limits, m_connections, this);
    }
}

namespace VideoPlayer {
QStringList mpvArguments(quint16 port, const QUrl &url) {
    const QString whitelist = QString::fromLatin1(protocolWhitelist);
    // The command line outranks mpv.conf, but not the auto profiles
    // ([protocol.*], [extension.*] and conditional ones), which mpv applies
    // per file over it, nor a script; the network namespace, where there
    // is one, still leaves the proxy the only IP endpoint to reach whatever
    // they change, and Landlock still limits TCP, though neither keeps mpv
    // from Unix sockets in the file system.
    // The whitelists are appended, so the user's other FFmpeg options stay,
    // and win over whitelists the user's configuration sets.
    return {QStringLiteral("--http-proxy=http://127.0.0.1:%1").arg(port),
            // yt-dlp would fetch the page itself, around the proxy.
            QStringLiteral("--ytdl=no"),
            // mpv's own rule, stated so the user's configuration cannot
            // turn it off for a URL someone else chose.
            QStringLiteral("--load-unsafe-playlists=no"),
            QStringLiteral("--demuxer-lavf-o-append=protocol_whitelist=") + whitelist,
            QStringLiteral("--demuxer-lavf-o-append=format_whitelist=") + QString::fromLatin1(formatWhitelist),
            QStringLiteral("--stream-lavf-o-append=protocol_whitelist=") + whitelist,
            QStringLiteral("--"),
            url.toString(QUrl::FullyEncoded)};
}

QProcessEnvironment mpvEnvironment(quint16 port, QProcessEnvironment base) {
    base.remove(QStringLiteral("no_proxy"));
    base.remove(QStringLiteral("NO_PROXY"));
    const QString proxy = QStringLiteral("http://127.0.0.1:%1").arg(port);
    for (const char *name : {"http_proxy", "https_proxy", "HTTP_PROXY", "HTTPS_PROXY"})
        base.insert(QString::fromLatin1(name), proxy);
    return base;
}

namespace {
#ifdef READSTR_TESTS
std::optional<bool> &confinementForTests() {
    static std::optional<bool> available;
    return available;
}

std::optional<bool> &isolationForTests() {
    static std::optional<bool> available;
    return available;
}
#endif

// restrictTcpTo, writeFile, enterOwnNetwork, dropCapabilities and
// sendListener run in a child between fork and exec, so they make system
// calls alone, and report what failed by its errno rather than by anything
// that allocates.

#ifdef READSTR_LANDLOCK_NET
// Confines this process, and whatever it runs, to TCP connections to `port`
// at any address. Returns 0, or the errno of what failed.
int restrictTcpTo(quint16 port) {
    landlock_ruleset_attr ruleset{};
    ruleset.handled_access_net = LANDLOCK_ACCESS_NET_CONNECT_TCP;
    const int fd = int(syscall(SYS_landlock_create_ruleset, &ruleset, sizeof ruleset, 0));
    if (fd < 0)
        return errno;
    landlock_net_port_attr rule{};
    rule.allowed_access = LANDLOCK_ACCESS_NET_CONNECT_TCP;
    rule.port = port;
    // Landlock needs no_new_privs, which also keeps a setuid program mpv
    // might run from shedding the confinement.
    int error = 0;
    if (syscall(SYS_landlock_add_rule, fd, LANDLOCK_RULE_NET_PORT, &rule, 0) != 0
        || prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || syscall(SYS_landlock_restrict_self, fd, 0) != 0)
        error = errno;
    close(fd);
    return error;
}
#endif

// What a child needs to give itself a network of its own, formatted before
// the fork, since the child may not.
struct OwnNetwork {
    char uidMap[32] = {};
    char gidMap[32] = {};
    int uidMapLength = 0;
    int gidMapLength = 0;
    quint16 port = 0;
#ifdef READSTR_TESTS
    IsolationFault fault = IsolationFault::None;
#endif
};

OwnNetwork ownNetwork(quint16 port) {
    OwnNetwork setup;
    setup.port = port;
    const unsigned uid = geteuid(), gid = getegid();
    setup.uidMapLength = std::snprintf(setup.uidMap, sizeof setup.uidMap, "%u %u 1\n", uid, uid);
    setup.gidMapLength = std::snprintf(setup.gidMap, sizeof setup.gidMap, "%u %u 1\n", gid, gid);
    return setup;
}

bool writeFile(const char *path, const char *data, int length) {
    const int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0)
        return false;
    const ssize_t written = write(fd, data, size_t(length));
    const int error = written < 0 ? errno : EIO;
    close(fd);
    if (written == length)
        return true;
    errno = error;
    return false;
}

// Moves this process into new user and network namespaces, brings up the
// loopback interface there, the only one, and listens on 127.0.0.1 at the
// proxy's port, leaving the listener in `listener`. Returns 0, or the errno
// of what failed.
int enterOwnNetwork(const OwnNetwork &setup, int *listener) {
#ifdef READSTR_TESTS
    if (setup.fault == IsolationFault::Namespaces)
        return EPERM;
#endif
    // The user namespace gives this process the right to set up the network
    // one, and no right outside them.
    if (unshare(CLONE_NEWUSER | CLONE_NEWNET) != 0)
        return errno;
    // The process keeps its own uid and gid in there, so the files it makes,
    // and the sockets it talks to (Wayland's, PipeWire's), see who they
    // always did. An unprivileged process may map its own ids alone, and its
    // gid only once setgroups is denied.
    if (!writeFile("/proc/self/setgroups", "deny", 4)
        || !writeFile("/proc/self/uid_map", setup.uidMap, setup.uidMapLength)
        || !writeFile("/proc/self/gid_map", setup.gidMap, setup.gidMapLength))
        return errno;
    const int control = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (control < 0)
        return errno;
    ifreq loopback{};
    std::memcpy(loopback.ifr_name, "lo", 3);
    int error = 0;
    if (ioctl(control, SIOCGIFFLAGS, &loopback) != 0)
        error = errno;
    loopback.ifr_flags |= IFF_UP;
    if (!error && ioctl(control, SIOCSIFFLAGS, &loopback) != 0)
        error = errno;
    close(control);
    if (error)
        return error;
    const int fd = socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0)
        return errno;
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(setup.port);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0 || listen(fd, SOMAXCONN) != 0) {
        error = errno;
        close(fd);
        return error;
    }
    *listener = fd;
    return 0;
}

// Leaves this process, and what it runs, no capability at all. In its own
// user namespace it has every one, over the namespaces it made alone, and
// a uid other than 0 loses them on exec; but readstr run as root keeps uid
// 0 there, which would keep them through exec, and with them the right to
// override the permissions of files root owns, outside too. So the bounding
// set, which exec takes the new ones from, is emptied (up to the last
// capability this kernel knows, past which it answers EINVAL), the ambient
// set cleared, uid 0 locked out of getting any on exec, and what is held now
// given up, last, since the rest needs CAP_SETPCAP. Returns 0, or the errno
// of what failed.
int dropCapabilities() {
    for (int capability = 0; capability <= 63; ++capability)
        if (prctl(PR_CAPBSET_DROP, capability, 0, 0, 0) != 0) {
            if (errno == EINVAL && capability > 0)
                break;
            return errno;
        }
    if (prctl(PR_CAP_AMBIENT, PR_CAP_AMBIENT_CLEAR_ALL, 0, 0, 0) != 0
        || prctl(PR_SET_SECUREBITS, SECBIT_NOROOT | SECBIT_NOROOT_LOCKED | SECBIT_KEEP_CAPS_LOCKED, 0, 0, 0) != 0)
        return errno;
    __user_cap_header_struct header{_LINUX_CAPABILITY_VERSION_3, 0};
    __user_cap_data_struct none[_LINUX_CAPABILITY_U32S_3] = {};
    return syscall(SYS_capset, &header, none) == 0 ? 0 : errno;
}

#ifdef READSTR_LANDLOCK_NET
// Sends `listener` over `channel`. Returns 0, or the errno of what failed.
int sendListener(int channel, int listener) {
    char byte = 0;
    iovec data{&byte, 1};
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof listener)] = {};
    msghdr message{};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof control;
    cmsghdr *header = CMSG_FIRSTHDR(&message);
    header->cmsg_level = SOL_SOCKET;
    header->cmsg_type = SCM_RIGHTS;
    header->cmsg_len = CMSG_LEN(sizeof listener);
    std::memcpy(CMSG_DATA(header), &listener, sizeof listener);
    // A send that returns short sets no errno of its own.
    errno = 0;
    if (sendmsg(channel, &message, MSG_NOSIGNAL) == 1)
        return 0;
    return errno ? errno : EIO;
}

// The listener sendListener() sent over `channel`, or -1 with the reason in
// `error`. The child sent it before it ran the program, so it is there by
// the time the start is known, and nothing waits for it.
int receiveListener(int channel, QString *error) {
    char byte = 0;
    iovec data{&byte, 1};
    int listener = -1;
    alignas(cmsghdr) char control[CMSG_SPACE(sizeof listener)] = {};
    msghdr message{};
    message.msg_iov = &data;
    message.msg_iovlen = 1;
    message.msg_control = control;
    message.msg_controllen = sizeof control;
    const ssize_t received = recvmsg(channel, &message, MSG_DONTWAIT | MSG_CMSG_CLOEXEC);
    if (received < 0 && errno != EAGAIN && errno != EWOULDBLOCK) {
        *error = qt_error_string(errno);
        return -1;
    }
    const cmsghdr *header = received == 1 ? CMSG_FIRSTHDR(&message) : nullptr;
    if (header && header->cmsg_level == SOL_SOCKET && header->cmsg_type == SCM_RIGHTS
        && header->cmsg_len == CMSG_LEN(sizeof listener))
        std::memcpy(&listener, CMSG_DATA(header), sizeof listener);
    if (listener >= 0 && !(message.msg_flags & MSG_CTRUNC))
        return listener;
    if (listener >= 0)
        close(listener);
    *error = QStringLiteral("mpv's listener never came");
    return -1;
}
#endif

// Tries the whole of enterOwnNetwork() and dropCapabilities() in a child of
// its own, which then exits, so that a system that forbids it is known
// before mpv starts. Returns 0, or the errno of what failed.
int probeOwnNetwork() {
    const OwnNetwork setup = ownNetwork(0);
    const pid_t pid = fork();
    if (pid == 0) {
        int listener = -1;
        const int error = enterOwnNetwork(setup, &listener);
        _exit(error ? error : dropCapabilities());
    }
    if (pid < 0)
        return errno;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR)
            return errno;
    if (WIFEXITED(status))
        return WEXITSTATUS(status);
    // A seccomp filter may kill for unshare() rather than refuse it.
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGSYS ? EPERM : EINTR;
}

// Whether `error`, from probeOwnNetwork(), is the system refusing the
// namespaces, as it will again, rather than failing for want of memory,
// descriptors or processes, which may pass. EPERM and EACCES are a sysctl,
// an AppArmor profile, a seccomp filter or a chroot; EINVAL and ENOSYS a
// kernel without user or network namespaces; ENOSPC (EUSERS before Linux
// 4.9) a limit of user or network namespaces, which a sysctl at 0 uses to
// forbid them, or nesting too deep; ENOENT and EROFS a /proc missing or
// read-only, where the ids cannot be mapped.
bool refusesNamespaces(int error) {
    switch (error) {
    case EPERM:
    case EACCES:
    case EINVAL:
    case ENOSYS:
    case ENOSPC:
    case EUSERS:
    case ENOENT:
    case EROFS:
        return true;
    default:
        return false;
    }
}

// mpv gets no descriptor but its standard streams, since one readstr left
// open on exec, a socket in this machine's network among them, would take
// it past the namespace and Landlock alike: Landlock checks connect() and
// bind(), not sends on a socket connected already. Qt closes them after the
// child process modifier has run, so the listener is sent first.
void closeInheritedDescriptors(QProcess &process) {
    QProcess::UnixProcessParameters parameters = process.unixProcessParameters();
    parameters.flags |= QProcess::UnixProcessFlag::CloseFileDescriptors;
    process.setUnixProcessParameters(parameters);
}

#ifdef READSTR_TESTS
IsolationFault &isolationFaultForTests() {
    static IsolationFault fault = IsolationFault::None;
    return fault;
}
#endif
}

#ifdef READSTR_TESTS
void setConfinementForTests(std::optional<bool> available) { confinementForTests() = available; }
void setIsolationForTests(std::optional<bool> available) { isolationForTests() = available; }
void setIsolationFaultForTests(IsolationFault fault) { isolationFaultForTests() = fault; }
#endif

int landlockAbi() {
#ifdef READSTR_LANDLOCK_NET
    const long abi = syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION);
    return abi > 0 ? int(abi) : 0;
#else
    return 0;
#endif
}

bool canConfine() {
#ifdef READSTR_TESTS
    if (confinementForTests())
        return *confinementForTests();
#endif
    return landlockAbi() >= 4;
}

bool confineTcpTo(QProcess &process, quint16 port) {
#ifdef READSTR_LANDLOCK_NET
    QProcess *const child = &process;
    process.setChildProcessModifier([child, port] {
        if (const int error = restrictTcpTo(port))
            child->failChildProcessModifier("could not confine mpv's connections with Landlock", error);
    });
    closeInheritedDescriptors(process);
    return true;
#else
    Q_UNUSED(process);
    Q_UNUSED(port);
    return false;
#endif
}

bool canIsolate(int *error) {
    if (error)
        *error = 0;
#ifdef READSTR_TESTS
    if (isolationForTests())
        return *isolationForTests();
#endif
    enum Known { Unknown, Available, Refused };
    static std::atomic<int> known = Unknown;
    if (known != Unknown)
        return known == Available;
    const int failure = probeOwnNetwork();
    if (failure && !refusesNamespaces(failure)) {
        if (error)
            *error = failure;
        return false;
    }
    // ENOSPC may only mean the namespace limit is full for now, other
    // sandboxes holding many, so it falls back this once and is asked again
    // next time rather than kept for the rest of a long-running window.
    if (failure != ENOSPC)
        known = failure ? Refused : Available;
    return !failure;
}

bool isolate(QProcess &process, VideoProxy &proxy, QString *error,
             std::function<void(const QString &reason)> handOffFailed) {
#ifdef READSTR_LANDLOCK_NET
    // The child sends the listener it makes over this pair, whose ends both
    // close once the start is over, whichever way it went. Close on exec, so
    // the program the child runs has neither.
    struct Channel {
        int ends[2] = {-1, -1};
        void close() {
            for (int &end : ends)
                if (end >= 0)
                    ::close(std::exchange(end, -1));
        }
        ~Channel() { close(); }
    };
    const auto channel = std::make_shared<Channel>();
    if (socketpair(AF_UNIX, SOCK_SEQPACKET | SOCK_CLOEXEC, 0, channel->ends) != 0) {
        if (error)
            *error = qt_error_string(errno);
        return false;
    }
    OwnNetwork setup = ownNetwork(proxy.port());
#ifdef READSTR_TESTS
    setup.fault = isolationFaultForTests();
#endif
    const int sender = channel->ends[1];
    QProcess *const child = &process;
    process.setChildProcessModifier([child, setup, sender] {
        int listener = -1;
#ifdef READSTR_TESTS
        if (setup.fault == IsolationFault::NoListener || setup.fault == IsolationFault::NotAListener) {
            if (setup.fault == IsolationFault::NotAListener) {
                if (const int notListening = socket(AF_INET, SOCK_STREAM, 0); notListening >= 0) {
                    sendListener(sender, notListening);
                    close(notListening);
                }
            }
            if (const int error = restrictTcpTo(setup.port))
                child->failChildProcessModifier("could not confine mpv's connections with Landlock", error);
            return;
        }
#endif
        if (const int error = enterOwnNetwork(setup, &listener))
            child->failChildProcessModifier("could not give mpv a network of its own", error);
        const int sent = sendListener(sender, listener);
        close(listener);
        if (sent)
            child->failChildProcessModifier("could not give mpv a network of its own", sent);
        if (const int error = dropCapabilities())
            child->failChildProcessModifier("could not drop mpv's capabilities", error);
        // Kept inside the namespace too, where it costs nothing, should a
        // way out of it ever be found.
        if (const int error = restrictTcpTo(setup.port))
            child->failChildProcessModifier("could not confine mpv's connections with Landlock", error);
    });
    closeInheritedDescriptors(process);
    QObject::connect(&process, &QProcess::started, &proxy, [channel, child, &proxy, handOffFailed] {
        QString reason;
        const int listener = receiveListener(channel->ends[0], &reason);
        channel->close();
        const bool adopted = listener >= 0 && proxy.adopt(listener, &reason);
        if (listener >= 0)
            close(listener);
        // mpv's every connection would wait on a listener nobody answers,
        // so it is not left playing nothing.
        if (!adopted) {
            child->kill();
            if (handOffFailed)
                handOffFailed(reason);
        }
    });
    QObject::connect(&process, &QProcess::errorOccurred, &proxy, [channel](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart)
            channel->close();
    });
    return true;
#else
    Q_UNUSED(process);
    Q_UNUSED(proxy);
    Q_UNUSED(error);
    Q_UNUSED(handOffFailed);
    return false;
#endif
}
}
