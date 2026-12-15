#pragma once

#include <QHostAddress>
#include <QObject>
#include <QProcess>
#include <QProcessEnvironment>
#include <QStringList>
#include <QTcpServer>
#include <QUrl>
#include <functional>
#include <memory>
#include <optional>

// The HTTP proxy mpv's http and https requests go through, so that no video
// URL from someone else's event can have them reach this machine or the
// local network, whatever it leads to: a redirect, a playlist entry, or an
// HLS variant or segment. Other TCP connections mpv makes (a tcp:// or
// httpproxy:// URL in a manifest) skip it, and VideoPlayer::isolate leaves
// them nowhere else to go, or, where it cannot, confineTcpTo keeps them to
// its port at any address. It listens on 127.0.0.1 alone, at a port the
// system picks, and in mpv's own network namespace when adopt() hands it that
// listener, and takes two kinds of request, each on its own connection:
//
// - a plain http GET or HEAD in absolute form (GET http://host/path), sent
//   on to the host in origin form with "Connection: close", so the next
//   request, which may be for another host, comes on a new connection and is
//   checked again; and
// - CONNECT host:port, for https, answered by a tunnel through which the TLS
//   is mpv's own. A redirect to a new host, or a segment on another one, is
//   a new CONNECT, and so a new check.
//
// The host is checked as Fetcher's publicHostsOnly checks it: refused by its
// name or literal address (Fetcher::isLocalHost, isHomeNetworkName), then
// looked up, every address it resolves to having to be public. The
// connection then goes to one of those checked addresses, never to the name,
// so a second answer to the same name (DNS rebinding) cannot move it. Any
// port from 1 to 65535 is taken, for http and CONNECT alike, since a public
// host serves video on other ports than 80 and 443 too, and the address, not
// the port, is what keeps the local network out. A host that fails the check
// is refused with 403, and a request that is not HTTP, a malformed port among
// them, with 400. A .onion or .i2p host is the exception, as it is for
// Fetcher (Fetcher::refusedOverlayHost()): it is refused with 403 unless the
// proxy picked for it is a SOCKS5 proxy that looks names up itself, and then
// goes to that proxy by name, never looked up here. A .exit host is always
// refused with 403.
//
// It holds few connections, a small request head that must arrive quickly,
// and little data in memory: it reads from one side only as fast as the
// other takes it.
class VideoProxy : public QObject {
    Q_OBJECT

public:
    struct Limits {
        int maxConnections = 32;
        // The request line and headers, which mpv keeps to a few hundred
        // bytes.
        qint64 maxHeadBytes = 16 * 1024;
        // How long a new connection has to send its request.
        int headTimeoutMs = 10 * 1000;
        // The lookup and the connection to the host, together.
        int connectTimeoutMs = 30 * 1000;
        // How long an open relay may go without a byte moving either way,
        // read from one side or taken by the other. Long, since a paused
        // video's stream rests until mpv's cache wants more.
        int idleTimeoutMs = 10 * 60 * 1000;
        // The most each direction holds in memory.
        qint64 bufferBytes = 256 * 1024;
    };

    explicit VideoProxy(QObject *parent = nullptr);
    ~VideoProxy() override;

    void setLimits(const Limits &limits) { m_limits = limits; }
    Limits limits() const { return m_limits; }

    // Listens on 127.0.0.1 at a port the system picks.
    bool listen();
    QHostAddress address() const { return m_server.serverAddress(); }
    quint16 port() const { return m_server.serverPort(); }
    QString errorString() const { return m_server.errorString(); }
    // Takes the connections to `descriptor`, a TCP socket listening in
    // another network namespace (mpv's, see VideoPlayer::isolate), as it
    // takes its own, through a duplicate of it, so the caller closes
    // `descriptor` whatever comes of it. Returns false, with the reason in
    // `error`, when it cannot.
    bool adopt(qintptr descriptor, QString *error = nullptr);
    // The connections open now.
    int connections() const { return *m_connections; }

private:
    class Connection;
    void accept(QTcpServer &server);

    QTcpServer m_server;
    QTcpServer m_adopted;
    Limits m_limits;
    // Shared with each connection, which counts itself out when it goes,
    // even after the proxy.
    std::shared_ptr<int> m_connections = std::make_shared<int>(0);
};

