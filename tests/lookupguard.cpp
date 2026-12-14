#include "lookupguard.h"

#include "fetcher.h"

#include <QMutex>
#include <atomic>
#include <cerrno>
#include <dlfcn.h>
#include <netdb.h>
#include <utility>

namespace {
QMutex overlayMutex;
QStringList overlayNames;
std::atomic<int> lookupCount{0};

// Whether the lookup of `name` is refused: true for an overlay name, which
// is recorded.
bool refused(const char *name) {
    ++lookupCount;
    if (!name)
        return false;
    const QString host = QString::fromUtf8(name);
    if (Fetcher::overlayNetwork(host).isEmpty())
        return false;
    const QMutexLocker lock(&overlayMutex);
    overlayNames << host;
    return true;
}

template <typename Function> Function next(Function, const char *symbol) {
    return reinterpret_cast<Function>(dlsym(RTLD_NEXT, symbol));
}
}

extern "C" int getaddrinfo(const char *node, const char *service, const struct addrinfo *hints,
                           struct addrinfo **res) {
    static const auto real = next(&getaddrinfo, "getaddrinfo");
    if (refused(node))
        return EAI_NONAME;
    return real(node, service, hints, res);
}

extern "C" struct hostent *gethostbyname(const char *name) {
    static const auto real = next(&gethostbyname, "gethostbyname");
    if (refused(name)) {
        h_errno = HOST_NOT_FOUND;
        return nullptr;
    }
    return real(name);
}

extern "C" int gethostbyname_r(const char *name, struct hostent *ret, char *buf, size_t buflen,
                               struct hostent **result, int *h_errnop) {
    static const auto real = next(&gethostbyname_r, "gethostbyname_r");
    if (refused(name)) {
        *result = nullptr;
        *h_errnop = HOST_NOT_FOUND;
        return ENOENT;
    }
    return real(name, ret, buf, buflen, result, h_errnop);
}

extern "C" int gethostbyname2_r(const char *name, int af, struct hostent *ret, char *buf, size_t buflen,
                                struct hostent **result, int *h_errnop) {
    static const auto real = next(&gethostbyname2_r, "gethostbyname2_r");
    if (refused(name)) {
        *result = nullptr;
        *h_errnop = HOST_NOT_FOUND;
        return ENOENT;
    }
    return real(name, af, ret, buf, buflen, result, h_errnop);
}

bool LookupGuard::active() {
    return dlsym(RTLD_DEFAULT, "getaddrinfo") == reinterpret_cast<void *>(&getaddrinfo)
        && dlsym(RTLD_DEFAULT, "gethostbyname") == reinterpret_cast<void *>(&gethostbyname)
        && dlsym(RTLD_DEFAULT, "gethostbyname_r") == reinterpret_cast<void *>(&gethostbyname_r)
        && dlsym(RTLD_DEFAULT, "gethostbyname2_r") == reinterpret_cast<void *>(&gethostbyname2_r);
}

QStringList LookupGuard::takeOverlayLookups() {
    const QMutexLocker lock(&overlayMutex);
    return std::exchange(overlayNames, {});
}

int LookupGuard::lookups() { return lookupCount; }
