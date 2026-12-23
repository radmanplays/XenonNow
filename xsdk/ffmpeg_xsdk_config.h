/* XSDK/newlib supplies these C99 math functions. The old MSVC-generated
 * FFmpeg config disables them and would emit conflicting static fallbacks. */
#include <math.h>
#undef HAVE_CBRT
#define HAVE_CBRT 1
#undef HAVE_CBRTF
#define HAVE_CBRTF 1
#undef HAVE_RINT
#define HAVE_RINT 1
#undef HAVE_LRINT
#define HAVE_LRINT 1
#undef HAVE_LRINTF
#define HAVE_LRINTF 1
#undef HAVE_ROUND
#define HAVE_ROUND 1
#undef HAVE_ROUNDF
#define HAVE_ROUNDF 1
#undef HAVE_TRUNC
#define HAVE_TRUNC 1
#undef HAVE_TRUNCF
#define HAVE_TRUNCF 1

/* The legacy MSVC configuration did not define GCC's restrict spelling. */
#ifndef av_restrict
#define av_restrict __restrict
#endif
