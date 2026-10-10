#include <limits.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "openarena.h"

#if CHAR_BIT != 8
#error "openarena requires 8-bit bytes"
#endif

#if !defined(UINTPTR_MAX)
#error "openarena requires uintptr_t"
#endif

const char *oa_status_string(oa_status status)
{
    switch (status) {
    case OA_OK:
        return "ok";
    case OA_INVALID_ARGUMENT:
        return "invalid argument";
    case OA_OUT_OF_MEMORY:
        return "out of memory";
    case OA_ALIGNMENT_INVALID:
        return "invalid alignment";
    case OA_INVALID_FREE:
        return "invalid free";
    case OA_EXHAUSTED:
        return "exhausted";
    default:
        return "unknown status";
    }
}
