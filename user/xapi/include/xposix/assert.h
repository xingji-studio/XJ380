#pragma once

#include "stdlib.h"

#ifndef assert
#define assert(expr)      \
    do {                  \
        if (!(expr)) {    \
            abort();      \
        }                 \
    } while (0)
#endif
