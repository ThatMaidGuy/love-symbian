#ifndef SYMBIAN_SHIM_ALLOCA_H
#define SYMBIAN_SHIM_ALLOCA_H
#include <stddef.h>
#ifndef alloca
#define alloca(size) __builtin_alloca(size)
#endif
#endif
