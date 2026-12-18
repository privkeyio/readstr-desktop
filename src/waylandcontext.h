#pragma once

#include <QByteArray>
#include <QProcessEnvironment>
#include <QString>
#include <optional>

#include "videoproxy.h"

namespace VideoPlayer {
// The sandbox engine and the application ID a WaylandContext gives the
// compositor, the latter that of readstr.desktop.
inline constexpr char waylandSandboxEngine[] = "readstr";
inline constexpr char waylandAppId[] = "readstr";

// A Wayland security context (wp_security_context_manager_v1) for mpv, so
// that the compositor knows its connection for a sandboxed one and may
// withhold from it the privileged protocols it grants other clients (on the
// wlroots family, virtual keyboards, screen capture and the clipboard
// managers' data control, as its policy for security contexts has it). The
// compositor listens for it on a socket of its own, in a directory made for
// it in the runtime directory, until this is destroyed: mpv is told that
// socket in place of the compositor's, which the mounts of
// VideoPlayer::isolate then keep instead, since it is the one
// $WAYLAND_DISPLAY names, and cover the compositor's (see sockets()).
class WaylandContext {
public:
    WaylandContext() = default;
    // Has the compositor stop listening for the context, by closing the
    // descriptor it watches for that, and removes the socket and its
    // directory, through the directories held open since they were made.
    // Connections made already stay as they are.
    ~WaylandContext();
    WaylandContext(const WaylandContext &) = delete;
    WaylandContext &operator=(const WaylandContext &) = delete;

    // Asks the compositor that `environment` leads to ($WAYLAND_DISPLAY, or
    // wayland-0 where that and $DISPLAY are unset or empty, in
    // $XDG_RUNTIME_DIR unless absolute) for a security context, waiting a few
    // seconds at most for it to answer, and where it makes one, sets
    // $WAYLAND_DISPLAY in `environment` to the absolute path of its socket.
    // Returns why it made none, leaving `environment` as it was, or nothing
    // when it made one or there is no Wayland compositor there to ask that
    // mpv could reach either (an X11 session, no socket where the name
    // leads, one nothing listens on, one of another type, or a path too long
    // for a socket's address). No descriptor of it is left open but the one
    // the compositor watches, and the context's directory and the runtime
    // directory, all close on exec.
    //
    // First it removes what a `readstr play` killed before its end left in
    // the runtime directory: a directory named as the context's are, of
    // this user's alone, holding nothing but a wayland-0 socket nothing
    // listens on any more, and not locked by the run that made it, which
    // holds its lock until it is done with it. An empty one stays, as a run
    // makes its directory before it locks it.
    QString open(QProcessEnvironment &environment);
    // The socket mpv is to connect to, or nothing before open() made one.
    QString socketPath() const { return m_socket; }
    // The compositor's own socket and the context's, as they were when the
    // context was made, for VideoPlayer::isolate to refuse the former and
    // keep the latter alone; or null before open() made one.
    const WaylandSockets *sockets() const { return m_closeFd >= 0 ? &m_sockets : nullptr; }

private:
    void release();

    int m_closeFd = -1;
    // The runtime directory, and the context's directory in it, locked,
    // held from when it was made.
    int m_runtimeFd = -1;
    int m_directoryFd = -1;
    QByteArray m_directoryName;
    QString m_socket;
    WaylandSockets m_sockets;
};

#ifdef READSTR_TESTS
// Has WaylandContext::open() wait `milliseconds` for the compositor, or a
// few seconds again with nullopt.
void setWaylandTimeoutForTests(std::optional<int> milliseconds);
#endif
}
