#pragma once

#include "lucent/types.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace lucent {

class PadSynth {
public:
    // Generates a new deterministic 4-hex-digit pad seed ("PAD-XXXX")
    static std::string random_seed();

    // Clamps tuning fields into safe acoustic ranges
    static PadConfig sanitized(const PadConfig& cfg) noexcept;

    // Computes the deterministic multi-note melodic contour within [min_hz, max_hz]
    static std::vector<MotifNote> compute_motif(const PadConfig& cfg);

    // Synthesizes stereo interleaved 16-bit PCM (L, R, L, R...) at sample_rate.
    // Includes warm triangle+sine voices, gentle upper-octave harmonic sheen for
    // small laptop/phone speakers, 2-pole Butterworth low-pass (warmth_hz, default 600 Hz),
    // diffused stereo delay tail, and soft-knee limiter.
    static std::vector<int16_t> synthesize_pcm16(const PadConfig& cfg, int sample_rate = 44100);
};

} // namespace lucent
