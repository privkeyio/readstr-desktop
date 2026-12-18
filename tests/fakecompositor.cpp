#include "fakecompositor.h"

#include <QFile>

#include <atomic>
#include <cerrno>
#include <cstdarg>
#include <cstring>
#include <functional>
#include <mutex>
#include <thread>
#include <time.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include <wayland-server.h>

#include "security-context-v1-server-protocol.h"

struct FakeCompositor::State {
    Mode mode = Mode::Offers;
    QByteArray path;
    int listener = -1;
    // Whether this one bound the path, which it is then to remove, and
    // whether it is set up to answer there.
    bool bound = false;
    bool ready = false;
    wl_display *display = nullptr;
    wl_global *global = nullptr;
    // A listener with what it is for, which it is the first member of.
    struct Hook {
        wl_listener listener{};
        State *state = nullptr;
    } clientCreated;
    std::thread thread;
    std::atomic<bool> stop = false;
    mutable std::mutex mutex;
    Seen seen;
    // The read end of the context's close pipe, kept to watch.
    int closeFd = -1;
    wl_event_source *closeWatch = nullptr;

    // A client, until it goes, its listener first.
    struct Client {
        wl_listener destroyed{};
        State *state = nullptr;
        bool context = false;
    };

    static State *of(wl_resource *resource) { return static_cast<State *>(wl_resource_get_user_data(resource)); }

    void record(const std::function<void(Seen &)> &change) {
        const std::lock_guard lock(mutex);
        change(seen);
    }

    static void destroyResource(wl_client *, wl_resource *resource) { wl_resource_destroy(resource); }

    static void setEngine(wl_client *, wl_resource *resource, const char *name) {
        of(resource)->record([name](Seen &seen) { seen.engine = QString::fromUtf8(name); });
    }
    static void setAppId(wl_client *, wl_resource *resource, const char *id) {
        of(resource)->record([id](Seen &seen) { seen.appId = QString::fromUtf8(id); });
    }
    static void setInstanceId(wl_client *, wl_resource *resource, const char *id) {
        of(resource)->record([id](Seen &seen) { seen.instanceId = QString::fromUtf8(id); });
    }
    static void commit(wl_client *, wl_resource *resource) {
        State *state = of(resource);
        state->record([](Seen &seen) { seen.committed = true; });
        if (state->mode == Mode::Refuses)
            wl_resource_post_error(resource, WP_SECURITY_CONTEXT_V1_ERROR_INVALID_METADATA, "refused for the test");
    }

    static void createListener(wl_client *client, wl_resource *resource, uint32_t id, int32_t listenFd,
                               int32_t closeFd) {
        State *state = of(resource);
        static const struct wp_security_context_v1_interface context = {
            destroyResource, setEngine, setAppId, setInstanceId, commit};
        wl_resource *made = wl_resource_create(client, &wp_security_context_v1_interface, 1, id);
        if (!made) {
            wl_client_post_no_memory(client);
            ::close(listenFd);
            ::close(closeFd);
            return;
        }
        wl_resource_set_implementation(made, &context, state, nullptr);
        if (state->mode == Mode::HangsUp) {
            ::close(listenFd);
            ::close(closeFd);
            ::shutdown(wl_client_get_fd(client), SHUT_RDWR);
            return;
        }
        // The old one's watch goes before its descriptor does, so that no
        // descriptor numbered as it is, made since, is watched in its stead.
        wl_event_source *&watch = state->closeWatch;
        if (watch)
            wl_event_source_remove(std::exchange(watch, nullptr));
        {
            const std::lock_guard lock(state->mutex);
            state->seen.created = true;
            state->seen.hungUpAt = 0;
            if (state->closeFd >= 0)
                ::close(state->closeFd);
            state->closeFd = closeFd;
        }
        // Watched for its hangup as it comes, as a compositor watches it.
        watch = wl_event_loop_add_fd(wl_display_get_event_loop(state->display), closeFd, WL_EVENT_READABLE,
                                     closeHungUpNow, state);
        // Listened on as the compositor's own socket is, which takes it.
        if (state->mode != Mode::Offers || wl_display_add_socket_fd(state->display, listenFd) != 0)
            ::close(listenFd);
    }

