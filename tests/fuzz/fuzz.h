// Shared by the fuzzing harnesses.
#pragma once

#include <cstdio>
#include <cstdlib>

/// Something the code under test promises did not hold: stop, as a crash would.
#define FUZZ_CHECK(cond)                                                                 \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            std::fprintf(stderr, "%s:%d: broken promise: %s\n", __FILE__, __LINE__, #cond); \
            std::abort();                                                                \
        }                                                                                \
    } while (0)
