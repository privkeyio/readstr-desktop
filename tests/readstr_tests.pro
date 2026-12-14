QT += core gui quick quickcontrols2 testlib
CONFIG += c++17 testcase
TARGET = readstr_tests
TEMPLATE = app

include(../src/sources.pri)

HEADERS += fakehttpserver.h fakerelay.h lookupguard.h
SOURCES += readstr_tests.cpp lookupguard.cpp

# lookupguard.cpp stands in for the C library's name lookups, so they are
# exported for Qt's libraries to bind to, and reach the real ones by dlsym.
QMAKE_LFLAGS += -Wl,--export-dynamic-symbol=getaddrinfo -Wl,--export-dynamic-symbol=gethostbyname \
    -Wl,--export-dynamic-symbol=gethostbyname_r -Wl,--export-dynamic-symbol=gethostbyname2_r
LIBS += -ldl
DISTFILES += nip44.vectors.json

# The hooks that only tests may use, such as Fetcher::setResolverForTests.
# The app build (readstr.pro) never defines this.
DEFINES += READSTR_TESTS