    static int closeHungUpNow(int, uint32_t mask, void *data) {
        auto *state = static_cast<State *>(data);
        if (!(mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR)))
            return 0;
        timespec now{};
        clock_gettime(CLOCK_MONOTONIC, &now);
        state->record([&now](Seen &seen) { seen.hungUpAt = qint64(now.tv_sec) * 1000000000 + now.tv_nsec; });
        wl_event_source_remove(std::exchange(state->closeWatch, nullptr));
        return 0;
    }

    static void bindManager(wl_client *client, void *data, uint32_t version, uint32_t id) {
        static const struct wp_security_context_manager_v1_interface manager = {destroyResource, createListener};
        wl_resource *resource = wl_resource_create(client, &wp_security_context_manager_v1_interface, int(version), id);
        if (!resource) {
            wl_client_post_no_memory(client);
            return;
        }
        wl_resource_set_implementation(resource, &manager, data, nullptr);
    }

    static void clientGone(wl_listener *listener, void *) {
        auto *client = reinterpret_cast<Client *>(listener);
        if (!client->context)
            client->state->record([](Seen &seen) { --seen.ownClientsOpen; });
        delete client;
    }

    // Floods' client: one accepted, sent wl_registry.global on the
    // registry, the first object libwayland's client makes after the
    // display (2), until it goes, the time is up, or the test is.
    void flood() {
        int client = -1;
        while (!stop && client < 0) {
            pollfd entry{listener, POLLIN, 0};
            if (::poll(&entry, 1, 20) > 0)
                client = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC | SOCK_NONBLOCK);
        }
        if (client < 0)
            return;
        record([](Seen &seen) {
            ++seen.ownClients;
            ++seen.ownClientsOpen;
        });
        // Header (object, size and opcode 0), name, interface as a string
        // with its NUL, padded to four bytes, and version.
        const auto word = [](QByteArray &to, uint32_t value) { to.append(reinterpret_cast<const char *>(&value), 4); };
        static const char interface[] = "wl_flood";
        const uint32_t padded = (sizeof interface + 3) & ~3u;
        QByteArray events;
        for (uint32_t name = 1; name <= 512; ++name) {
            word(events, 2);
            word(events, uint32_t(20 + padded) << 16);
            word(events, 1000 + name);
            word(events, sizeof interface);
            events.append(interface, sizeof interface);
            events.append(QByteArray(int(padded - sizeof interface), '\0'));
            word(events, 1);
        }
        timespec start{};
        clock_gettime(CLOCK_MONOTONIC, &start);
        char sink[4096];
        for (;;) {
            timespec now{};
            clock_gettime(CLOCK_MONOTONIC, &now);
            if (stop || now.tv_sec - start.tv_sec >= floodSeconds)
                break;
            ssize_t got;
            while ((got = ::recv(client, sink, sizeof sink, MSG_DONTWAIT)) > 0) {
            }
            if (got == 0)
                break;
            pollfd entry{client, POLLOUT, 0};
            if (::poll(&entry, 1, 20) > 0) {
                if (entry.revents & (POLLHUP | POLLERR))
                    break;
                const ssize_t sent =
                    ::send(client, events.constData(), size_t(events.size()), MSG_NOSIGNAL | MSG_DONTWAIT);
                if (sent < 0 && errno != EAGAIN)
                    break;
                if (sent > 0)
                    record([sent](Seen &seen) { seen.floodBytes += sent; });
            }
        }
        ::close(client);
        record([](Seen &seen) { --seen.ownClientsOpen; });
    }
    static constexpr int floodSeconds = 5;

    static void clientMade(wl_listener *listener, void *data) {
        State *state = reinterpret_cast<Hook *>(listener)->state;
        auto *client = static_cast<wl_client *>(data);
        // Which socket it came through, by the address its connection was
        // accepted at.
        sockaddr_un address{};
        socklen_t length = sizeof address;
        const bool own = getsockname(wl_client_get_fd(client), reinterpret_cast<sockaddr *>(&address), &length) == 0
                         && state->path == address.sun_path;
        auto *watch = new Client;
        watch->state = state;
        watch->context = !own;
        watch->destroyed.notify = clientGone;
        wl_client_add_destroy_listener(client, &watch->destroyed);
        state->record([own](Seen &seen) {
            if (own) {
                ++seen.ownClients;
                ++seen.ownClientsOpen;
            } else {
                ++seen.contextClients;
            }
        });
    }
};

