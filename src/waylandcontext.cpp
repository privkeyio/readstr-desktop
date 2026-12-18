#include "waylandcontext.h"

#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>

#include <cctype>
#include <cerrno>
#include <climits>
#include <cstdarg>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>
#include <dirent.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <wayland-client.h>

#include "security-context-v1-client-protocol.h"

namespace VideoPlayer {
namespace {
#ifdef READSTR_TESTS
std::optional<int> &timeoutForTests() {
    static std::optional<int> milliseconds;
    return milliseconds;
}
#endif

// Long enough for a busy compositor, short enough that mpv's start is not
// held up for long by one that never answers.
int handshakeTimeoutMs() {
#ifdef READSTR_TESTS
    if (timeoutForTests())
        return *timeoutForTests();
#endif
    return 3000;
}

// libwayland writes a protocol error to stderr itself; the reason comes back
// in the note instead. `readstr play` makes no other Wayland connection.
void quiet(const char *, va_list) {}

// `path` as the address of a Unix socket, or false where it does not fit.
bool unixAddress(const QString &path, sockaddr_un &address) {
    const QByteArray bytes = QFile::encodeName(path);
    if (size_t(bytes.size()) >= sizeof address.sun_path)
        return false;
    address = {};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, bytes.constData(), size_t(bytes.size()));
    return true;
}

constexpr char contextPrefix[] = "readstr-wayland-";
constexpr char contextSocket[] = "wayland-0";

// Whether `name` is that of a context's directory, as mkdtemp() makes it
// from readstr-wayland-XXXXXX.
bool isContextDirectory(const char *name) {
    const size_t prefix = sizeof contextPrefix - 1;
    if (std::strncmp(name, contextPrefix, prefix) != 0 || std::strlen(name) != prefix + 6)
        return false;
    for (const char *c = name + prefix; *c; ++c)
        if (!std::isalnum(static_cast<unsigned char>(*c)))
            return false;
    return true;
}

// The names in the directory `fd`, but . and .., or nullopt where it cannot
// be read.
std::optional<std::vector<QByteArray>> entriesOf(int fd) {
    const int copy = ::fcntl(fd, F_DUPFD_CLOEXEC, 0);
    if (copy < 0)
        return std::nullopt;
    DIR *directory = ::fdopendir(copy);
    if (!directory) {
        ::close(copy);
        return std::nullopt;
    }
    std::vector<QByteArray> names;
    while (const dirent *entry = ::readdir(directory))
        if (std::strcmp(entry->d_name, ".") != 0 && std::strcmp(entry->d_name, "..") != 0)
            names.emplace_back(entry->d_name);
    ::closedir(directory);
    return names;
}

// Whether the context's directory `fd` holds nothing but a wayland-0
// socket nothing listens on: a compositor listens on a live one until the
// run that asked for it is done. An empty one is left, as a run makes its
// directory before it can lock it, and so may be in that moment; one a run
// killed then leaves stays, empty. Connected to through the directory
// held, so that no symbolic link put in its path leads elsewhere.
bool isStale(int fd) {
    const auto names = entriesOf(fd);
    if (!names || names->size() != 1 || names->front() != contextSocket)
        return false;
    struct stat status{};
    if (::fstatat(fd, contextSocket, &status, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISSOCK(status.st_mode))
        return false;
    const QByteArray path = "/proc/self/fd/" + QByteArray::number(fd) + '/' + contextSocket;
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    std::memcpy(address.sun_path, path.constData(), size_t(path.size()));
    const int probe = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (probe < 0)
        return false;
    const int error = ::connect(probe, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0 ? 0 : errno;
    ::close(probe);
    return error == ECONNREFUSED;
}

// Removes from the runtime directory `runtime` the contexts' directories a
// `readstr play` killed before its end (by Ctrl-C, or SIGTERM) left there,
// and only those: of this user's alone, each a directory itself, not a
// symbolic link, not locked by a run still going, and stale (see
// isStale()). Through descriptors, so that nothing swapped in since it was
// looked at is removed in its place.
void sweepStale(const QByteArray &runtime) {
    const int directory = ::open(runtime.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (directory < 0)
        return;
    const auto names = entriesOf(directory);
    for (const QByteArray &name : names ? *names : std::vector<QByteArray>()) {
        struct stat status{};
        if (!isContextDirectory(name.constData())
            || ::fstatat(directory, name.constData(), &status, AT_SYMLINK_NOFOLLOW) != 0 || !S_ISDIR(status.st_mode)
            || status.st_uid != ::geteuid() || (status.st_mode & 07777) != 0700)
            continue;
        const int context = ::openat(directory, name.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (context < 0)
            continue;
        struct stat held{};
        if (::fstat(context, &held) == 0 && held.st_dev == status.st_dev && held.st_ino == status.st_ino
            && ::flock(context, LOCK_EX | LOCK_NB) == 0 && isStale(context)) {
            ::unlinkat(context, contextSocket, 0);
            ::unlinkat(directory, name.constData(), AT_REMOVEDIR);
        }
        ::close(context);
    }
    ::close(directory);
}

struct Globals {
    wp_security_context_manager_v1 *manager = nullptr;
};

void announced(void *data, wl_registry *registry, uint32_t name, const char *interface, uint32_t) {
    auto *globals = static_cast<Globals *>(data);
    if (!globals->manager && std::strcmp(interface, wp_security_context_manager_v1_interface.name) == 0)
        globals->manager = static_cast<wp_security_context_manager_v1 *>(
            wl_registry_bind(registry, name, &wp_security_context_manager_v1_interface, 1));
}

void withdrawn(void *, wl_registry *, uint32_t) {}

const wl_registry_listener registryListener = {announced, withdrawn};

void synced(void *data, wl_callback *, uint32_t) { *static_cast<bool *>(data) = true; }

const wl_callback_listener syncListener = {synced};

// Sends what is queued and waits until the compositor has handled it, as
// wl_display_roundtrip() does, but no longer than `deadline`, so that a
// compositor that never answers cannot hold mpv's start up. Returns why it
// did not get there: the compositor's protocol error, the connection's, or
// the time running out.
QString roundtrip(wl_display *display, const QDeadlineTimer &deadline) {
    // The connection's error, or `fallback` where libwayland has none.
    const auto failure = [display](int fallback) -> QString {
        const int error = wl_display_get_error(display);
        if (error == EPROTO) {
            const wl_interface *interface = nullptr;
            const uint32_t code = wl_display_get_protocol_error(display, &interface, nullptr);
            return interface ? QStringLiteral("the compositor refused it with %1 error %2")
                                   .arg(QString::fromLatin1(interface->name))
                                   .arg(code)
                             : QStringLiteral("the compositor refused it with error %1").arg(code);
        }
        return QStringLiteral("the connection to the compositor failed: ")
               + qt_error_string(error ? error : fallback ? fallback : EIO);
    };
    bool done = false;
    wl_callback *callback = wl_display_sync(display);
    if (!callback)
        return failure(errno);
    wl_callback_add_listener(callback, &syncListener, &done);
    const int fd = wl_display_get_fd(display);
    // Waits for `events` on the connection until the deadline: 1 when they
    // came, 0 when the time ran out, -1 on an error.
    const auto wait = [fd, &deadline](short events) {
        for (;;) {
            pollfd entry{fd, events, 0};
            const int ready = ::poll(&entry, 1, int(qMin<qint64>(deadline.remainingTime(), INT_MAX)));
            if (ready >= 0 || errno != EINTR)
                return ready > 0 ? 1 : ready;
        }
    };
    static const QString late = QStringLiteral("the compositor did not answer in time");
    QString reason;
    while (!done && reason.isEmpty()) {
        // Here too, since a compositor that floods the connection keeps it
        // readable, and the wait below would never run out.
        if (deadline.hasExpired()) {
            reason = late;
            break;
        }
        if (wl_display_prepare_read(display) != 0) {
            if (wl_display_dispatch_pending(display) < 0)
                reason = failure(errno);
            continue;
        }
        int ready = 1;
        int flushError = 0;
        while (wl_display_flush(display) < 0) {
            flushError = errno;
            if (flushError != EAGAIN || (ready = wait(POLLOUT)) <= 0)
                break;
            flushError = 0;
            if (deadline.hasExpired()) {
                ready = 0;
                break;
            }
        }
        // A compositor that hung up on a protocol error sent the error
        // first, so it is read rather than taken for a broken pipe.
        if (ready > 0 && (flushError == 0 || flushError == EPIPE))
            ready = wait(POLLIN);
        if (ready <= 0 || (flushError && flushError != EPIPE)) {
            const int error = ready < 0 ? errno : flushError;
            wl_display_cancel_read(display);
            reason = ready == 0 ? late : failure(error);
            break;
        }
        if (wl_display_read_events(display) < 0 || wl_display_dispatch_pending(display) < 0)
            reason = failure(errno);
    }
    wl_callback_destroy(callback);
    return reason;
}

struct Disconnect {
    void operator()(wl_display *display) const { wl_display_disconnect(display); }
};
}

#ifdef READSTR_TESTS
void setWaylandTimeoutForTests(std::optional<int> milliseconds) { timeoutForTests() = milliseconds; }
#endif

WaylandContext::~WaylandContext() { release(); }

void WaylandContext::release() {
    if (m_closeFd >= 0)
        ::close(std::exchange(m_closeFd, -1));
    // Removed while still locked, so that no other run's sweep takes it.
    if (m_directoryFd >= 0) {
        if (!m_socket.isEmpty())
            ::unlinkat(m_directoryFd, contextSocket, 0);
        if (m_runtimeFd >= 0)
            ::unlinkat(m_runtimeFd, m_directoryName.constData(), AT_REMOVEDIR);
        ::close(std::exchange(m_directoryFd, -1));
    }
    if (m_runtimeFd >= 0)
        ::close(std::exchange(m_runtimeFd, -1));
    m_directoryName.clear();
    m_socket.clear();
    m_sockets = {};
}

QString WaylandContext::open(QProcessEnvironment &environment) {
    release();
    const QString runtime = environment.value(QStringLiteral("XDG_RUNTIME_DIR"));
    if (runtime.startsWith(QLatin1Char('/')))
        sweepStale(QFile::encodeName(runtime));
    // Where libwayland looks, as mpv would; with $WAYLAND_DISPLAY unset or
    // empty and an X11 display, mpv takes that, and there is nothing to ask.
    QString name = environment.value(QStringLiteral("WAYLAND_DISPLAY"));
    if (name.isEmpty()) {
        if (!environment.value(QStringLiteral("DISPLAY")).isEmpty())
            return {};
        name = QStringLiteral("wayland-0");
    }
    if (!name.startsWith(QLatin1Char('/')) && !runtime.startsWith(QLatin1Char('/')))
        return {};
    const QString compositor = name.startsWith(QLatin1Char('/')) ? name : runtime + QLatin1Char('/') + name;
    struct stat status{};
    if (::stat(QFile::encodeName(compositor).constData(), &status) != 0 || !S_ISSOCK(status.st_mode))
        return {};
    // Where the context's socket goes, which a compositor named by an
    // absolute path may lack.
    if (!runtime.startsWith(QLatin1Char('/')))
        return QStringLiteral("there is no runtime directory ($XDG_RUNTIME_DIR) to put its socket in");
    // Which mpv's libwayland could not connect to either.
    sockaddr_un address;
    if (!unixAddress(compositor, address))
        return {};
    // By the path it has with no symbolic link, which mpv's mounts cover,
    // and the file it is, which they keep under no other name.
    const WaylandSockets::Socket compositorSocket{QFileInfo(compositor).canonicalFilePath(), quint64(status.st_dev),
                                                  quint64(status.st_ino)};
    // Non-blocking, so that a compositor whose backlog is full is not waited
    // for past the deadline either; libwayland reads and writes it so.
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC | SOCK_NONBLOCK, 0);
    if (fd < 0)
        return QStringLiteral("could not connect to the compositor: ") + qt_error_string(errno);
    if (::connect(fd, reinterpret_cast<const sockaddr *>(&address), sizeof address) != 0) {
        const int error = errno;
        ::close(fd);
        // Nothing listens there, or a socket of another type does, so mpv
        // would find no compositor either.
        if (error == ECONNREFUSED || error == EPROTOTYPE)
            return {};
        return QStringLiteral("could not connect to the compositor: ") + qt_error_string(error);
    }
    wl_log_set_handler_client(quiet);
    // Takes `fd`, closing it on failure too. Connected by hand rather than by
    // name, so that a $WAYLAND_SOCKET, which libwayland would take first,
    // cannot lead it elsewhere.
    const std::unique_ptr<wl_display, Disconnect> display(wl_display_connect_to_fd(fd));
    if (!display)
        return QStringLiteral("could not connect to the compositor: ") + qt_error_string(errno);
    // What it reads at once, which a compositor flooding it with events
    // would otherwise grow without bound until the deadline.
    wl_display_set_max_buffer_size(display.get(), 65536);
    const QDeadlineTimer deadline(handshakeTimeoutMs());
    Globals globals;
    wl_registry *registry = wl_display_get_registry(display.get());
    if (!registry)
        return QStringLiteral("could not connect to the compositor: ") + qt_error_string(errno);
    wl_registry_add_listener(registry, &registryListener, &globals);
    QString reason = roundtrip(display.get(), deadline);
    wl_registry_destroy(registry);
    if (reason.isEmpty() && !globals.manager)
        // As where readstr itself runs in a security context, since a
        // compositor hides the manager from those.
        reason = QStringLiteral("the compositor offers none");
    if (!reason.isEmpty()) {
        if (globals.manager)
            wp_security_context_manager_v1_destroy(globals.manager);
        return reason;
    }

    const auto made = [this](const QString &why, int error) {
        release();
        return why + qt_error_string(error);
    };
    // A directory for this context alone, for its owner alone, in the
    // runtime directory, which mpv's mounts put back what is kept from.
    // Held open, and locked against other runs' sweeps, from when it is
    // made, and removed through that, as it was found.
    const QByteArray runtimePath = QFile::encodeName(runtime);
    QByteArray pattern = runtimePath + "/" + contextPrefix + "XXXXXX";
    int listener = -1;
    int closeEnds[2] = {-1, -1};
    struct stat bound{};
    const auto hold = [&]() {
        if ((m_runtimeFd = ::open(runtimePath.constData(), O_PATH | O_DIRECTORY | O_CLOEXEC)) < 0
            || !::mkdtemp(pattern.data()))
            return false;
        m_directoryName = pattern.mid(runtimePath.size() + 1);
        m_directoryFd =
            ::openat(m_runtimeFd, m_directoryName.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        // Made, but not held: removed by its path, as it was made.
        if (m_directoryFd < 0) {
            const int error = errno;
            ::rmdir(pattern.constData());
            errno = error;
            return false;
        }
        return ::flock(m_directoryFd, LOCK_EX | LOCK_NB) == 0;
    };
    if (!hold()) {
        reason = made(QStringLiteral("could not make a directory for its socket: "), errno);
    } else {
        const QString socket = QFile::decodeName(pattern) + QLatin1Char('/') + QLatin1String(contextSocket);
        const QString cannotMake = QStringLiteral("could not make its socket: ");
        sockaddr_un own;
        if (!unixAddress(socket, own)) {
            reason = made(cannotMake, ENAMETOOLONG);
        } else if ((listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0)) < 0
                   || ::bind(listener, reinterpret_cast<const sockaddr *>(&own), sizeof own) != 0) {
            reason = made(cannotMake, errno);
        } else {
            m_socket = socket;
            // The file bound, by the directory held, so that mpv's mounts
            // keep that socket and no other put at its path since. The
            // compositor watches the read end of the pipe for the hangup
            // that ends the context, which closing the write end, kept
            // here, gives.
            if (::fstatat(m_directoryFd, contextSocket, &bound, AT_SYMLINK_NOFOLLOW) != 0)
                reason = made(cannotMake, errno);
            else if (!S_ISSOCK(bound.st_mode))
                reason = made(cannotMake, ENOTSOCK);
            else if (::listen(listener, SOMAXCONN) != 0 || ::pipe2(closeEnds, O_CLOEXEC) != 0)
                reason = made(cannotMake, errno);
            else
                m_closeFd = closeEnds[1];
        }
    }
    if (!reason.isEmpty()) {
        if (listener >= 0)
            ::close(listener);
        wp_security_context_manager_v1_destroy(globals.manager);
        return reason;
    }
    // libwayland sends duplicates of the descriptors, so these are closed
    // here at once: after create_listener, closing them is all the protocol
    // allows of them anyway.
    wp_security_context_v1 *context =
        wp_security_context_manager_v1_create_listener(globals.manager, listener, closeEnds[0]);
    const int error = errno;
    ::close(listener);
    ::close(closeEnds[0]);
    if (!context) {
        wp_security_context_manager_v1_destroy(globals.manager);
        return made(QStringLiteral("could not ask the compositor for it: "), error);
    }
    wp_security_context_v1_set_sandbox_engine(context, waylandSandboxEngine);
    wp_security_context_v1_set_app_id(context, waylandAppId);
    wp_security_context_v1_set_instance_id(context, QByteArray::number(qint64(::getpid())).constData());
    wp_security_context_v1_commit(context);
    // So that a protocol error comes back now rather than never, named for
    // the object it is about, which is kept till then. The compositor keeps
    // listening once this connection is gone, as the protocol has it, until
    // the write end closes.
    reason = roundtrip(display.get(), deadline);
    // Destroying it, the one request left after commit, leaves the context
    // registered.
    wp_security_context_v1_destroy(context);
    wp_security_context_manager_v1_destroy(globals.manager);
    if (!reason.isEmpty()) {
        release();
        return reason;
    }
    m_sockets.compositor = compositorSocket;
    m_sockets.context = {m_socket, quint64(bound.st_dev), quint64(bound.st_ino)};
    environment.insert(QStringLiteral("WAYLAND_DISPLAY"), m_socket);
    return {};
}
}
