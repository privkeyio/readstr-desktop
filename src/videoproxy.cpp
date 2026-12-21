#include "videoproxy.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QHostInfo>
#include <QNetworkProxy>
#include <QPointer>
#include <QSet>
#include <QTcpSocket>
#include <QTimer>

#include "fetcher.h"
#include "paths.h"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <cerrno>
#include <climits>
#include <cstddef>
#include <csignal>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <optional>
#include <utility>
#include <vector>
#include <fcntl.h>
#include <pwd.h>
#include <linux/audit.h>
#include <linux/capability.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <linux/securebits.h>
#include <net/if.h>
#include <netinet/in.h>
#include <sched.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/prctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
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
// What later Landlock ABIs add, which older headers lack: the devices'
// ioctls (ABI 5) and the scopes (ABI 6), taken from the kernel's.
#ifndef LANDLOCK_ACCESS_FS_IOCTL_DEV
#define LANDLOCK_ACCESS_FS_IOCTL_DEV (1ULL << 15)
#endif
#ifndef LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET
#define LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET (1ULL << 0)
#endif
#ifndef LANDLOCK_SCOPE_SIGNAL
#define LANDLOCK_SCOPE_SIGNAL (1ULL << 1)
#endif
// openat2() (Linux 5.6, one number on every architecture), which every
// kernel with Landlock 4 has, and its resolve flags, for older headers.
#ifndef SYS_openat2
#define SYS_openat2 437
#endif
#ifndef RESOLVE_NO_MAGICLINKS
#define RESOLVE_NO_MAGICLINKS 0x02
#endif
#ifndef RESOLVE_NO_SYMLINKS
#define RESOLVE_NO_SYMLINKS 0x04
#endif

// The architecture whose system calls the seccomp filter knows (see
// filterSystemCalls()), that of this build. Elsewhere the filter cannot be
// had, and mpv does not start. System calls from Linux 5.1 on have one
// number on every architecture, which older headers may not know.
#if defined(__x86_64__)
#define READSTR_AUDIT_ARCH AUDIT_ARCH_X86_64
#elif defined(__aarch64__) && defined(__AARCH64EL__)
#define READSTR_AUDIT_ARCH AUDIT_ARCH_AARCH64
#endif
#ifndef __NR_io_uring_setup
#define __NR_io_uring_setup 425
#endif
#ifndef __NR_clone3
#define __NR_clone3 435
#endif

// The mount API hideUnixSockets() uses (Linux 5.2, and 5.12 for
// mount_setattr()), with the constants older C library headers lack taken
// from the kernel's. Without the system calls' numbers the hiding answers
// ENOSYS, and mpv keeps the network namespace without it.
#if defined(SYS_open_tree) && defined(SYS_move_mount) && defined(SYS_mount_setattr)
#define READSTR_MOUNT_API 1
#endif
#ifndef OPEN_TREE_CLONE
#define OPEN_TREE_CLONE 1
#endif
#ifndef OPEN_TREE_CLOEXEC
#define OPEN_TREE_CLOEXEC O_CLOEXEC
#endif
#ifndef MOVE_MOUNT_F_EMPTY_PATH
#define MOVE_MOUNT_F_EMPTY_PATH 0x00000004
#endif
#ifndef MOUNT_ATTR_RDONLY
#define MOUNT_ATTR_RDONLY 0x00000001
#endif
#ifndef MOUNT_ATTR_NOSUID
#define MOUNT_ATTR_NOSUID 0x00000002
#endif
#ifndef MOUNT_ATTR_NODEV
#define MOUNT_ATTR_NODEV 0x00000004
#endif
#ifndef AT_RECURSIVE
#define AT_RECURSIVE 0x8000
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
    // bracket is inside authority unless it is empty, when it has no colon
    // either. Saying so lets GCC see the search's bound is not negative.
    const qsizetype colon = bracket < authority.size() ? authority.indexOf(':', bracket) : -1;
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
    // per file over it, nor a script; the namespaces, where there are any,
    // still leave the proxy the only IP endpoint to reach whatever they
    // change, and the Unix sockets in the file system mpv does not need
    // hidden, and Landlock still limits TCP.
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
    for (const char *name :
         {"no_proxy", "NO_PROXY", "DBUS_SESSION_BUS_ADDRESS", "DBUS_SYSTEM_BUS_ADDRESS", "SSH_AUTH_SOCK",
          "WAYLAND_SOCKET", statusFdVariable})
        base.remove(QString::fromLatin1(name));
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

std::optional<Isolation> &isolationForTests() {
    static std::optional<Isolation> level;
    return level;
}

IsolationFault &isolationFaultForTests() {
    static IsolationFault fault = IsolationFault::None;
    return fault;
}

std::optional<SystemDirs> &systemDirsForTests() {
    static std::optional<SystemDirs> dirs;
    return dirs;
}

std::optional<QString> &accountHomeForTests() {
    static std::optional<QString> home;
    return home;
}
#endif

// restrictTcpTo, allowBeneath, filterSystemCalls, confineChild, writeFile,
// enterOwnNetwork, hideUnixSockets and what it calls, dropCapabilities and
// sendListener run in a child between fork and exec, so they make system
// calls alone, on what was made ready before the fork, and report what
// failed by its errno rather than by anything that allocates.

#ifdef READSTR_LANDLOCK_NET
// What a file, rather than a directory, may be allowed: the rest are
// directories' alone, and Landlock refuses them on a file.
constexpr quint64 fileAccess = LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_WRITE_FILE
                               | LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_TRUNCATE
                               | LANDLOCK_ACCESS_FS_IOCTL_DEV;

// The files and directories a child may reach, each with what it may do
// there and below, as Landlock rules laid out before the fork, since the
// child may not format or allocate them: the paths one after another in
// `text`, each ended by a NUL. On the heap, for its size.
struct FileRules {
    static constexpr int maxRules = 1024;
    static constexpr int maxText = 256 * 1024;
    struct Rule {
        int offset = 0;
        quint64 access = 0;
        // Whether nothing at the path fails the start rather than be skipped.
        bool required = false;
    };
    // What the ruleset handles, so denies where no rule allows it, and the
    // scopes it shuts the process in.
    quint64 handled = 0;
    quint64 scoped = 0;
    Rule rules[maxRules];
    int count = 0;
    char text[maxText] = {};
};

// struct open_how, which older headers lack.
struct OpenHow {
    quint64 flags = 0;
    quint64 mode = 0;
    quint64 resolve = 0;
};

// struct landlock_ruleset_attr, whose `scoped` (ABI 6) older headers lack.
struct RulesetAttributes {
    quint64 handledAccessFs = 0;
    quint64 handledAccessNet = 0;
    quint64 scoped = 0;
};

// Allows `access` to `path` and what is below it in `ruleset`, or what a
// file may be allowed of it where `path` is no directory. `path` has no
// symbolic link in it, as planned, so one put there since (to the home
// directory, say) fails with ELOOP rather than be followed. Nothing at
// `path` is skipped, unless it is `required`. Returns 0, or the errno of
// what failed.
int allowBeneath(int ruleset, const char *path, quint64 access, bool required) {
    OpenHow how;
    how.flags = O_PATH | O_CLOEXEC;
    how.resolve = RESOLVE_NO_SYMLINKS | RESOLVE_NO_MAGICLINKS;
    const int fd = int(syscall(SYS_openat2, AT_FDCWD, path, &how, sizeof how));
    if (fd < 0) {
        const int error = errno;
        return error == ENOENT && !required ? 0 : error;
    }
    struct stat status{};
    int error = 0;
    if (fstat(fd, &status) != 0) {
        error = errno;
    } else {
        if (!S_ISDIR(status.st_mode))
            access &= fileAccess;
        landlock_path_beneath_attr rule{};
        rule.allowed_access = access;
        rule.parent_fd = fd;
        if (access && syscall(SYS_landlock_add_rule, ruleset, LANDLOCK_RULE_PATH_BENEATH, &rule, 0) != 0)
            error = errno;
    }
    close(fd);
    return error;
}

// Confines this process, and whatever it runs, to TCP connections to `port`
// at any address, to the files `files` allows, and to its scopes, in one
// ruleset. The paths are opened here, after any mounts, so the rules hold
// for what the process sees. Returns 0, or the errno of what failed, with
// the index of the rule that failed, if one did, in `failed`.
int restrictTcpTo(quint16 port, const FileRules &files, int *failed) {
    *failed = -1;
    RulesetAttributes ruleset;
    ruleset.handledAccessFs = files.handled;
    ruleset.handledAccessNet = LANDLOCK_ACCESS_NET_CONNECT_TCP;
    ruleset.scoped = files.scoped;
    // A kernel before ABI 6 takes the struct without `scoped`.
    const size_t size = files.scoped ? sizeof ruleset : offsetof(RulesetAttributes, scoped);
    const int fd = int(syscall(SYS_landlock_create_ruleset, &ruleset, size, 0));
    if (fd < 0)
        return errno;
    landlock_net_port_attr rule{};
    rule.allowed_access = LANDLOCK_ACCESS_NET_CONNECT_TCP;
    rule.port = port;
    int error = 0;
    if (syscall(SYS_landlock_add_rule, fd, LANDLOCK_RULE_NET_PORT, &rule, 0) != 0)
        error = errno;
    for (int i = 0; !error && i < files.count; ++i)
        if ((error = allowBeneath(fd, files.text + files.rules[i].offset, files.rules[i].access & files.handled,
                                  files.rules[i].required)))
            *failed = i;
    // Landlock needs no_new_privs, which also keeps a setuid program mpv
    // might run from shedding the confinement.
    if (!error && (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || syscall(SYS_landlock_restrict_self, fd, 0) != 0))
        error = errno;
    close(fd);
    return error;
}
#endif

