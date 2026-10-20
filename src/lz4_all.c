/*
 * Builds the parts of LZ4 that BAE uses as a single translation unit.
 *
 * Listing lz4.c, lz4hc.c, lz4frame.c and xxhash.c in BAE.pro does not work:
 * qmake silently drops a source file that another source #includes, and LZ4
 * does that internally (lz4hc.c includes lz4.c, xxhash.h includes xxhash.c),
 * which leaves LZ4_decompress_safe, XXH32 and others unresolved at link time.
 *
 * Starfield v3 BA2s use LZ4 blocks (lz4.c); Skyrim SE BSAs use LZ4 frames (lz4frame.c).
 */
#include "lz4/lib/lz4.c"
#include "lz4/lib/lz4hc.c"
#include "lz4/lib/lz4frame.c"
#include "lz4/lib/xxhash.c"
