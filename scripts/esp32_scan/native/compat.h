// SPDX-License-Identifier: AGPL-3.0-or-later
#include <complex.h>
#include <stdlib.h>
#ifndef CMPLXF
#define CMPLXF(x,y) __builtin_complex((float)(x),(float)(y))
#endif
#define heap_caps_aligned_alloc(a,n,caps) aligned_alloc(a, ((n) + (a) - 1) / (a) * (a))