#ifdef READSTR_AUDIT_ARCH
// socket() and socketpair() make sockets of the families mpv uses alone,
// Unix, IPv4, IPv6 and netlink (which libudev and the network libraries
// ask): another (AF_VSOCK, which reaches the host of a virtual machine and
// its other guests past any network namespace and Landlock rule,
// AF_PACKET, AF_BLUETOOTH, AF_ALG...) fails with EAFNOSUPPORT, as on a
// kernel without it. io_uring_setup fails with ENOSYS, as on a kernel
// without io_uring, whose IORING_OP_SOCKET would make a socket where no
// filter sees it; so does clone3, whose flags sit in memory the filter
// cannot read, and the C library falls back to clone, as it does on an
// older kernel. unshare() and clone() fail with EPERM when asked for a new
// user namespace, the way to capabilities over namespaces of one's own,
// which the network namespace is not to give out anew. ioctl() fails with
// EPERM for TIOCSTI, which would type into the terminal mpv shares with
// the shell that ran it, and TIOCLINUX, which can do as much on a virtual
// console. A system call of another architecture than this build's (i386's
// int 0x80 on x86_64, an arm32 program run on aarch64) or of x32 kills the
// process, since its numbers are not these, and mpv makes none. Only the
// low 32 bits of the first two arguments are compared, since the kernel
// takes the family, unshare()'s flags and ioctl()'s request as an int, so
// higher bits set would not change what it does, and clone()'s namespace
// flags all sit there; both architectures are little-endian.
constexpr sock_filter systemCallFilter[] = {
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, READSTR_AUDIT_ARCH, 1, 0),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)),
#ifdef __x86_64__
    BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, __X32_SYSCALL_BIT, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
#endif
    // Each jump counts the instructions it skips.
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_io_uring_setup, 7, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone3, 6, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socket, 6, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_socketpair, 5, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_unshare, 11, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_clone, 10, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, __NR_ioctl, 13, 0),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | ENOSYS),
    // socket() and socketpair().
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0])),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_UNIX, 4, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_INET, 3, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_INET6, 2, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, AF_NETLINK, 1, 0),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EAFNOSUPPORT),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    // unshare() and clone().
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[0])),
    BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, CLONE_NEWUSER, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
    // ioctl().
    BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, args[1])),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, TIOCSTI, 1, 0),
    BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, TIOCLINUX, 0, 1),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM),
    BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
};
#endif

// Installs systemCallFilter on this process and whatever it runs. Every
// kernel with Landlock 4 has seccomp filters, so where one cannot be
// installed (a container or an LSM refusing it, or a build for an
// architecture the filter does not know) the start fails, as it does
// without Landlock, rather than leave the holes open unnoticed. Returns 0,
// or the errno of what failed.
int filterSystemCalls() {
#ifdef READSTR_AUDIT_ARCH
    sock_fprog program{};
    program.len = static_cast<unsigned short>(sizeof systemCallFilter / sizeof systemCallFilter[0]);
    program.filter = const_cast<sock_filter *>(systemCallFilter);
    // Set already by restrictTcpTo, which runs first; asked again so the
    // filter needs no other order.
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0 || prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program, 0, 0) != 0)
        return errno;
    return 0;
#else
    return ENOSYS;
#endif
}

#ifdef READSTR_LANDLOCK_NET
// Confines `child`, the process this runs in, with Landlock and the seccomp
// filter, failing its start when either cannot be had, with the path whose
// rule failed, if one did, in the reason, put together on the stack.
void confineChild(QProcess *child, quint16 port, const FileRules &files) {
    int failed = -1;
    if (const int error = restrictTcpTo(port, files, &failed)) {
        char reason[512] = "could not confine mpv with Landlock";
        if (failed >= 0) {
            size_t used = std::strlen(reason);
            for (const char *part : {" at ", static_cast<const char *>(files.text + files.rules[failed].offset)})
                for (; *part && used + 1 < sizeof reason; ++part)
                    reason[used++] = *part;
            reason[used] = '\0';
        }
        child->failChildProcessModifier(reason, error);
    }
    if (const int error = filterSystemCalls())
        child->failChildProcessModifier("could not filter mpv's system calls with seccomp", error);
}
#endif

// The Unix sockets in the file system a child hides from itself, and the
// few things it keeps, as paths laid out before the fork, since the child
// may not format or allocate them.
struct Hiding {
    static constexpr int maxHidden = 8;
    // Of which the last ownKept are for mpv's own cache and state
    // directories (see planFiles()), so that they always fit.
    static constexpr int maxKept = 14;
    static constexpr int ownKept = 2;
    static constexpr int maxCovered = 8;
    static constexpr int maxRefused = 16;
    struct Hidden {
        char path[PATH_MAX] = {};
        // The tmpfs's mount options, one of the constants below.
        const char *options = nullptr;
    };
    // A Writable is a directory put back as it is, not read-only.
    enum class Kind { Socket, File, Directory, Link, Writable };
    struct Kept {
        char path[PATH_MAX] = {};
        // The length of the hidden directory it is in, which the path
        // starts with, followed by a slash.
        int rootLength = 0;
        Kind kind = Kind::Socket;
        // Which file it is, so that another put there since is not kept
        // in its stead (a Link has none).
        dev_t device = 0;
        ino_t inode = 0;
        // What a Link points to.
        char target[PATH_MAX] = {};
        // Whether mpv is not to start without it, as for the context's
        // socket, which would leave it no Wayland but past the context.
        bool required = false;
    };
    // Where a D-Bus, SSH agent or PipeWire manager socket is.
    struct Covered {
        char path[PATH_MAX] = {};
    };
    // Directories, each to be covered by an empty tmpfs.
    Hidden hidden[maxHidden];
    int hiddenCount = 0;
    // What is in them, each to be mounted, or for a Link made, back where
    // it was.
    Kept kept[maxKept];
    int keptCount = 0;
    // Sockets each to be covered by /dev/null.
    Covered covered[maxCovered];
    int coveredCount = 0;
    // The D-Bus, SSH agent and PipeWire manager sockets in the hidden
    // directories, which the tmpfs hides and so nothing covers, unless one
    // of mpv's own directories brings them back (see planFiles()).
    Covered refused[maxRefused];
    int refusedCount = 0;
    // A PipeWire socket is there for mpv, so PulseAudio's is not kept.
    bool pipeWire = false;
    // $PIPEWIRE_REMOTE names no socket mpv may use, so it is taken out of
    // mpv's environment, lest libpipewire look for that one alone.
    bool dropPipeWireRemote = false;
    // Where mpv is to find the Wayland and PipeWire sockets kept, when the
    // names in its environment lead there through a symbolic link hidden
    // with the rest, or are one; empty where they lead there still. Wayland's
    // is set too where mpv would have no $WAYLAND_DISPLAY.
    QString wayland;
    QString pipeWireRemote;
    // Where mpv is to find PipeWire's runtime directory, when the name it
    // would look there by is a symbolic link hidden with the rest, or none.
    QString pipeWireRuntime;
};

// /run, holding little but the mount points and directories of what is put
// back.
constexpr char runOptions[] = "mode=0755,size=1m,nr_inodes=1024";
// /tmp and /dev/shm, which programs mpv runs may fill as they would the
// real ones: a quarter of the memory, half the kernel's default for a
// tmpfs, and the memory of whoever writes there, so of mpv's own cgroup;
// gone with mpv.
constexpr char tmpOptions[] = "mode=1777,size=25%";
// A runtime directory elsewhere.
constexpr char privateOptions[] = "mode=0700,size=1m,nr_inodes=1024";

struct FileId {
    dev_t device = 0;
    ino_t inode = 0;
    bool operator==(const FileId &other) const { return device == other.device && inode == other.inode; }
};

// What is at `path` itself, a symbolic link not followed, if there is
// anything.
std::optional<struct stat> statusOf(const QString &path, bool follow = false) {
    struct stat status{};
    const QByteArray name = QFile::encodeName(path);
    if ((follow ? ::stat(name.constData(), &status) : ::lstat(name.constData(), &status)) != 0)
        return std::nullopt;
    return status;
}

SystemDirs systemDirs() {
#ifdef READSTR_TESTS
    if (systemDirsForTests())
        return *systemDirsForTests();
#endif
    return {QStringLiteral("/run"), QStringLiteral("/tmp")};
}

// `path` without symbolic links, if it is a directory other than the root.
QString hidableDirectory(const QString &path) {
    const auto status = statusOf(path, true);
    if (!path.startsWith(QLatin1Char('/')) || !status || !S_ISDIR(status->st_mode))
        return {};
    const QString canonical = QFileInfo(path).canonicalFilePath();
    return canonical == QLatin1String("/") ? QString() : canonical;
}

bool copyPath(char (&to)[PATH_MAX], const QString &path) {
    const QByteArray bytes = QFile::encodeName(path);
    if (bytes.size() >= PATH_MAX)
        return false;
    std::memcpy(to, bytes.constData(), size_t(bytes.size()));
    to[bytes.size()] = '\0';
    return true;
}

// The socket paths of the unix:path= entries in the D-Bus address `address`.
QStringList busPaths(const QString &address) {
    QStringList paths;
    for (const QString &entry : address.split(QLatin1Char(';'), Qt::SkipEmptyParts)) {
        if (!entry.startsWith(QLatin1String("unix:")))
            continue;
        for (const QString &key : entry.mid(5).split(QLatin1Char(','), Qt::SkipEmptyParts))
            if (key.startsWith(QLatin1String("path=")))
                paths << QFile::decodeName(QByteArray::fromPercentEncoding(key.mid(5).toUtf8()));
    }
    return paths;
}

// The number of the local X11 display `display` names (":0", ":1.0",
// "unix:0"), or -1 for one over TCP or none.
int x11Display(const QString &display) {
    const qsizetype colon = display.lastIndexOf(QLatin1Char(':'));
    if (colon < 0)
        return -1;
    const QString host = display.left(colon);
    if (!host.isEmpty() && host != QLatin1String("unix"))
        return -1;
    bool ok = false;
    const int number = display.mid(colon + 1).section(QLatin1Char('.'), 0, 0).toInt(&ok);
    return ok && number >= 0 ? number : -1;
}

