/* Single-translation-unit miniaudio implementation. Compiled with -w to
 * suppress the thousands of warnings from the header. miniaudio decodes Ogg
 * Vorbis only when the stb_vorbis declarations precede its implementation;
 * stb_vorbis_impl.cpp defines them. */
#define STB_VORBIS_HEADER_ONLY
#include "stb_vorbis.c"

#define MINIAUDIO_IMPLEMENTATION
#include "miniaudio.h"
