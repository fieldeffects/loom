/* MSVC CRT lacks POSIX strndup (used by the manifold submodule). Provide it.
 * Guarded on _MSC_VER: MinGW already has strndup in its CRT. */
#include "msvc_compat.h"

#if defined(_MSC_VER)
#include <stdlib.h>
#include <string.h>

char* strndup(const char* s, size_t n) {
    size_t len = 0;
    while (len < n && s[len]) ++len;
    char* p = (char*)malloc(len + 1);
    if (p) {
        memcpy(p, s, len);
        p[len] = '\0';
    }
    return p;
}
#endif