// What a process with `environment` is to hide (see VideoPlayer::isolate),
// of what there is now: the child skips what has gone since, and what comes
// after it looked stays hidden, as it is in a hidden directory. The D-Bus
// addresses are read from readstr's own environment too, since mpv's has
// them no more. With `sandbox`, the compositor's own Wayland socket is
// refused as the buses are, and the context's kept only as the socket made
// for it. With `roomForSandbox` instead, as for the probe, which runs before
// any context is made, room is left for what a context would add: the
// compositor's socket covered, and the context's kept besides. Returns why,
// when it does not fit, or the context's socket is another.
QString planHiding(Hiding &hiding, const QProcessEnvironment &environment, const WaylandSockets *sandbox = nullptr,
                   bool roomForSandbox = false) {
    const SystemDirs dirs = systemDirs();
    // /var/run is a symbolic link to /run on the systems this runs on, and
    // so hidden with it; were it a bind mount of /run instead, what is in it
    // would stay reachable there.
    const QString runRoot = hidableDirectory(dirs.run);
    const QString tmpRoot = hidableDirectory(dirs.tmp);
    const QString ownRuntime = dirs.run + QStringLiteral("/user/%1").arg(geteuid());
    QString xdgRuntime = environment.value(QStringLiteral("XDG_RUNTIME_DIR"));
    if (xdgRuntime.isEmpty())
        xdgRuntime = ownRuntime;
    const QString runtime = hidableDirectory(xdgRuntime);

    // /run and /tmp first, so that a runtime directory that is one of them
    // gets its size. /dev/shm too, so that mpv shares no memory, nor
    // sockets, through the host's.
    QList<QPair<QString, const char *>> hidden;
    for (const auto &[directory, options] :
         {qMakePair(runRoot, runOptions), qMakePair(tmpRoot, tmpOptions), qMakePair(runtime, privateOptions),
          qMakePair(hidableDirectory(ownRuntime), privateOptions),
          qMakePair(hidableDirectory(QStringLiteral("/dev/shm")), tmpOptions)}) {
        if (directory.isEmpty()
            || std::any_of(hidden.cbegin(), hidden.cend(), [&](const auto &other) { return other.first == directory; }))
            continue;
        hidden.append({directory, options});
    }
    // One in another is hidden with it, and what is kept there is put back
    // in the outer one's tmpfs, with the directories between.
    const QList<QPair<QString, const char *>> all = hidden;
    hidden.removeIf([&all](const QPair<QString, const char *> &inner) {
        return std::any_of(all.cbegin(), all.cend(), [&inner](const QPair<QString, const char *> &outer) {
            return inner.first.startsWith(outer.first + QLatin1Char('/'));
        });
    });
    const auto hiddenRoot = [&hidden](const QString &path) {
        for (const auto &directory : hidden)
            if (path.startsWith(directory.first + QLatin1Char('/')))
                return directory.first;
        return QString();
    };
    static const QString tooMany =
        QStringLiteral("there are more directories or files to hide from it or keep than it can take");
    static const QString tooLong = QStringLiteral("a directory or file to hide from it or keep has too long a path");
    if (hidden.size() > Hiding::maxHidden)
        return tooMany;
    for (const auto &[directory, options] : std::as_const(hidden)) {
        Hiding::Hidden &entry = hiding.hidden[hiding.hiddenCount++];
        if (!copyPath(entry.path, directory))
            return tooLong;
        entry.options = options;
    }

    // The D-Bus sockets and the SSH agent's, which nothing kept may be under
    // another name, and which, outside the hidden directories, /dev/null
    // covers.
    QStringList buses;
    if (!runtime.isEmpty())
        buses << runtime + QStringLiteral("/bus");
    buses << dirs.run + QStringLiteral("/dbus/system_bus_socket");
    const QProcessEnvironment own = QProcessEnvironment::systemEnvironment();
    for (const QProcessEnvironment *from : {&environment, &own}) {
        for (const char *name : {"DBUS_SESSION_BUS_ADDRESS", "DBUS_SYSTEM_BUS_ADDRESS"})
            buses << busPaths(from->value(QString::fromLatin1(name)));
        if (const QString agent = from->value(QStringLiteral("SSH_AUTH_SOCK")); !agent.isEmpty())
            buses << agent;
    }
    QList<FileId> busIds;
    QStringList covered;
    // Where those sockets are, and PipeWire's manager's, so that no
    // symbolic link to one is followed to keep it.
    QStringList refused;
    // Covers the socket at `at`, by its own path, where it is outside the
    // hidden directories, and notes one in them. Returns why, when it does
    // not fit.
    const auto coverOutside = [&](const QString &at) -> QString {
        if (at.isEmpty() || covered.contains(at))
            return {};
        const bool inside = !hiddenRoot(at).isEmpty();
        if (inside ? hiding.refusedCount == Hiding::maxRefused : hiding.coveredCount == Hiding::maxCovered)
            return tooMany;
        if (!copyPath(inside ? hiding.refused[hiding.refusedCount++].path : hiding.covered[hiding.coveredCount++].path,
                      at))
            return tooLong;
        covered << at;
        return {};
    };
    for (const QString &bus : std::as_const(buses)) {
        const auto status = statusOf(bus, true);
        if (!bus.startsWith(QLatin1Char('/')) || !status || !S_ISSOCK(status->st_mode))
            continue;
        const FileId id{status->st_dev, status->st_ino};
        if (!busIds.contains(id))
            busIds << id;
        const QString at = QFileInfo(bus).canonicalFilePath();
        refused << at;
        if (const QString problem = coverOutside(at); !problem.isEmpty())
            return problem;
    }
    // The compositor's own socket, which $WAYLAND_DISPLAY no longer names
    // where mpv has a security context of its own, would get it past the
    // context wherever it is still within reach: outside the hidden
    // directories, or under another name, a hard link's included. So it is
    // refused as the buses are, by the file it was when the context was
    // made and by the one there now.
    if (sandbox) {
        const QString &at = sandbox->compositor.path;
        if (const FileId made{dev_t(sandbox->compositor.device), ino_t(sandbox->compositor.inode)};
            !busIds.contains(made))
            busIds << made;
        if (const auto status = at.startsWith(QLatin1Char('/')) ? statusOf(at, true) : std::nullopt;
            status && S_ISSOCK(status->st_mode)) {
            if (const FileId id{status->st_dev, status->st_ino}; !busIds.contains(id))
                busIds << id;
            refused << at;
            if (const QString problem = coverOutside(at); !problem.isEmpty())
                return problem;
        }
    }

    // Where the program looks for the socket `name`, relative to the
    // runtime directory `directory`, as libwayland and libpipewire do,
    // unless absolute; nothing for a name with an empty, "." or ".." part,
    // which could lead out of it.
    const auto socketIn = [](const QString &directory, const QString &name) {
        if (name.startsWith(QLatin1Char('/')))
            return QDir::cleanPath(name);
        if (directory.isEmpty())
            return QString();
        for (const QString &part : name.split(QLatin1Char('/')))
            if (part.isEmpty() || part == QLatin1String(".") || part == QLatin1String(".."))
                return QString();
        return directory + QLatin1Char('/') + name;
    };
    const auto socketPath = [&](const QString &name) { return socketIn(runtime, name); };
    const QString xdgRuntimeName = environment.value(QStringLiteral("XDG_RUNTIME_DIR"));
    // libpipewire looks in $PIPEWIRE_RUNTIME_DIR, unless unset or empty.
    const QString pipeWireRuntimeName = environment.value(QStringLiteral("PIPEWIRE_RUNTIME_DIR"));
    const QString pipeWireRuntime = pipeWireRuntimeName.isEmpty() ? runtime : hidableDirectory(pipeWireRuntimeName);
    const auto pipeWirePath = [&](const QString &name) { return socketIn(pipeWireRuntime, name); };
    // PipeWire's manager sockets, which can change the graph, in its runtime
    // directory and in the user's, are kept under no name, a hard link's
    // included, and, outside the hidden directories, covered, as is where a
    // symbolic link named as one leads.
    QStringList managerDirectories;
    for (const QString &directory : {pipeWireRuntime, runtime})
        if (!directory.isEmpty() && !managerDirectories.contains(directory))
            managerDirectories << directory;
    QList<FileId> managerIds;
    for (const QString &directory : std::as_const(managerDirectories)) {
        const QStringList names = QDir(directory).entryList({QStringLiteral("*-manager")},
                                                            QDir::AllEntries | QDir::System | QDir::Hidden
                                                                | QDir::NoDotAndDotDot);
        for (const QString &name : names) {
            QString manager = directory + QLatin1Char('/') + name;
            auto status = statusOf(manager);
            if (status && S_ISLNK(status->st_mode)) {
                manager = QFileInfo(manager).canonicalFilePath();
                status = manager.isEmpty() ? std::nullopt : statusOf(manager);
            }
            if (!status || !S_ISSOCK(status->st_mode))
                continue;
            const FileId id{status->st_dev, status->st_ino};
            if (!busIds.contains(id))
                busIds << id;
            if (!managerIds.contains(id))
                managerIds << id;
            refused << manager;
            if (const QString problem = coverOutside(manager); !problem.isEmpty())
                return problem;
        }
    }
    // PulseAudio's socket, which lets mpv load modules, is kept for itself
    // alone, never as Wayland's or PipeWire's.
    std::optional<FileId> pulseId;
    const QString pulse = runtime.isEmpty() ? QString() : runtime + QStringLiteral("/pulse/native");
    if (const auto status = pulse.isEmpty() ? std::nullopt : statusOf(pulse, true); status && S_ISSOCK(status->st_mode))
        pulseId = FileId{status->st_dev, status->st_ino};
    const auto isPulse = [&pulseId](const QString &path) {
        const auto status = path.isEmpty() ? std::nullopt : statusOf(path);
        return pulseId && status && FileId{status->st_dev, status->st_ino} == *pulseId;
    };
    // Whether `status`, of a file itself, is of the kind asked, and, for a
    // socket, none of the D-Bus buses nor PipeWire's managers.
    const auto hasKind = [&busIds](const std::optional<struct stat> &status, Hiding::Kind kind) {
        if (!status)
            return false;
        switch (kind) {
        case Hiding::Kind::Socket:
            return S_ISSOCK(status->st_mode) && !busIds.contains(FileId{status->st_dev, status->st_ino});
        case Hiding::Kind::File:
            return S_ISREG(status->st_mode);
        case Hiding::Kind::Directory:
            return S_ISDIR(status->st_mode);
        case Hiding::Kind::Link:
            return S_ISLNK(status->st_mode);
        case Hiding::Kind::Writable:
            break;
        }
        return false;
    };
    const auto isKind = [&hasKind](const QString &path, Hiding::Kind kind) {
        return !path.isEmpty() && hasKind(statusOf(path), kind);
    };
    QStringList kept;
    // The system directories kept last (see below), where they are put back.
    const char *const systemNames[] = {"/udev", "/opengl-driver", "/current-system"};
    QStringList systemAt;
    if (!runRoot.isEmpty())
        for (const char *name : systemNames)
            systemAt << runRoot + QLatin1String(name);
    static const QString notMade =
        QStringLiteral("the socket of its Wayland security context is no longer the one made for it");
    // Puts `path`, if it is of `kind` and in a hidden directory, back where
    // it is, through no symbolic link but its own; one outside them stays
    // where it is. With `only`, it must be that very file, or nothing is
    // kept. Returns why, when it does not fit or is not that file.
    const auto keep = [&](const QString &path, Hiding::Kind kind, const FileId *only = nullptr) -> QString {
        // Looked at once, so that what is kept is what was checked, and
        // what is gone since is skipped.
        const auto status = path.isEmpty() ? std::nullopt : statusOf(path);
        if (only && (!hasKind(status, kind) || !(FileId{status->st_dev, status->st_ino} == *only)))
            return notMade;
        if (!hasKind(status, kind))
            return {};
        const QFileInfo info(path);
        const QString parent = QFileInfo(info.path()).canonicalFilePath();
        const QString at = parent + QLatin1Char('/') + info.fileName();
        const QString root = hiddenRoot(at);
        if (parent.isEmpty() || root.isEmpty() || kept.contains(at))
            return {};
        // A socket in a system directory kept comes back with it.
        if (kind == Hiding::Kind::Socket
            && std::any_of(systemAt.cbegin(), systemAt.cend(),
                           [&at](const QString &entry) { return at.startsWith(entry + QLatin1Char('/')); }))
            return {};
        if (hiding.keptCount == Hiding::maxKept - Hiding::ownKept)
            return tooMany;
        Hiding::Kept &entry = hiding.kept[hiding.keptCount];
        if (!copyPath(entry.path, at))
            return tooLong;
        if (kind == Hiding::Kind::Link) {
            char link[PATH_MAX];
            const ssize_t length = ::readlink(QFile::encodeName(path).constData(), link, sizeof link);
            if (length <= 0 || length >= ssize_t(sizeof link))
                return length < 0 ? QString() : tooLong;
            std::memcpy(entry.target, link, size_t(length));
            entry.target[length] = '\0';
        } else {
            entry.device = status->st_dev;
            entry.inode = status->st_ino;
        }
        entry.kind = kind;
        entry.required = only != nullptr;
        entry.rootLength = int(QFile::encodeName(root).size());
        ++hiding.keptCount;
        kept << at;
        return {};
    };
    QString problem;
    const auto keepSocket = [&](const QString &path) {
        if (problem.isEmpty())
            problem = keep(path, Hiding::Kind::Socket);
    };
    // A directory, read-only, or a symbolic link, as it is.
    const auto keepSystem = [&](const QString &path) {
        if (problem.isEmpty())
            problem = keep(path, isKind(path, Hiding::Kind::Link) ? Hiding::Kind::Link : Hiding::Kind::Directory);
    };

    // The path the socket kept for `name`, at `path`, is put back at, when
    // mpv would look for it elsewhere than in `runtimeName`, as through a
    // symbolic link in the runtime directory, which is hidden with the rest.
    const auto movedTo = [&](const QString &name, const QString &path, const QString &runtimeName) {
        if (path.isEmpty())
            return QString();
        const QFileInfo info(path);
        const QString at = QFileInfo(info.path()).canonicalFilePath() + QLatin1Char('/') + info.fileName();
        const QString looked =
            QDir::cleanPath(name.startsWith(QLatin1Char('/')) ? name : runtimeName + QLatin1Char('/') + name);
        return kept.contains(at) && at != looked ? at : QString();
    };

    // libwayland's default where $WAYLAND_DISPLAY is unset or empty, which
    // mpv is then told, since it looks for Wayland only where it is set; but
    // not where $DISPLAY names an X11 display, which mpv would use then, and
    // a wayland-0 left there may be another session's, or a dead one's.
    QString waylandName = environment.value(QStringLiteral("WAYLAND_DISPLAY"));
    const bool waylandDefault = waylandName.isEmpty() && environment.value(QStringLiteral("DISPLAY")).isEmpty();
    if (waylandDefault)
        waylandName = QStringLiteral("wayland-0");
    QString wayland = socketPath(waylandName);
    // A name that is itself a symbolic link leads mpv to where it points,
    // by that path, which must be a Wayland socket, and none refused.
    const bool linked = isKind(wayland, Hiding::Kind::Link);
    if (linked) {
        wayland = QFileInfo(wayland).canonicalFilePath();
        const QString file = QFileInfo(wayland).fileName();
        if (refused.contains(wayland) || !file.startsWith(QLatin1String("wayland-"))
            || file.endsWith(QLatin1String(".lock")) || file.endsWith(QLatin1String("-manager")))
            wayland.clear();
    }
    // The context's socket, which $WAYLAND_DISPLAY names, is kept only as
    // the one made for it: another there now, or none, and nothing is kept
    // for Wayland, nor X11 instead, and mpv does not start, since what is
    // there was put by something else of this user's, past the context.
    if (sandbox) {
        const FileId made{dev_t(sandbox->context.device), ino_t(sandbox->context.inode)};
        if (linked || wayland != QDir::cleanPath(sandbox->context.path))
            return notMade;
        if (const QString problem = keep(wayland, Hiding::Kind::Socket, &made); !problem.isEmpty())
            return problem;
    }
    const bool hasWayland = isKind(wayland, Hiding::Kind::Socket) && !isPulse(wayland);
    if (hasWayland && !sandbox)
        keepSocket(wayland);
    // The probe, before the context is made, leaves room for it: the
    // compositor's socket, which $WAYLAND_DISPLAY names there, covered, and
    // the context's kept, in the runtime directory, where the compositor's
    // was not. That is wherever WaylandContext::open() would ask for one:
    // where the name leads to a socket, through any symbolic link and
    // whatever the socket's own name, even one not kept for mpv here.
    if (roomForSandbox && problem.isEmpty()) {
        const QString named = socketPath(waylandName);
        const auto status = named.isEmpty() ? std::nullopt : statusOf(named, true);
        const QString at = status && S_ISSOCK(status->st_mode) ? QFileInfo(named).canonicalFilePath() : QString();
        if (!at.isEmpty()) {
            problem = coverOutside(at);
            if (problem.isEmpty() && !kept.contains(at) && hiding.keptCount == Hiding::maxKept - Hiding::ownKept)
                problem = tooMany;
        }
    }
    hiding.wayland = linked && hasWayland ? wayland : movedTo(waylandName, wayland, xdgRuntimeName);
    if (waylandDefault && hasWayland && hiding.wayland.isEmpty())
        hiding.wayland = waylandName;
    const QString pipeWireZero = pipeWirePath(QStringLiteral("pipewire-0"));
    QStringList pipeWire = {pipeWireZero};
    const QString remote = environment.value(QStringLiteral("PIPEWIRE_REMOTE"));
    if (!remote.isEmpty()) {
        const QString path = pipeWirePath(remote);
        const QString at = path.isEmpty() ? QString() : QFileInfo(path).canonicalFilePath();
        const auto status = at.isEmpty() ? std::nullopt : statusOf(at);
        const bool socket = status && S_ISSOCK(status->st_mode);
        if (remote.endsWith(QLatin1String("-manager")) || !isKind(path, Hiding::Kind::Socket) || isPulse(path))
            hiding.dropPipeWireRemote = true;
        else
            pipeWire << path;
        // A manager it names, under whatever name, is covered there too.
        if (socket
            && (remote.endsWith(QLatin1String("-manager")) || managerIds.contains(FileId{status->st_dev, status->st_ino})))
            if (const QString problem = coverOutside(at); !problem.isEmpty())
                return problem;
    }
    bool hasPipeWireZero = false;
    for (const QString &path : std::as_const(pipeWire))
        if (isKind(path, Hiding::Kind::Socket) && !isPulse(path)) {
            hiding.pipeWire = true;
            hasPipeWireZero = hasPipeWireZero || path == pipeWireZero;
            keepSocket(path);
        }
    const QString pipeWireLooked = pipeWireRuntimeName.isEmpty() ? xdgRuntimeName : pipeWireRuntimeName;
    if (!remote.isEmpty() && !hiding.dropPipeWireRemote)
        hiding.pipeWireRemote = movedTo(remote, pipeWirePath(remote), pipeWireLooked);
    // libpipewire looks for pipewire-0 by the name of its directory, which
    // may be a symbolic link hidden with the rest, or, with neither
    // variable set, nowhere.
    if (!pipeWireRuntime.isEmpty() && QDir::cleanPath(pipeWireLooked) != pipeWireRuntime
        && (pipeWireRuntimeName.isEmpty() ? hasPipeWireZero : hiding.pipeWire))
        hiding.pipeWireRuntime = pipeWireRuntime;
    // pipewire-pulse's, or PulseAudio's, for mpv's ao=pulse, only where
    // there is no PipeWire to talk to directly, since it would let mpv load
    // PulseAudio modules.
    if (!hiding.pipeWire)
        keepSocket(pulse);
    // With no Wayland socket but a $DISPLAY, mpv shows video through X11
    // alone, so its socket stays, with the cookie it proves itself with.
    // The abstract socket X11 also listens on belongs to the network
    // namespace and is out of reach either way.
    if (const int display = x11Display(environment.value(QStringLiteral("DISPLAY"))); !hasWayland && display >= 0) {
        keepSocket(dirs.tmp + QStringLiteral("/.X11-unix/X%1").arg(display));
        if (const QString cookie = environment.value(QStringLiteral("XAUTHORITY")); cookie.startsWith(QLatin1Char('/'))
            && problem.isEmpty())
            problem = keep(QDir::cleanPath(cookie), Hiding::Kind::File);
    }
    // udev's database, which libdrm and VA-API look GPUs up in, and NixOS's
    // graphics drivers and system profile, where the libraries and mpv
    // itself are found.
    for (const char *name : systemNames)
        keepSystem(dirs.run + QLatin1String(name));
    return problem;
}

