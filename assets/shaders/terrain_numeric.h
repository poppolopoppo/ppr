#ifndef PPR_TERRAIN_NUMERIC_H
#define PPR_TERRAIN_NUMERIC_H

#ifdef __cplusplus
#define PPR_TERRAIN_WORD unsigned int
#define PPR_TERRAIN_REAL Real
#else
#define PPR_TERRAIN_WORD uint
#define PPR_TERRAIN_REAL float
#endif

// ------------------------------------------------------------------
// terrain dual addressing and case words
// ------------------------------------------------------------------

// Coordinate is finite and relative to world origin; h > 0, extent > 0.
// PB passes fine-coordinate units with h = 1. Check world/guardian bounds separately.
#ifdef __cplusplus
template<typename Real>
#endif
inline int pprTerrainDualAddress(const PPR_TERRAIN_REAL coordinate, const PPR_TERRAIN_REAL h, const int extent) {
    const PPR_TERRAIN_REAL shifted = coordinate / h - PPR_TERRAIN_REAL(0.5f);
    if (shifted < PPR_TERRAIN_REAL(0)) {
        return -1;
    }

    const int last = extent - 1;
    if (shifted >= PPR_TERRAIN_REAL(last)) {
        return last;
    }

    // Inside the nonnegative interval, truncation equals floor. Clamp before
    // converting so a coordinate far beyond the finite rim cannot overflow int.
    return int(shifted);
}

// The caller loads words[k >> 3u] using its own storage/binding.
inline PPR_TERRAIN_WORD pprTerrainCaseNibble(const PPR_TERRAIN_WORD word, const PPR_TERRAIN_WORD k) {
    return (word >> (4u * (k & 7u))) & 15u;
}

#undef PPR_TERRAIN_WORD
#undef PPR_TERRAIN_REAL

#endif
