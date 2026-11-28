/* nz-lib-xsf: the parts of Audacious' libaudcore/audio.h that its PSF code uses (little-endian hosts) */
#pragma once
#include <stdint.h>
#define FROM_LE16(x) ((uint16_t)(x))
#define FROM_LE32(x) ((uint32_t)(x))
#define TO_LE16(x) ((uint16_t)(x))
#define TO_LE32(x) ((uint32_t)(x))
#define bswap16(x) __builtin_bswap16(x)
#define bswap32(x) __builtin_bswap32(x)
#define bswap64(x) __builtin_bswap64(x)