#ifdef READSTR_LANDLOCK_NET
// Whether `path` is `directory` or below it.
bool within(const QString &path, const QString &directory) {
    return path == directory || directory == QLatin1String("/") || path.startsWith(directory + QLatin1Char('/'));
}

// Makes the directory `path`, and those above it, where missing, each for
// its owner alone, as mkdir -p would. One that cannot be made stays
// missing, which planFiles() and ownDirectory() then refuse.
void makePath(const QString &path) {
    const QByteArray bytes = QFile::encodeName(path);
    for (qsizetype slash = bytes.indexOf('/', 1);; slash = bytes.indexOf('/', slash + 1)) {
        const QByteArray part = slash < 0 ? bytes : bytes.left(slash);
        if ((::mkdir(part.constData(), 0700) != 0 && errno != EEXIST) || slash < 0)
            return;
    }
}

// The home directory the password database gives this user, which $HOME
// may not be, or nothing.
QString accountHome() {
#ifdef READSTR_TESTS
    if (accountHomeForTests())
        return *accountHomeForTests();
#endif
    std::vector<char> buffer(1024);
    for (;;) {
        passwd entry{};
        passwd *found = nullptr;
        const int error = getpwuid_r(getuid(), &entry, buffer.data(), buffer.size(), &found);
        if (error == ERANGE && buffer.size() < (size_t(1) << 20)) {
            buffer.resize(buffer.size() * 2);
            continue;
        }
        return error == 0 && found && found->pw_dir ? QFile::decodeName(found->pw_dir) : QString();
    }
}

