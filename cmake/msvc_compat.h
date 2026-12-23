#pragma once
/* Force-included into the manifold submodule target on MSVC-like compilers.
 * The submodule (consumed read-only) calls POSIX strndup, which the MSVC CRT
 * does not declare; C23 makes the implicit declaration a hard error.
 * Guarded on _MSC_VER so MinGW (which has strndup) is untouched. */
#if defined(_MSC_VER)
#include <stddef.h>
char* strndup(const char* s, size_t n);
#endif