// How `readstr play` runs mpv behind the proxy.
namespace VideoPlayer {
// What FFmpeg may open, for mpv's own streams and for what a demuxer (HLS)
// opens in turn: http and https, the tls and tcp under them, httpproxy,
// which https goes through the proxy with, crypto for encrypted HLS, and
// data: URIs. Everything else (rtmp, rtsp's udp, ftp, file, udp, unix...)
// is left out, since it would not go through the proxy.
inline constexpr char protocolWhitelist[] = "http,https,tls,tcp,httpproxy,crypto,data";
// What FFmpeg may demux, the forms a web video (NIP-71's mp4, webm and HLS
// among them) comes in, with HLS's and DASH's segments, audio renditions
// and subtitles, which FFmpeg holds to the same list. It leaves out rtsp,
// whose demuxer opens tcp:// itself, past the proxy, and sdp and rtp,
// which open udp.
inline constexpr char formatWhitelist[] =
    "mov,mp4,matroska,webm,hls,dash,mpegts,mp3,aac,ac3,eac3,ogg,flac,wav,webvtt";
// mpv's options for playing `url` through the proxy at 127.0.0.1:`port`,
// with "--" before the URL so no URL can pass for an option.
QStringList mpvArguments(quint16 port, const QUrl &url);
// mpv's environment: `base` with no_proxy gone, which FFmpeg would follow
// to skip the proxy, and the proxy as http_proxy and https_proxy for any
// helper mpv runs.
QProcessEnvironment mpvEnvironment(quint16 port, QProcessEnvironment base);
// The Landlock ABI this kernel offers, or 0 without Landlock or when this
// build's headers predate its network rules. From 4 it can confine a
// process's TCP connections to given ports.
int landlockAbi();
// Whether mpv can be confined (landlockAbi() >= 4). Without it the
// protocols the whitelist keeps for the proxy's sake, tcp, tls and
// httpproxy, could still name a host on the local network directly, in a
// playlist or manifest, so mpv is not run at all.
bool canConfine();
#ifdef READSTR_TESTS
// Has canConfine() answer `available`, or the kernel again with nullopt,
// so tests do not depend on the kernel they run on.
void setConfinementForTests(std::optional<bool> available);
#endif
// Has `process`, and whatever it runs, connect over TCP to `port` alone, at
// any address, from before it starts, so a protocol that does not go
// through the proxy (an httpproxy:// or tcp:// URL a manifest names, say)
// cannot reach a host on the local network. Any address, since Landlock
// rules name ports only: a listener on that port elsewhere stays
// reachable. When the confinement fails in the child, so does the start,
// rather than run mpv unconfined. Returns false, setting nothing, when this
// build cannot confine at all.
bool confineTcpTo(QProcess &process, quint16 port);
// Whether this system lets an unprivileged process have user and network
// namespaces of its own, which isolate() needs, asked of a child made for
// the purpose that tries the whole setup, since a sysctl, an AppArmor
// profile or a container's seccomp filter can each forbid it. A refusal or
// a success is kept for later calls, except a full namespace limit, which
// may free up and so is asked again. A failure that may pass (no memory, no
// descriptors) is not, and leaves its errno in `error` (0 otherwise), so
// the caller can refuse to start rather than settle for less.
bool canIsolate(int *error = nullptr);
#ifdef READSTR_TESTS
// Has canIsolate() answer `available`, or the system again with nullopt.
void setIsolationForTests(std::optional<bool> available);
// What isolate() is to get wrong on purpose, so its failures run on any
// system with Landlock: the namespaces refused in the child, as a system
// that forbids them refuses them, or, without entering them, no listener
// handed over, or a TCP socket that is not listening.
enum class IsolationFault { None, Namespaces, NoListener, NotAListener };
void setIsolationFaultForTests(IsolationFault fault);
#endif
// What confineTcpTo does, and before it moves `process` into user and
// network namespaces of its own, with no capabilities even as root there,
// where the only interface is loopback and 127.0.0.1 at the proxy's port a
// listener that `proxy` adopts once the process starts. Every other IP
// address, the rest of 127.0.0.0/8 and the local network among them, is
// unreachable, over TCP and UDP alike, and so are abstract Unix sockets,
// which belong to the network namespace. Unix sockets in the file system do
// not, so the process still reaches Wayland, PipeWire, the D-Bus buses, and
// the resolver daemons behind nss-resolve and nss-mdns, through which a host
// name can still be looked up, as it could with Landlock alone. When the
// namespaces or the confinement fail in the child, so does the start, and
// when the listener does not reach the proxy, the process is killed and
// `handOffFailed` called with the reason. Returns false when this build
// cannot confine at all, setting nothing, or when the channel for the
// listener cannot be made, with the reason in `error`.
bool isolate(QProcess &process, VideoProxy &proxy, QString *error = nullptr,
             std::function<void(const QString &reason)> handOffFailed = {});
}