// Where mpv keeps its cache and its state: directories of readstr's own,
// not those of the mpv the user runs, which a confined mpv could otherwise
// leave a watch_later file or a shader cache in for it to load.
struct OwnDirectories {
    QString cache;
    QString state;
};

// `below` in readstr's directory `base`, by the canonical path of `base`,
// each directory on the way made where missing for its owner alone, and
// none made through a symbolic link; nothing unless each is a directory of
// this user's, with no symbolic link from `base` down.
QString ownDirectory(const QString &base, const char *below) {
    if (base.isEmpty())
        return {};
    makePath(base);
    QString path = QFileInfo(base).canonicalFilePath();
    if (path.isEmpty())
        return {};
    for (const QString &part : QString::fromLatin1(below).split(QLatin1Char('/'), Qt::SkipEmptyParts)) {
        path += QLatin1Char('/') + part;
        // mkdir() follows no symbolic link there, which the check then
        // refuses.
        ::mkdir(QFile::encodeName(path).constData(), 0700);
        const auto status = statusOf(path);
        if (!status || !S_ISDIR(status->st_mode) || status->st_uid != geteuid())
            return {};
    }
    return QFileInfo(path).canonicalFilePath() == path ? path : QString();
}

// What a process with `environment` may reach of the file system (see
// VideoPlayer::confineTcpTo), of what there is now: the child skips what
// has gone since, and fails where a symbolic link is put in a path since.
// Landlock allows, never denies, so what is kept out (the home directory,
// the password database's if another, and the runtime directory) is kept
// out by allowing each entry beside it and beside each directory above it,
// down from the root, but none beside a home directory in the directory
// that holds it (other users' homes, systemd-homed's images, snapshots),
// and none in /dev. What is allowed so may be read and run. In the home
// directory only what mpv and its libraries read may be read, its
// configuration, fonts, icons and the like; in /dev only the devices video
// needs may be read and written; and only those, /dev/shm, mpv's own cache
// and state directories, and with `hiding` the /tmp that is mpv's own
// tmpfs, may be written. mpv's own directories, in `own`, are made last,
// once the rest fits, and, with `hiding`, put back where its mounts hide
// them. readstr's own directories are made first, so that they are kept
// out from the start. Returns why, when there is no home directory to keep
// out, readstr's or mpv's own directories cannot be had, or it does not fit.
QString planFiles(FileRules &files, OwnDirectories &own, const QProcessEnvironment &environment, Hiding *hiding) {
    const bool privateTmp = hiding != nullptr;
    const int abi = landlockAbi();
    constexpr quint64 read = LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_READ_DIR;
    constexpr quint64 run = read | LANDLOCK_ACCESS_FS_EXECUTE;
    quint64 readWrite = read | LANDLOCK_ACCESS_FS_WRITE_FILE;
    quint64 write = readWrite | LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_REMOVE_FILE
                    | LANDLOCK_ACCESS_FS_MAKE_DIR | LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_MAKE_SOCK
                    | LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_SYM;
    // Every right of Landlock 1, and of later ABIs what this kernel has.
    files.handled = write | LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_BLOCK;
    if (abi >= 2) {
        files.handled |= LANDLOCK_ACCESS_FS_REFER;
        write |= LANDLOCK_ACCESS_FS_REFER;
    }
    if (abi >= 3) {
        files.handled |= LANDLOCK_ACCESS_FS_TRUNCATE;
        write |= LANDLOCK_ACCESS_FS_TRUNCATE;
        readWrite |= LANDLOCK_ACCESS_FS_TRUNCATE;
    }
    // The devices' ioctls (ABI 5), allowed on the GPU, sound, the terminal
    // and /dev/null alone. Landlock checks them on what a descriptor was
    // opened with, so those mpv inherits, its standard streams among them,
    // keep theirs.
    quint64 control = 0;
    if (abi >= 5) {
        files.handled |= LANDLOCK_ACCESS_FS_IOCTL_DEV;
        control = LANDLOCK_ACCESS_FS_IOCTL_DEV;
    }
    // Signals to, and abstract Unix sockets of, processes outside mpv's
    // confinement (ABI 6). libxcb falls back from X11's abstract socket to
    // the one in the file system.
    files.scoped = abi >= 6 ? LANDLOCK_SCOPE_SIGNAL | LANDLOCK_SCOPE_ABSTRACT_UNIX_SOCKET : 0;

    const QString homeName = environment.value(QStringLiteral("HOME"));
    const QString accountName = accountHome();
    const QString home = hidableDirectory(homeName);
    const QString account = hidableDirectory(accountName);
    // Rather than open the whole of it to mpv.
    if (home.isEmpty() && account.isEmpty())
        return QStringLiteral("there is no home directory to keep it out of ($HOME and the account's home are "
                              "missing, the root, or no directory)");
    // readstr's own, which hold its library and settings, wherever
    // $READSTR_HOME or XDG puts them, made where missing, since their parent
    // would be allowed otherwise, and what readstr puts there later with it.
    QStringList trees = {home, account};
    for (const QString &directory : {Paths::dataDirectory(), Paths::configDirectory(), Paths::cacheDirectory()}) {
        if (!directory.isEmpty())
            makePath(directory);
        const QString at = directory.isEmpty() ? QString() : hidableDirectory(directory);
        if (at.isEmpty())
            return QStringLiteral("could not make readstr's own directory %1 to keep it out of")
                .arg(directory.isEmpty() ? QStringLiteral("(no usable location)") : directory);
        trees << at;
    }
    const SystemDirs dirs = systemDirs();
    // And the runtime directory, but where mpv has its own /tmp and /run,
    // which hide it already, and it may be in /tmp.
    const QString hiddenTmp = hidableDirectory(dirs.tmp);
    const QString hiddenRun = hidableDirectory(dirs.run);
    const auto hides = [](const QString &mount, const QString &path) {
        return !mount.isEmpty() && within(path, mount);
    };
    for (const QString &runtime : {hidableDirectory(environment.value(QStringLiteral("XDG_RUNTIME_DIR"))),
                                   hidableDirectory(dirs.run + QStringLiteral("/user/%1").arg(geteuid()))})
        if (!privateTmp || !(hides(hiddenTmp, runtime) || hides(hiddenRun, runtime)))
            trees << runtime;
    QStringList excluded;
    for (const QString &tree : std::as_const(trees))
        if (!tree.isEmpty() && !excluded.contains(tree))
            excluded << tree;
    QSet<QString> above;
    for (const QString &tree : std::as_const(excluded))
        for (QString up = tree; up != QLatin1String("/");) {
            up = QFileInfo(up).path();
            above.insert(up);
        }
    QStringList homeParents;
    for (const QString &tree : {home, account})
        if (const QString parent = tree.isEmpty() ? QString() : QFileInfo(tree).path();
            !parent.isEmpty() && parent != QLatin1String("/") && !homeParents.contains(parent))
            homeParents << parent;
    // Whether allowing `at` would allow some of what is kept out.
    const auto holdsKeptOut = [&](const QString &at) { return above.contains(at) || excluded.contains(at); };
    const auto inKeptOut = [&](const QString &at) {
        return std::any_of(excluded.cbegin(), excluded.cend(), [&at](const QString &tree) { return within(at, tree); });
    };

    QList<QPair<QString, quint64>> allowed;
    QHash<QString, qsizetype> index;
    const auto allow = [&](const QString &at, quint64 access) {
        if (const auto found = index.constFind(at); found != index.cend()) {
            allowed[*found].second |= access;
            return;
        }
        index.insert(at, allowed.size());
        allowed.append({at, access});
    };
    // Allows `path`, where it leads, unless it is gone or holds some of what
    // is kept out.
    const auto allowAt = [&](const QString &path, quint64 access) {
        const QString at = path.startsWith(QLatin1Char('/')) ? QFileInfo(path).canonicalFilePath() : QString();
        if (!at.isEmpty() && !holdsKeptOut(at))
            allow(at, access);
    };
    // Each entry beside what is kept out, or above it, by where it leads,
    // unless that is in /dev or in what is kept out; none beside a home
    // directory.
    const std::function<void(const QString &)> walk = [&](const QString &directory) {
        const QDir parent(directory);
        const bool besideHome = homeParents.contains(directory);
        const QStringList names =
            parent.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        for (const QString &name : names) {
            const QString path = parent.filePath(name);
            if (excluded.contains(path))
                continue;
            if (above.contains(path)) {
                walk(path);
                continue;
            }
            if (besideHome)
                continue;
            const QString at = QFileInfo(path).canonicalFilePath();
            if (!at.isEmpty() && !holdsKeptOut(at) && !inKeptOut(at) && !within(at, QStringLiteral("/dev")))
                allow(at, run);
        }
    };
    walk(QStringLiteral("/"));

    // $XDG_*_HOME, or its default in the home directory where unset or not
    // absolute, as the XDG base directory specification has it.
    const QString homeBase = homeName.startsWith(QLatin1Char('/'))      ? homeName
                             : accountName.startsWith(QLatin1Char('/')) ? accountName
                                                                         : QString();
    const auto base = [&](const char *name, const char *fallback) {
        const QString value = environment.value(QString::fromLatin1(name));
        return value.startsWith(QLatin1Char('/')) ? value
               : homeBase.isEmpty()               ? QString()
                                                  : homeBase + QLatin1String(fallback);
    };
    const auto in = [](const QString &directory, const char *name) {
        return directory.isEmpty() ? QString() : directory + QLatin1Char('/') + QLatin1String(name);
    };
    const QString config = base("XDG_CONFIG_HOME", "/.config");
    const QString data = base("XDG_DATA_HOME", "/.local/share");
    QString cookie = environment.value(QStringLiteral("XAUTHORITY"));
    if (cookie.isEmpty())
        cookie = in(homeBase, ".Xauthority");
    if (const auto status = statusOf(cookie, true); !status || !S_ISREG(status->st_mode))
        cookie.clear();
    // Each where it leads; but one that leads elsewhere in what is kept out
    // only to an entry of its own name, as stow links ~/.config/mpv to
    // ~/dotfiles/mpv, and not to ~/.ssh, say.
    for (const QString &path :
         {in(config, "mpv"), in(config, "fontconfig"), in(config, "pipewire"), in(config, "pulse"), in(config, "alsa"),
          in(config, "drirc"), in(data, "fonts"), in(data, "icons"), in(homeBase, ".fonts"), in(homeBase, ".icons"),
          in(homeBase, ".drirc"), in(homeBase, ".asoundrc"), in(homeBase, ".XCompose"), cookie}) {
        const QString lexical = path.startsWith(QLatin1Char('/')) ? QDir::cleanPath(path) : QString();
        const QString at = lexical.isEmpty() ? QString() : QFileInfo(lexical).canonicalFilePath();
        if (at.isEmpty() || holdsKeptOut(at))
            continue;
        if (at == lexical || !inKeptOut(at) || QFileInfo(at).fileName() == QFileInfo(lexical).fileName())
            allow(at, read);
    }

    // The GPU (NVIDIA's devices too), sound, the terminal and the devices
    // anything may use, none of them to run.
    QStringList devices = {QStringLiteral("/dev/dri"), QStringLiteral("/dev/snd"), QStringLiteral("/dev/tty"),
                           QStringLiteral("/dev/null")};
    for (const QString &name : QDir(QStringLiteral("/dev"))
                                   .entryList({QStringLiteral("nvidia*")},
                                              QDir::AllEntries | QDir::System | QDir::NoDotAndDotDot))
        devices << QStringLiteral("/dev/") + name;
    for (const QString &device : std::as_const(devices))
        allowAt(device, readWrite | control);
    for (const char *device : {"/dev/zero", "/dev/full", "/dev/random", "/dev/urandom"})
        allowAt(QString::fromLatin1(device), readWrite);
    allowAt(QStringLiteral("/dev/shm"), write);
    // A symbolic link into /proc, readable already, on the systems this
    // runs on.
    if (const QString fd = QFileInfo(QStringLiteral("/dev/fd")).canonicalFilePath();
        !fd.isEmpty() && !within(fd, QStringLiteral("/proc")))
        allowAt(fd, read);
    // Whatever is kept out in it is under mpv's own tmpfs there.
    if (privateTmp && !hiddenTmp.isEmpty())
        allow(hiddenTmp, write);

    static const QString tooMany =
        QStringLiteral("there are more directories or files to let it reach than it can take");
    static const QString tooLong = QStringLiteral("a directory or file to let it reach has too long a path");
    int used = 0;
    const auto add = [&](const QString &path, quint64 access, bool required = false) -> QString {
        const QByteArray bytes = QFile::encodeName(path);
        if (bytes.size() >= PATH_MAX)
            return tooLong;
        if (files.count == FileRules::maxRules || used + bytes.size() + 1 > FileRules::maxText)
            return tooMany;
        std::memcpy(files.text + used, bytes.constData(), size_t(bytes.size()));
        files.text[used + bytes.size()] = '\0';
        files.rules[files.count++] = {used, access, required};
        used += int(bytes.size()) + 1;
        return {};
    };
    for (const auto &[path, access] : std::as_const(allowed))
        if (const QString problem = add(path, access); !problem.isEmpty())
            return problem;
    // Room for mpv's own directories, which are made only now that the rest
    // fits.
    if (files.count + 2 > FileRules::maxRules || used + 2 * PATH_MAX > FileRules::maxText)
        return tooMany;
    own.cache = ownDirectory(Paths::cacheDirectory(), "/mpv/cache");
    own.state = own.cache.isEmpty() ? QString() : ownDirectory(Paths::dataDirectory(), "/mpv/state");
    if (own.cache.isEmpty() || own.state.isEmpty() || holdsKeptOut(own.cache) || holdsKeptOut(own.state))
        return QStringLiteral("could not make its own cache and state directories in readstr's, each a directory "
                              "of this user's with no symbolic link in its way");
    // Required, since mpv is told to write there; and, where the mounts
    // hide one, put back there as it is, in a place Hiding keeps for it.
    for (const QString &directory : {own.cache, own.state}) {
        if (const QString problem = add(directory, write, true); !problem.isEmpty())
            return problem;
        if (!hiding)
            continue;
        const QByteArray bytes = QFile::encodeName(directory);
        for (int i = 0; i < hiding->hiddenCount; ++i) {
            const QByteArray root(hiding->hidden[i].path);
            if (!bytes.startsWith(root + '/'))
                continue;
            // What planHiding() kept beneath it, such as an X cookie there,
            // comes back with it instead, and so is writable like the rest of
            // it; putting it back on its own first would leave the directory
            // made already, and so nothing to mount it on.
            const QByteArray inside = bytes + '/';
            int count = 0;
            for (int j = 0; j < hiding->keptCount; ++j) {
                if (QByteArray(hiding->kept[j].path).startsWith(inside))
                    continue;
                if (count != j)
                    hiding->kept[count] = hiding->kept[j];
                ++count;
            }
            hiding->keptCount = count;
            const auto status = statusOf(directory);
            if (hiding->keptCount == Hiding::maxKept || !status
                || !copyPath(hiding->kept[hiding->keptCount].path, directory))
                return QStringLiteral("could not keep its own cache and state directories within its reach");
            Hiding::Kept &entry = hiding->kept[hiding->keptCount++];
            entry.kind = Hiding::Kind::Writable;
            entry.rootLength = int(root.size());
            entry.device = status->st_dev;
            entry.inode = status->st_ino;
            // A socket refused beneath it comes back with it too, and so is
            // covered there, once it is put back; or, where that does not
            // fit, mpv does not start.
            for (int j = 0; j < hiding->refusedCount; ++j) {
                const Hiding::Covered &socket = hiding->refused[j];
                if (!QByteArray(socket.path).startsWith(inside)
                    || std::any_of(hiding->covered, hiding->covered + hiding->coveredCount,
                                   [&socket](const Hiding::Covered &other) {
                                       return std::strcmp(other.path, socket.path) == 0;
                                   }))
                    continue;
                if (hiding->coveredCount == Hiding::maxCovered)
                    return QStringLiteral("there are more sockets to cover in its own cache and state directories "
                                          "than it can take");
                hiding->covered[hiding->coveredCount++] = socket;
            }
            break;
        }
    }
    return {};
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
    // Whether the Unix sockets are hidden too, as `hiding` says.
    bool hide = true;
    Hiding hiding;
#ifdef READSTR_TESTS
    IsolationFault fault = IsolationFault::None;
#endif
};