FakeCompositor::FakeCompositor(const QString &socketPath, Mode mode) : d(std::make_unique<State>()) {
    d->mode = mode;
    d->path = QFile::encodeName(socketPath);
    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    if (size_t(d->path.size()) >= sizeof address.sun_path)
        return;
    std::memcpy(address.sun_path, d->path.constData(), size_t(d->path.size()));
    d->listener = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (d->listener >= 0)
        d->bound = ::bind(d->listener, reinterpret_cast<const sockaddr *>(&address), sizeof address) == 0;
    if (!d->bound || ::listen(d->listener, 16) != 0) {
        if (d->listener >= 0)
            ::close(std::exchange(d->listener, -1));
        return;
    }
    if (mode == Mode::Silent)
        return;
    if (mode == Mode::Floods) {
        d->thread = std::thread([state = d.get()] { state->flood(); });
        return;
    }
    // libwayland's server logs the protocol error Refuses sends, which is
    // the test's to check, not noise for its output.
    wl_log_set_handler_server([](const char *, va_list) {});
    d->display = wl_display_create();
    if (!d->display || wl_display_add_socket_fd(d->display, d->listener) != 0) {
        ::close(std::exchange(d->listener, -1));
        if (d->display)
            wl_display_destroy(std::exchange(d->display, nullptr));
        return;
    }
    // The display has it now.
    d->listener = -1;
    d->clientCreated.state = d.get();
    d->clientCreated.listener.notify = State::clientMade;
    wl_display_add_client_created_listener(d->display, &d->clientCreated.listener);
    if (mode != Mode::Lacks)
        d->global = wl_global_create(d->display, &wp_security_context_manager_v1_interface, 1, d.get(),
                                     State::bindManager);
    d->thread = std::thread([state = d.get()] {
        wl_event_loop *loop = wl_display_get_event_loop(state->display);
        while (!state->stop) {
            wl_display_flush_clients(state->display);
            wl_event_loop_dispatch(loop, 20);
        }
    });
    d->ready = true;
}

FakeCompositor::~FakeCompositor() {
    d->stop = true;
    if (d->thread.joinable())
        d->thread.join();
    if (d->closeWatch)
        wl_event_source_remove(d->closeWatch);
    if (d->display) {
        wl_display_destroy_clients(d->display);
        wl_display_destroy(d->display);
    }
    if (d->listener >= 0)
        ::close(d->listener);
    if (d->closeFd >= 0)
        ::close(d->closeFd);
    if (d->bound)
        ::unlink(d->path.constData());
}

bool FakeCompositor::listening() const {
    return d->ready || ((d->mode == Mode::Silent || d->mode == Mode::Floods) && d->listener >= 0);
}

FakeCompositor::Seen FakeCompositor::seen() const {
    const std::lock_guard lock(d->mutex);
    return d->seen;
}

bool FakeCompositor::closeHungUp() const {
    const std::lock_guard lock(d->mutex);
    if (d->closeFd < 0)
        return false;
    pollfd entry{d->closeFd, POLLIN, 0};
    return ::poll(&entry, 1, 0) > 0 && (entry.revents & POLLHUP);
}

unsigned long FakeCompositor::closePipeInode() const {
    const std::lock_guard lock(d->mutex);
    struct stat status{};
    return d->closeFd >= 0 && ::fstat(d->closeFd, &status) == 0 ? status.st_ino : 0;
}
