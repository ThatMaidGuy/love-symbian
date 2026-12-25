#pragma once
// Small libc/C++ compatibility additions for the Symbian STLport/libc mix.
#include <math.h>
#ifndef log2
static inline double log2(double x) { return log(x) / 0.693147180559945309417; }
#endif
#ifndef log2f
static inline float log2f(float x) { return logf(x) / 0.693147180559945309417f; }
#endif
