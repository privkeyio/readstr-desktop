# Shared by readstr.pro and tests/readstr_tests.pro.
QT += network sql dbus qml quick websockets

# BIP-340 signatures on Nostr events, checked and made, and the ECDH of
# NIP-44; OpenSSL's libcrypto for NIP-44's ChaCha20, HMAC-SHA256, and HKDF;
# libqrencode for the QR code of a nostrconnect:// link.
LIBS += -lsecp256k1 -lcrypto -lqrencode
# RE2 matches the keyword filters' regular expressions in linear time; it
# is linked through pkg-config, which also brings the Abseil libraries it
# needs.
CONFIG += link_pkgconfig
PKGCONFIG += re2

# libwayland's client asks the compositor for a security context for mpv
# (src/waylandcontext.cpp), with the code for the protocol made by
# wayland-scanner from wayland-protocols' description of it: libwayland
# 1.23 for capping what a compositor can make it buffer, and
# wayland-protocols 1.32, the first with the security context.
linux {
    !system(pkg-config --atleast-version=1.23 wayland-client): \
        error("libwayland-client 1.23 or later is needed (the wayland package), and pkg-config found none")
    !system(pkg-config --atleast-version=1.32 wayland-protocols): \
        error("wayland-protocols 1.32 or later is needed, for the security context protocol, and pkg-config found none")
    PKGCONFIG += wayland-client
    WAYLAND_PROTOCOLS_DIR = $$system(pkg-config --variable=pkgdatadir wayland-protocols)
    WAYLAND_SCANNER = $$system(pkg-config --variable=wayland_scanner wayland-scanner)
    isEmpty(WAYLAND_PROTOCOLS_DIR): error("wayland-protocols is needed, and pkg-config could not find it")
    isEmpty(WAYLAND_SCANNER): error("wayland-scanner is needed, and pkg-config could not find it")
    WAYLAND_PROTOCOLS = $$WAYLAND_PROTOCOLS_DIR/staging/security-context/security-context-v1.xml

    wayland_client_header.input = WAYLAND_PROTOCOLS
    wayland_client_header.output = ${QMAKE_FILE_BASE}-client-protocol.h
    wayland_client_header.commands = $$shell_quote($$WAYLAND_SCANNER) client-header ${QMAKE_FILE_IN} ${QMAKE_FILE_OUT}
    wayland_client_header.variable_out = HEADERS
    wayland_client_header.CONFIG += target_predeps no_link

    wayland_code.input = WAYLAND_PROTOCOLS
    wayland_code.output = ${QMAKE_FILE_BASE}-protocol.c
    wayland_code.commands = $$shell_quote($$WAYLAND_SCANNER) private-code ${QMAKE_FILE_IN} ${QMAKE_FILE_OUT}
    wayland_code.variable_out = SOURCES

    QMAKE_EXTRA_COMPILERS += wayland_client_header wayland_code
    INCLUDEPATH += $$OUT_PWD

    HEADERS += $$PWD/waylandcontext.h
    SOURCES += $$PWD/waylandcontext.cpp
}

VERSION = 0.5.0
DEFINES += READSTR_VERSION=\\\"$$VERSION\\\"

INCLUDEPATH += $$PWD

HEADERS += \
    $$PWD/articlemodel.h \
    $$PWD/backend.h \
    $$PWD/cli.h \
    $$PWD/discovery.h \
    $$PWD/feedparser.h \
    $$PWD/fetcher.h \
    $$PWD/filepicker.h \
    $$PWD/keystore.h \
    $$PWD/keywordfilter.h \
    $$PWD/library.h \
    $$PWD/nip19.h \
    $$PWD/nip44.h \
    $$PWD/nostrevent.h \
    $$PWD/nostrsource.h \
    $$PWD/localnetwork.h \
    $$PWD/markdown.h \
    $$PWD/opml.h \
    $$PWD/paths.h \
    $$PWD/portalfilepicker.h \
    $$PWD/qrcode.h \
    $$PWD/relaypool.h \
    $$PWD/remotesigner.h \
    $$PWD/sanitizer.h \
    $$PWD/savedviews.h \
    $$PWD/settings.h \
    $$PWD/signer.h \
    $$PWD/smallfile.h \
    $$PWD/sourcemodel.h \
    $$PWD/store.h \
    $$PWD/sync.h \
    $$PWD/theme.h \
    $$PWD/thumbnails.h \
    $$PWD/translator.h \
    $$PWD/videoproxy.h \
    $$PWD/wipe.h

SOURCES += \
    $$PWD/articlemodel.cpp \
    $$PWD/backend.cpp \
    $$PWD/cli.cpp \
    $$PWD/discovery.cpp \
    $$PWD/feedparser.cpp \
    $$PWD/fetcher.cpp \
    $$PWD/keystore.cpp \
    $$PWD/keywordfilter.cpp \
    $$PWD/library.cpp \
    $$PWD/nip19.cpp \
    $$PWD/nip44.cpp \
    $$PWD/nostrevent.cpp \
    $$PWD/nostrsource.cpp \
    $$PWD/localnetwork.cpp \
    $$PWD/markdown.cpp \
    $$PWD/opml.cpp \
    $$PWD/paths.cpp \
    $$PWD/portalfilepicker.cpp \
    $$PWD/qrcode.cpp \
    $$PWD/relaypool.cpp \
    $$PWD/remotesigner.cpp \
    $$PWD/sanitizer.cpp \
    $$PWD/savedviews.cpp \
    $$PWD/settings.cpp \
    $$PWD/signer.cpp \
    $$PWD/sourcemodel.cpp \
    $$PWD/store.cpp \
    $$PWD/sync.cpp \
    $$PWD/theme.cpp \
    $$PWD/thumbnails.cpp \
    $$PWD/translator.cpp \
    $$PWD/videoproxy.cpp

RESOURCES += $$PWD/resources.qrc