// On the heap, since its paths are too big to copy around on a stack.
std::shared_ptr<OwnNetwork> ownNetwork(quint16 port) {
    const auto setup = std::make_shared<OwnNetwork>();
    setup->port = port;
    const unsigned uid = geteuid(), gid = getegid();
    setup->uidMapLength = std::snprintf(setup->uidMap, sizeof setup->uidMap, "%u %u 1\n", uid, uid);
    setup->gidMapLength = std::snprintf(setup->gidMap, sizeof setup->gidMap, "%u %u 1\n", gid, gid);
#ifdef READSTR_TESTS
    setup->fault = isolationFaultForTests();
#endif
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
    if (setup.fault == IsolationFault::Transient)
        return ENOMEM;
#endif
    // The user namespace gives this process the right to set up the network
    // one, and a mount one (see hideUnixSockets()), and no right outside
    // them.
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

#ifdef READSTR_MOUNT_API
// struct mount_attr, which older headers lack.
struct MountAttributes {
    quint64 set = 0;
    quint64 clear = 0;
    quint64 propagation = 0;
    quint64 userNamespace = 0;
};

// A detached copy of what `kept` names, in `tree`, or -1 there when it is
// gone or is not the file planned, which then stays hidden, unless it is
// required, which fails instead (ENOENT, or ESTALE for another file); a
// file or a directory read-only unless Writable, and with no devices or
// setuid programs. Returns 0, or the errno of what failed.
int takeKept(const Hiding::Kept &kept, int *tree) {
    *tree = -1;
    const bool directory = kept.kind == Hiding::Kind::Directory || kept.kind == Hiding::Kind::Writable;
    unsigned flags = OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC | AT_SYMLINK_NOFOLLOW;
    if (directory)
        flags |= AT_RECURSIVE;
    const int fd = int(syscall(SYS_open_tree, AT_FDCWD, kept.path, flags));
    if (fd < 0)
        return errno == ENOENT && !kept.required ? 0 : errno;
    struct stat status{};
    if (fstat(fd, &status) != 0) {
        const int error = errno;
        close(fd);
        return error;
    }
    if (status.st_dev != kept.device || status.st_ino != kept.inode) {
        close(fd);
        return kept.required ? ESTALE : 0;
    }
    if (kept.kind != Hiding::Kind::Socket) {
        MountAttributes attributes;
        attributes.set = MOUNT_ATTR_NOSUID | MOUNT_ATTR_NODEV;
        if (kept.kind != Hiding::Kind::Writable)
            attributes.set |= MOUNT_ATTR_RDONLY;
        if (syscall(SYS_mount_setattr, fd, "", AT_EMPTY_PATH | AT_RECURSIVE, &attributes, sizeof attributes) != 0) {
            const int error = errno;
            close(fd);
            return error;
        }
    }
    *tree = fd;
    return 0;
}

// Mounts `tree`, a detached copy of what `kept` names, back there, on an
// empty file or directory made for it in the tmpfs now over its directory,
// with the directories between (pulse/, user/<uid>/), or, for a Link, makes
// the link again. Returns 0, or the errno of what failed.
int putBack(int tree, const Hiding::Kept &kept) {
    char path[PATH_MAX];
    std::memcpy(path, kept.path, sizeof path);
    for (char *slash = path + kept.rootLength + 1; (slash = std::strchr(slash, '/')); ++slash) {
        *slash = '\0';
        const int error = mkdir(path, 0700) == 0 ? 0 : errno;
        *slash = '/';
        if (error && error != EEXIST)
            return error;
    }
    if (kept.kind == Hiding::Kind::Link)
        return symlink(kept.target, path) == 0 ? 0 : errno;
    if (kept.kind == Hiding::Kind::Directory || kept.kind == Hiding::Kind::Writable) {
        if (mkdir(path, 0755) != 0)
            return errno;
    } else {
        const int file = open(path, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
        if (file < 0)
            return errno;
        close(file);
    }
    return syscall(SYS_move_mount, tree, "", AT_FDCWD, path, MOVE_MOUNT_F_EMPTY_PATH) == 0 ? 0 : errno;
}

// Covers the socket at `covered` with `empty`, a detached copy of
// /dev/null, which is no socket to connect to: whichever socket is there
// now, a bus daemon restarted since the plan among them. Nothing there is
// skipped; anything else there (a symbolic link, a directory, a file) fails
// with ENOTSOCK rather than leave the path to whatever it leads to. Returns
// 0, or the errno of what failed.
int cover(int empty, const Hiding::Covered &covered) {
    struct stat status{};
    if (::lstat(covered.path, &status) != 0)
        return errno == ENOENT ? 0 : errno;
    if (!S_ISSOCK(status.st_mode))
        return ENOTSOCK;
    return syscall(SYS_move_mount, empty, "", AT_FDCWD, covered.path, MOVE_MOUNT_F_EMPTY_PATH) == 0 ? 0 : errno;
}

// Enters the working directory again by its path, which the mounts may have
// hidden while it is still held as it was, so that no relative path, nor
// /proc/self/cwd, reaches below them; or the root, if that fails. Returns 0,
// or the errno of what failed.
int reenterWorkingDirectory() {
    char path[PATH_MAX];
    // The system call, which says "(unreachable)" rather than a path where
    // the C library's getcwd() would allocate.
    const long length = syscall(SYS_getcwd, path, sizeof path);
    if (length > 0 && path[0] == '/' && chdir(path) == 0)
        return 0;
    return chdir("/") == 0 ? 0 : errno;
}
#endif

// Moves this process, in the user namespace enterOwnNetwork() made, into a
// mount namespace of its own, and hides there the Unix sockets in the file
// system it is not to reach, under an empty tmpfs over each directory in
// `hiding`, of no use for devices, setuid programs or anything to run,
// mounts back what it keeps, taken before the tmpfs covered it, and covers
// the D-Bus sockets elsewhere. None of it reaches the namespace readstr is
// in, as the mounts here propagate nowhere. Nothing hidden can be uncovered
// once the capabilities are gone: unmounting needs them, a user namespace
// made later locks these mounts together (and the seccomp filter refuses
// one), and readstr's root, through /proc/<pid>/root, is out of reach by
// Landlock's ptrace restriction, which holds in every Landlock domain
// whatever accesses its ruleset handles: a confined process may not
// ptrace-access one outside its domain, and so may not open its
// /proc/<pid>/root, /proc/<pid>/cwd or descriptors either (which
// isolatedMpvSeesOnlyTheSocketsVideoNeeds checks). What is gone since the
// plan was made is skipped, but for the context's socket, which fails the
// start where it is gone or another. Returns 0, or the errno of what
// failed: ENOSYS where this build has no open_tree(), move_mount() and
// mount_setattr().
int hideUnixSockets(const OwnNetwork &setup) {
#ifdef READSTR_TESTS
    if (setup.fault == IsolationFault::Mounts)
        return EPERM;
#endif
#ifdef READSTR_MOUNT_API
    const Hiding &hiding = setup.hiding;
    // Apart from the network namespace, so that a system refusing this one
    // alone keeps that.
    if (unshare(CLONE_NEWNS) != 0 || mount(nullptr, "/", nullptr, MS_REC | MS_PRIVATE, nullptr) != 0)
        return errno;
    int kept[Hiding::maxKept];
    int empty[Hiding::maxCovered];
    std::fill(std::begin(kept), std::end(kept), -1);
    std::fill(std::begin(empty), std::end(empty), -1);
    int error = 0;
    for (int i = 0; !error && i < hiding.keptCount; ++i)
        if (hiding.kept[i].kind != Hiding::Kind::Link)
            error = takeKept(hiding.kept[i], &kept[i]);
    for (int i = 0; !error && i < hiding.coveredCount; ++i)
        if ((empty[i] = int(syscall(SYS_open_tree, AT_FDCWD, "/dev/null", OPEN_TREE_CLONE | OPEN_TREE_CLOEXEC))) < 0)
            error = errno;
    for (int i = 0; !error && i < hiding.hiddenCount; ++i)
        if (mount("tmpfs", hiding.hidden[i].path, "tmpfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, hiding.hidden[i].options)
                != 0
            && errno != ENOENT)
            error = errno;
    for (int i = 0; !error && i < hiding.keptCount; ++i)
        if (kept[i] >= 0 || hiding.kept[i].kind == Hiding::Kind::Link)
            error = putBack(kept[i], hiding.kept[i]);
    for (int i = 0; !error && i < hiding.coveredCount; ++i)
        error = cover(empty[i], hiding.covered[i]);
    for (const int fd : kept)
        if (fd >= 0)
            close(fd);
    for (const int fd : empty)
        if (fd >= 0)
            close(fd);
    return error ? error : reenterWorkingDirectory();
#else
    Q_UNUSED(setup);
    return ENOSYS;
#endif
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

// What came of each step probeOwnNetwork() tried: the namespaces, with the
// capabilities dropped, and the mounts. An errno, or 0. And whether what
// there is to hide fit the plan, without which the mounts are not tried.
struct Probe {
    int namespaces = 0;
    int mounts = 0;
    bool planned = true;
};

// Tries enterOwnNetwork(), hideUnixSockets(), for what a process with
// readstr's own environment would hide, and dropCapabilities() in a child
// of its own, which reports each over a pipe and exits, so that a system
// that forbids any is known before mpv starts.
Probe probeOwnNetwork() {
    const auto setup = ownNetwork(0);
    Probe probe;
    // What does not fit, the mounts are left untried for, and isolate()
    // could not hide either.
    setup->hide = probe.planned =
        planHiding(setup->hiding, QProcessEnvironment::systemEnvironment(), nullptr, true).isEmpty();
    int report[2];
    if (pipe2(report, O_CLOEXEC) != 0) {
        probe.namespaces = errno;
        return probe;
    }
    const pid_t pid = fork();
    if (pid == 0) {
        close(report[0]);
        // Each step's errno as soon as it is known, so that one killed in
        // between is known by how far it got. The capabilities are dropped
        // even when the mounts fail, since without them the namespaces may
        // still be had.
        int listener = -1;
        int result = enterOwnNetwork(*setup, &listener);
        if (write(report[1], &result, sizeof result) == sizeof result && !result) {
            result = setup->hide ? hideUnixSockets(*setup) : 0;
            if (write(report[1], &result, sizeof result) == sizeof result) {
                result = dropCapabilities();
                if (write(report[1], &result, sizeof result) != sizeof result)
                    _exit(1);
            }
        }
        _exit(0);
    }
    close(report[1]);
    if (pid < 0) {
        probe.namespaces = errno;
        close(report[0]);
        return probe;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0)
        if (errno != EINTR) {
            probe.namespaces = errno;
            close(report[0]);
            return probe;
        }
    int result[3] = {};
    int received = 0;
    for (; received < 3; ++received) {
        ssize_t got;
        while ((got = read(report[0], &result[received], sizeof result[received])) < 0 && errno == EINTR) {
        }
        if (got != ssize_t(sizeof result[received]))
            break;
    }
    close(report[0]);
    // A seccomp filter may kill for unshare() or mount() rather than refuse
    // it.
    const int died = WIFSIGNALED(status) && WTERMSIG(status) == SIGSYS ? EPERM : EINTR;
    if (received == 0 || result[0]) {
        probe.namespaces = received ? result[0] : died;
        return probe;
    }
    if (setup->hide)
        probe.mounts = received > 1 ? result[1] : died;
    probe.namespaces = received > 2 ? result[2] : received > 1 ? died : 0;
    return probe;
}

// Whether `error`, from probeOwnNetwork()'s namespaces, is the system
// refusing them, as it will again, rather than failing for want of memory,
// descriptors or processes, which may pass. EPERM and EACCES are a sysctl,
// an AppArmor profile, a seccomp filter, or a chroot; EINVAL and ENOSYS a
// kernel without user or network namespaces; ENOSPC (EUSERS before
// Linux 4.9) a limit of namespaces, which a sysctl at 0 uses to forbid
// them, or nesting too deep; ENOENT and EROFS a /proc missing or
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

// Whether `error`, from probeOwnNetwork()'s mounts, is the system refusing
// them: EPERM and EACCES a sysctl, an LSM or a seccomp filter, EINVAL a
// kernel without mount namespaces, a root that is not a mount point or a
// kernel that will not copy or change a mount, ENOSYS and EOPNOTSUPP a
// kernel, or a build, without open_tree(), move_mount() or mount_setattr(),
// as they will again; ENOSPC (EUSERS before Linux 4.9) a limit of mount
// namespaces, which a sysctl at 0 uses to forbid them, or of mounts, as it
// may for now. A path to hide that is missing is skipped, not failed. Any
// other failure (ENOTDIR, ELOOP, ENAMETOOLONG...) refuses to start rather
// than give up the hiding.
bool refusesMounts(int error) {
    switch (error) {
    case EPERM:
    case EACCES:
    case EINVAL:
    case ENOSYS:
    case EOPNOTSUPP:
    case ENOSPC:
    case EUSERS:
        return true;
    default:
        return false;
    }
}

// The environment `process` is to run with: an empty one is readstr's own,
// which it inherits.
QProcessEnvironment environmentOf(const QProcess &process) {
    const QProcessEnvironment environment = process.processEnvironment();
    return environment.isEmpty() ? QProcessEnvironment::systemEnvironment() : environment;
}

#ifdef READSTR_LANDLOCK_NET
// Points mpv, and the libraries it loads (fontconfig, Mesa), at its own
// cache and state directories, the only ones it may write.
void useOwnDirectories(QProcessEnvironment &environment, const OwnDirectories &own) {
    environment.insert(QStringLiteral("XDG_CACHE_HOME"), own.cache);
    environment.insert(QStringLiteral("XDG_STATE_HOME"), own.state);
}
#endif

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
}

#ifdef READSTR_TESTS
void setConfinementForTests(std::optional<bool> available) { confinementForTests() = available; }
void setIsolationForTests(std::optional<Isolation> level) { isolationForTests() = level; }
void setIsolationFaultForTests(IsolationFault fault) { isolationFaultForTests() = fault; }
void setSystemDirsForTests(std::optional<SystemDirs> dirs) { systemDirsForTests() = std::move(dirs); }
void setAccountHomeForTests(std::optional<QString> home) { accountHomeForTests() = std::move(home); }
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

bool confineTcpTo(QProcess &process, quint16 port, QString *error) {
#ifdef READSTR_LANDLOCK_NET
    QProcessEnvironment environment = environmentOf(process);
    const auto files = std::make_shared<FileRules>();
    OwnDirectories own;
    if (const QString problem = planFiles(*files, own, environment, nullptr); !problem.isEmpty()) {
        if (error)
            *error = problem;
        return false;
    }
    useOwnDirectories(environment, own);
    process.setProcessEnvironment(environment);
    QProcess *const child = &process;
    process.setChildProcessModifier([child, port, files] { confineChild(child, port, *files); });
    closeInheritedDescriptors(process);
    return true;
#else
    Q_UNUSED(process);
    Q_UNUSED(port);
    Q_UNUSED(error);
    return false;
#endif
}

Isolation isolation(int *error) {
    if (error)
        *error = 0;
    bool keep = true;
#ifdef READSTR_TESTS
    if (isolationForTests())
        return *isolationForTests();
    // A fault made on purpose, or directories standing in for the system's,
    // are neither taken from nor kept for others.
    keep = isolationFaultForTests() == IsolationFault::None && !systemDirsForTests();
#endif
    static std::atomic<int> known = -1;
    if (keep && known >= 0)
        return Isolation(known.load());
    const Probe probe = probeOwnNetwork();
    const auto failed = [error](int failure) {
        if (error)
            *error = failure;
        return Isolation::None;
    };
    Isolation level = Isolation::Full;
    if (probe.namespaces) {
        if (!refusesNamespaces(probe.namespaces))
            return failed(probe.namespaces);
        level = Isolation::None;
        // ENOSPC may only mean the namespace limit is full for now, other
        // sandboxes holding many, so it falls back this once and is asked
        // again next time rather than kept for the rest of a long-running
        // window.
        if (probe.namespaces == ENOSPC)
            keep = false;
    } else if (probe.mounts) {
        if (!refusesMounts(probe.mounts))
            return failed(probe.mounts);
        level = Isolation::Network;
        // A limit, as for the namespaces, is asked again next time.
        if (probe.mounts == ENOSPC || probe.mounts == EUSERS)
            keep = false;
    } else if (!probe.planned) {
        // What there is to hide does not fit, so the mounts could hide none
        // of it, much as where they are refused; what there is may change,
        // so it is asked again next time.
        level = Isolation::Network;
        keep = false;
    }
    if (keep)
        known = int(level);
    return level;
}

bool isolate(QProcess &process, VideoProxy &proxy, QString *error,
             std::function<void(const QString &reason)> handOffFailed, Isolation level,
             const WaylandSockets *wayland) {
#ifdef READSTR_LANDLOCK_NET
    if (level == Isolation::None)
        return false;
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
    const auto setup = ownNetwork(proxy.port());
    setup->hide = level == Isolation::Full;
    QProcessEnvironment environment = environmentOf(process);
    if (setup->hide) {
        if (const QString problem = planHiding(setup->hiding, environment, wayland); !problem.isEmpty()) {
            if (error)
                *error = problem;
            return false;
        }
    }
    // Planned after the hiding, and before anything of `process` changes, so
    // that a refusal changes nothing; mpv's own directories are made last.
    const auto files = std::make_shared<FileRules>();
    OwnDirectories own;
    if (const QString problem = planFiles(*files, own, environment, setup->hide ? &setup->hiding : nullptr);
        !problem.isEmpty()) {
        if (error)
            *error = problem;
        return false;
    }
    if (setup->hide) {
        // The command line outranks mpv.conf, so mpv does not go looking for
        // the PulseAudio socket left hidden. The trailing comma lets an mpv
        // built without PipeWire's output fall back to its others, ALSA's,
        // through pipewire-alsa, reaching the PipeWire socket kept.
        if (setup->hiding.pipeWire)
            process.setArguments(QStringList{QStringLiteral("--ao=pipewire,")} + process.arguments());
        if (setup->hiding.dropPipeWireRemote)
            environment.remove(QStringLiteral("PIPEWIRE_REMOTE"));
        // libwayland and libpipewire take an empty name for one, not for
        // none, as the plan does.
        for (const QString &name : {QStringLiteral("WAYLAND_DISPLAY"), QStringLiteral("PIPEWIRE_RUNTIME_DIR")})
            if (environment.contains(name) && environment.value(name).isEmpty())
                environment.remove(name);
        // A name that led to a kept socket through a hidden symbolic link
        // leads to it by its own path.
        for (const auto &[name, value] : {std::pair{QStringLiteral("WAYLAND_DISPLAY"), setup->hiding.wayland},
                                          std::pair{QStringLiteral("PIPEWIRE_REMOTE"), setup->hiding.pipeWireRemote},
                                          std::pair{QStringLiteral("PIPEWIRE_RUNTIME_DIR"),
                                                    setup->hiding.pipeWireRuntime}})
            if (!value.isEmpty())
                environment.insert(name, value);
    }
    useOwnDirectories(environment, own);
    process.setProcessEnvironment(environment);
    const int sender = channel->ends[1];
    QProcess *const child = &process;
    process.setChildProcessModifier([child, setup, files, sender] {
        int listener = -1;
#ifdef READSTR_TESTS
        if (setup->fault == IsolationFault::NoListener || setup->fault == IsolationFault::NotAListener) {
            if (setup->fault == IsolationFault::NotAListener) {
                if (const int notListening = socket(AF_INET, SOCK_STREAM, 0); notListening >= 0) {
                    sendListener(sender, notListening);
                    close(notListening);
                }
            }
            confineChild(child, setup->port, *files);
            return;
        }
#endif
        if (const int error = enterOwnNetwork(*setup, &listener))
            child->failChildProcessModifier("could not give mpv a network of its own", error);
        if (setup->hide)
            if (const int error = hideUnixSockets(*setup))
                child->failChildProcessModifier("could not hide the Unix sockets mpv is not to reach", error);
        const int sent = sendListener(sender, listener);
        close(listener);
        if (sent)
            child->failChildProcessModifier("could not give mpv a network of its own", sent);
        if (const int error = dropCapabilities())
            child->failChildProcessModifier("could not drop mpv's capabilities", error);
        // Landlock kept inside the namespace too, where it costs nothing,
        // should a way out of it ever be found.
        confineChild(child, setup->port, *files);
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
    Q_UNUSED(level);
    Q_UNUSED(wayland);
    return false;
#endif
}
}
