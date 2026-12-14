#pragma once

#include <QStringList>

// In the test binary, getaddrinfo, gethostbyname, gethostbyname_r and
// gethostbyname2_r are the guard's own, so every name lookup Qt or the C
// library is asked for, by Fetcher or by Qt itself, passes through it. Any
// other name goes on to the real function unchanged; a name that
// Fetcher::overlayNetwork() puts in an overlay network is recorded and fails
// as unknown, so it never reaches the system's resolver.
namespace LookupGuard {
// Whether the process resolves the four functions to the guard's.
bool active();
// The overlay names asked for since the last call, emptying the record.
QStringList takeOverlayLookups();
// How many lookups of any name the guard has seen.
int lookups();
}
