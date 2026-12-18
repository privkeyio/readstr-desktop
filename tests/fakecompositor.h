#pragma once

#include <QString>
#include <memory>

// A Wayland compositor of the tests' own, with libwayland's server, on a
// socket at a path given, in a thread of its own, which offers
// wp_security_context_manager_v1 or not, and writes down what it is asked
// for. A context it is asked for it listens for on the descriptor it is
// given, as a compositor would, so that a client connecting through it is
// seen. Kept apart from readstr_tests.cpp, so libwayland's server headers
// meet nothing of its client's there.
class FakeCompositor {
public:
    enum class Mode {
        // Offers the manager, and makes the contexts asked for.
        Offers,
        // Offers no manager, as a compositor without the protocol, or one
        // to a client in a security context already.
        Lacks,
        // Answers with a protocol error on commit.
        Refuses,
        // Listens, but never accepts, so never answers.
        Silent,
        // Accepts, then sends wl_registry.global events, without end, for
        // a few seconds at most, and never answers the client's sync.
        Floods,
        // Hangs up on the client as it asks for a context, with no protocol
        // error.
        HangsUp,
    };

    // What it was asked for and saw.
    struct Seen {
        bool created = false;
        QString engine;
        QString appId;
        QString instanceId;
        bool committed = false;
        // Clients connected through the context's socket.
        int contextClients = 0;
        // When the context's close descriptor hung up, on CLOCK_MONOTONIC,
        // in nanoseconds, or 0 while it has not.
        qint64 hungUpAt = 0;
        // Clients on the compositor's own socket, all of them, and those
        // connected and not gone.
        int ownClients = 0;
        int ownClientsOpen = 0;
        // The bytes of events Floods got sent to its client.
        qint64 floodBytes = 0;
    };

    FakeCompositor(const QString &socketPath, Mode mode);
    ~FakeCompositor();
    FakeCompositor(const FakeCompositor &) = delete;
    FakeCompositor &operator=(const FakeCompositor &) = delete;

    bool listening() const;
    Seen seen() const;
    // Whether the close descriptor of the context it was asked for has hung
    // up, as it does once every write end of it is closed.
    bool closeHungUp() const;
    // The inode of the pipe the close descriptor is the read end of, or 0.
    unsigned long closePipeInode() const;

private:
    struct State;
    std::unique_ptr<State> d;
};
