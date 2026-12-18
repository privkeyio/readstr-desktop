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
// The variable naming the descriptor, the write end of a pipe the window
// reads, on which `readstr play` reports how its start went, in one line:
// "started full", "started network" or "started none" for the isolation mpv
// got, once it has started, or "failed " and the reason.
inline constexpr char statusFdVariable[] = "READSTR_PLAY_STATUS_FD";
// Those lines, and the start of a failure's, as both sides spell them.
inline constexpr char statusStartedFull[] = "started full";
inline constexpr char statusStartedNetwork[] = "started network";
inline constexpr char statusStartedNone[] = "started none";
inline constexpr char statusFailed[] = "failed ";
// The longest line the window reads there, past which it stops reading.
inline constexpr int maxStatusLineBytes = 4096;
// mpv's environment: `base` with no_proxy gone, which FFmpeg would follow
// to skip the proxy, and the proxy as http_proxy and https_proxy for any
// helper mpv runs. DBUS_SESSION_BUS_ADDRESS and DBUS_SYSTEM_BUS_ADDRESS go
// too, since a bus can start any program outside mpv's confinement (the
// session bus's systemd --user, for one) and hold readstr's secrets (the
// Secret Service), and statusFdVariable, which names no descriptor of mpv's.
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
// reachable. A seccomp filter besides lets socket() and socketpair() make
// Unix, IP and netlink sockets alone, so none of another family (AF_VSOCK,
// which reaches the host of a virtual machine and belongs to no network
// namespace and no Landlock rule, AF_PACKET, AF_BLUETOOTH...) is to be
// had, and has io_uring_setup() and clone3() fail as on a kernel without
// them, unshare() and clone() refuse a new user namespace, and ioctl()
// refuses TIOCSTI and TIOCLINUX, which type into a terminal. The same
// Landlock ruleset keeps its files to what video needs, for the process's
// $HOME and $XDG_*_HOME: it may read and run what is outside its home
// directory (the process's and the password database's), its runtime
// directory, and the other entries in the directory holding its home
// directory, /proc and /sys among it, but not /dev; read in its home
// directory only mpv's configuration and what its libraries look for
// (fonts, icons, the fontconfig, PipeWire, PulseAudio, ALSA and Mesa
// settings, the X11 compose file) and the X11 cookie; read and write in
// /dev only the GPU, sound, the terminal, /dev/null and the like, with
// their ioctls where the kernel can tell them apart, and /dev/shm; and
// write besides only mpv's own cache and state directories, in readstr's
// (cache/mpv/cache and data/mpv/state), made now where missing, which
// $XDG_CACHE_HOME and $XDG_STATE_HOME are set to in its environment, so
// that fontconfig's and Mesa's caches go there too. Where Landlock can
// (ABI 6), it may neither signal nor reach the abstract Unix sockets of
// processes outside its confinement. When the confinement fails in the
// child, a symbolic link put since in a path to allow among the reasons,
// so does the start, rather than run mpv unconfined. Returns false,
// setting nothing, when this build cannot confine at all, or, with the
// reason in `error`, when there is no home directory to keep out, mpv's
// own directories cannot be made, or the files to allow do not fit.
bool confineTcpTo(QProcess &process, quint16 port, QString *error = nullptr);
// How much of isolate() this system allows: none of it (Landlock, through
// confineTcpTo, is all there is), the user and network namespaces but not
// the mounts that hide Unix sockets, or the whole.
enum class Isolation { None, Network, Full };
// What isolate() this system allows, asked of a child made for the purpose
// that tries the whole setup for what a process with readstr's own
// environment would hide, since a sysctl, an AppArmor profile or a
// container's seccomp filter can each forbid the namespaces, and an LSM, or
// a kernel without open_tree() and move_mount(), the mounts. Where there is
// more to hide or keep than isolate() can take, counting room for covering
// the Wayland socket a WaylandContext would take mpv's place on (and for
// keeping the context's), the mounts are not tried, and the answer is
// Network, as where they are refused. An answer is kept
// for later calls, except a full namespace or mount limit, which may free
// up and so is asked again. A failure that may pass (no memory, no
// descriptors), or one of the mounts that is no refusal, is not, and
// leaves its errno in `error` (0 otherwise), with None, so the caller can
// refuse to start rather than settle for less.
Isolation isolation(int *error = nullptr);
#ifdef READSTR_TESTS
// Has isolation() answer `level`, or the system again with nullopt.
void setIsolationForTests(std::optional<Isolation> level);
// What isolate() is to get wrong on purpose, so its failures run on any
// system with Landlock: the namespaces refused in the child, as a system
// that forbids them refuses them, the mounts refused there (isolation()
// too then answers Network, where the namespaces are allowed), the
// namespaces failing for want of memory, as may pass (isolation() then
// answers with the error), or, without entering the namespaces, no listener
// handed over, or a TCP socket that is not listening.
enum class IsolationFault { None, Namespaces, Mounts, Transient, NoListener, NotAListener };
void setIsolationFaultForTests(IsolationFault fault);
#endif
// The roots isolate() and isolation() take for /run and /tmp, which tests
// change to hide directories of their own; /run/udev, /run/user/<uid> and
// /tmp/.X11-unix move with them.
struct SystemDirs {
    QString run;
    QString tmp;
};
#ifdef READSTR_TESTS
// Has isolate() and isolation() take `dirs`, or /run and /tmp again with
// nullopt.
void setSystemDirsForTests(std::optional<SystemDirs> dirs);
// Has confineTcpTo() and isolate() take `home` for the password database's
// home directory (an empty one for none), or the database's again with
// nullopt, so tests keep the developer's own out of their plans.
void setAccountHomeForTests(std::optional<QString> home);
#endif
// The Wayland sockets of a security context made for mpv (see
// WaylandContext), each with the file it was when made, by device and
// inode: the compositor's own, by its path with no symbolic link, which
// $WAYLAND_DISPLAY no longer names, and the context's, which it does.
struct WaylandSockets {
    struct Socket {
        QString path;
        quint64 device = 0;
        quint64 inode = 0;
    };
    Socket compositor;
    Socket context;
};
// What confineTcpTo does, and before it moves `process` into user and
// network namespaces of its own, with no capabilities even as root there,
// where the only interface is loopback and 127.0.0.1 at the proxy's port a
// listener that `proxy` adopts once the process starts. Every other IP
// address, the rest of 127.0.0.0/8 and the local network among them, is
// unreachable, over TCP and UDP alike, and so are abstract Unix sockets,
// which belong to the network namespace.
//
// Unix sockets in the file system do not, so with `level` Full the process
// gets a mount namespace of its own too, where empty tmpfs mounts hide the
// directories that hold them: all of /run, with the system bus, systemd,
// the resolver daemons and whatever else a system keeps there (Docker's
// socket among them); $XDG_RUNTIME_DIR, where it is not in /run or /tmp;
// /tmp, with X11's, tmux's, screen's and other programs' sockets; and
// /dev/shm, whose files are shared memory, sockets or anything else. A
// D-Bus socket $DBUS_SESSION_BUS_ADDRESS or $DBUS_SYSTEM_BUS_ADDRESS names
// elsewhere, or an SSH agent's $SSH_AUTH_SOCK does, is covered by
// /dev/null, whichever socket is there as the process starts; one made
// later is not, and anything there that is no socket fails the start. Only
// what video needs comes back: in the runtime directory, or below it,
// Wayland's socket ($WAYLAND_DISPLAY) and
// PipeWire's (pipewire-0 and $PIPEWIRE_REMOTE), or PulseAudio's
// (pulse/native) where there is no PipeWire socket, mpv being told
// otherwise to use PipeWire with --ao=pipewire, (whose trailing comma lets
// it fall back to its other outputs, ALSA's among them, where it has no
// PipeWire one), put before the arguments
// `process` has (so they are to be set first); /run/udev,
// read-only, for finding the GPU, and NixOS's /run/opengl-driver and
// /run/current-system; and X11's socket for $DISPLAY, with $XAUTHORITY if
// hidden, where there is no Wayland socket but a $DISPLAY and mpv shows
// video through X11 alone. Each is kept as the very file that was planned
// (a socket for a socket, never through a symbolic link), and never as the
// D-Bus sockets themselves under another name. With `wayland`, the
// compositor's own socket is refused and covered as the D-Bus sockets are,
// and the context's is kept only as the very socket made for it: where
// another is there now, nothing is kept for Wayland, and the start is
// refused (see below). With `level` Network
// nothing is hidden, and every Unix socket in the file system stays
// reachable, the D-Bus buses among them.
//
// The files are kept as confineTcpTo keeps them, by rules opened after the
// mounts, so they hold for what the process sees, and with `level` Full it
// may write in its own /tmp too, and its /dev/shm is its own; with Network
// the /tmp it sees is the system's, which it may not write, and /dev/shm
// the system's, which it may.
//
// None of it stops what the sockets kept allow: a compositor that grants
// every client the protocols for input or screen capture grants mpv them
// too through the Wayland (or X11) socket, unless $WAYLAND_DISPLAY names a
// security context's (see WaylandContext), whose clients the compositor may
// deny them, and PipeWire's lets it record and play. With Network every Unix socket in the file system stays
// reachable too, since Landlock checks no connection to one.
//
// When the namespaces, the hiding or the confinement fail in the child, so
// does the start, and when the listener does not reach the proxy, the
// process is killed and `handOffFailed` called with the reason. Returns
// false when this build cannot confine at all, or `level` is None, setting
// nothing, or, changing nothing of `process`, when the channel for the
// listener cannot be made, what is to be hidden does not fit, or the files
// cannot be confined as confineTcpTo says, or the context's socket is no
// longer the one made, with the reason in `error`.
bool isolate(QProcess &process, VideoProxy &proxy, QString *error = nullptr,
             std::function<void(const QString &reason)> handOffFailed = {}, Isolation level = Isolation::Full,
             const WaylandSockets *wayland = nullptr);
}
