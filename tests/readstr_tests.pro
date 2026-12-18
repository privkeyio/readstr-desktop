QT += core gui quick quickcontrols2 testlib
CONFIG += c++17 testcase
TARGET = readstr_tests
TEMPLATE = app

include(../src/sources.pri)

HEADERS += fakehttpserver.h fakerelay.h lookupguard.h
SOURCES += readstr_tests.cpp lookupguard.cpp

# A fake compositor, with libwayland's server, offers mpv's Wayland
# security context to `readstr play` (fakecompositor.cpp); the protocol's
# code comes from sources.pri, the server's header from here.
linux {
    PKGCONFIG += wayland-server
    wayland_server_header.input = WAYLAND_PROTOCOLS
    wayland_server_header.output = ${QMAKE_FILE_BASE}-server-protocol.h
    wayland_server_header.commands = $$shell_quote($$WAYLAND_SCANNER) server-header ${QMAKE_FILE_IN} ${QMAKE_FILE_OUT}
    wayland_server_header.variable_out = HEADERS
    wayland_server_header.CONFIG += target_predeps no_link
    QMAKE_EXTRA_COMPILERS += wayland_server_header
    HEADERS += fakecompositor.h
    SOURCES += fakecompositor.cpp
}

# lookupguard.cpp stands in for the C library's name lookups, so they are
# exported for Qt's libraries to bind to, and reach the real ones by dlsym.
QMAKE_LFLAGS += -Wl,--export-dynamic-symbol=getaddrinfo -Wl,--export-dynamic-symbol=gethostbyname \
    -Wl,--export-dynamic-symbol=gethostbyname_r -Wl,--export-dynamic-symbol=gethostbyname2_r
LIBS += -ldl
DISTFILES += nip44.vectors.json

# The hooks that only tests may use, such as Fetcher::setResolverForTests.
# The app build (readstr.pro) never defines this.
DEFINES += READSTR_TESTS
