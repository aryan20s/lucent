#include "lucent/pad_synth.hpp"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <random>

namespace lucent {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kTwoPi = 2.0 * kPi;

uint32_t fnv1a(const std::string& s) noexcept {
    uint32_t h = 2166136261u;
    for (unsigned char c : s) {
        h ^= c;
        h *= 16777619u;
    }
    return h;
}

std::vector<float> scale_pool(const PadConfig& cfg) {
    static constexpr std::array<float, 19> kWarm = {
        130.81f, 146.83f, 164.81f, 196.00f, 220.00f, 246.94f, 261.63f, 293.66f, 329.63f,
        392.00f, 440.00f, 493.88f, 523.25f, 587.33f, 659.25f, 783.99f, 880.00f, 987.77f, 1046.50f
    };
    static constexpr std::array<float, 16> kGlass = {
        146.83f, 164.81f, 185.00f, 220.00f, 246.94f, 293.66f, 329.63f, 369.99f,
        440.00f, 493.88f, 587.33f, 659.25f, 739.99f, 880.00f, 987.77f, 1174.66f
    };
    static constexpr std::array<float, 18> kVelvet = {
        110.00f, 130.81f, 146.83f, 164.81f, 174.61f, 196.00f, 220.00f, 261.63f, 293.66f,
        329.63f, 349.23f, 392.00f, 440.00f, 523.25f, 587.33f, 659.25f, 783.99f, 880.00f
    };
    static constexpr std::array<float, 17> kDrift = {
        123.47f, 146.83f, 164.81f, 196.00f, 220.00f, 246.94f, 293.66f, 329.63f, 392.00f,
        440.00f, 493.88f, 587.33f, 659.25f, 783.99f, 880.00f, 987.77f, 1174.66f
    };

    std::vector<float> pool;
    auto collect = [&](const auto& arr) {
        for (float f : arr) {
            if (f >= cfg.min_hz && f <= cfg.max_hz) {
                pool.push_back(f);
            }
        }
    };

    switch (cfg.timbre) {
    case PadTimbre::Warm:   collect(kWarm); break;
    case PadTimbre::Glass:  collect(kGlass); break;
    case PadTimbre::Velvet: collect(kVelvet); break;
    case PadTimbre::Drift:  collect(kDrift); break;
    }

    if (pool.size() >= 3) {
        return pool;
    }

    // Fallback: smoothly subdivide narrow custom ranges into 4 musical pitches
    pool.clear();
    constexpr int kSteps = 4;
    const float lo = std::max(80.0f, cfg.min_hz);
    const float hi = std::max(lo + 40.0f, cfg.max_hz);
    const float ratio = std::pow(hi / lo, 1.0f / static_cast<float>(kSteps - 1));
    for (int i = 0; i < kSteps; ++i) {
        pool.push_back(lo * std::pow(ratio, static_cast<float>(i)));
    }
    return pool;
}

struct BiquadLowpass {
    double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    double z1 = 0.0, z2 = 0.0;

    void configure(double cutoff_hz, double q, double sample_rate) noexcept {
        const double fc = std::clamp(cutoff_hz, 80.0, sample_rate * 0.42);
        const double w0 = kTwoPi * fc / sample_rate;
        const double c = std::cos(w0);
        const double s = std::sin(w0);
        const double alpha = s / (2.0 * std::max(0.2, q));
        const double a0 = 1.0 + alpha;
        b0 = ((1.0 - c) * 0.5) / a0;
        b1 = (1.0 - c) / a0;
        b2 = ((1.0 - c) * 0.5) / a0;
        a1 = (-2.0 * c) / a0;
        a2 = (1.0 - alpha) / a0;
    }

    double process(double x) noexcept {
        const double y = b0 * x + z1;
        z1 = b1 * x - a1 * y + z2;
        z2 = b2 * x - a2 * y;
        return y;
    }
};

inline double triangle_wave(double phase_rad) noexcept {
    const double u = std::fmod(phase_rad / kTwoPi, 1.0);
    const double p = u < 0.0 ? u + 1.0 : u;
    return 4.0 * std::abs(p - 0.5) - 1.0;
}

} // namespace

std::string PadSynth::random_seed() {
    static thread_local std::mt19937 rng{std::random_device{}()};
    std::uniform_int_distribution<uint32_t> dist(0, 0xFFFFu);
    char buf[16]{};
    std::snprintf(buf, sizeof(buf), "PAD-%04X", dist(rng));
    return std::string(buf);
}

PadConfig PadSynth::sanitized(const PadConfig& in) noexcept {
    PadConfig c = in;
    if (c.seed.empty()) c.seed = "PAD-4F9A";
    c.min_hz = std::clamp(c.min_hz, 100.0f, 1040.0f);
    c.max_hz = std::clamp(c.max_hz, c.min_hz + 60.0f, 1200.0f);
    c.step_sec = std::clamp(c.step_sec, 0.14f, 0.90f);
    c.note_count = std::clamp(c.note_count, 2, 7);
    c.attack_sec = std::clamp(c.attack_sec, 0.03f, 0.60f);
    c.release_sec = std::clamp(c.release_sec, 0.50f, 3.60f);
    c.warmth_hz = std::clamp(c.warmth_hz, 250.0f, 3600.0f);
    return c;
}

std::vector<MotifNote> PadSynth::compute_motif(const PadConfig& raw_cfg) {
    const PadConfig cfg = sanitized(raw_cfg);
    const std::vector<float> pool = scale_pool(cfg);
    uint32_t h = fnv1a(cfg.seed + ":" + timbre_label(cfg.timbre));

    auto next_rand = [&]() -> double {
        h = h * 1664525u + 1013904223u;
        return static_cast<double>(h) / 4294967296.0;
    };

    std::vector<MotifNote> out;
    out.reserve(static_cast<size_t>(cfg.note_count));
    int prev_idx = -1;
    const int n = static_cast<int>(pool.size());

    for (int i = 0; i < cfg.note_count; ++i) {
        int idx = static_cast<int>(next_rand() * n) % n;
        if (idx == prev_idx && n > 1) {
            idx = (idx + 1 + (idx % 2)) % n;
        }
        prev_idx = idx;
        const float norm = (n > 1) ? static_cast<float>(idx) / static_cast<float>(n - 1) : 0.5f;
        out.push_back(MotifNote{pool[static_cast<size_t>(idx)], norm});
    }
    return out;
}

std::vector<int16_t> PadSynth::synthesize_pcm16(const PadConfig& raw_cfg, int sample_rate) {
    const PadConfig cfg = sanitized(raw_cfg);
    const int sr = std::clamp(sample_rate, 22050, 48000);
    const std::vector<MotifNote> motif = compute_motif(cfg);

    const double total_sec =
        static_cast<double>(cfg.note_count - 1) * cfg.step_sec +
        static_cast<double>(cfg.attack_sec) +
        static_cast<double>(cfg.release_sec) + 0.65;
    const size_t total_frames = static_cast<size_t>(total_sec * static_cast<double>(sr));

    std::vector<double> mono(total_frames, 0.0);

    const double detune_down = std::pow(2.0, -5.0 / 1200.0);
    const double detune_up   = std::pow(2.0,  5.0 / 1200.0);
    const double over_gain   = (cfg.timbre == PadTimbre::Glass) ? 0.24 : 0.18;

    for (size_t idx = 0; idx < motif.size(); ++idx) {
        const size_t start_frame = static_cast<size_t>(static_cast<double>(idx) * cfg.step_sec * sr);
        const size_t attack_frames = std::max<size_t>(1, static_cast<size_t>(cfg.attack_sec * sr));
        const size_t release_frames = std::max<size_t>(1, static_cast<size_t>(cfg.release_sec * sr));
        const size_t voice_frames = attack_frames + release_frames;

        const double f = static_cast<double>(motif[idx].freq_hz);
        const double w1 = kTwoPi * (f * detune_down) / static_cast<double>(sr);
        const double w2 = kTwoPi * (f * detune_up)   / static_cast<double>(sr);
        const double w3 = kTwoPi * (f * 2.0)         / static_cast<double>(sr);

        double p1 = 0.0, p2 = 0.0, p3 = 0.0;
        for (size_t k = 0; k < voice_frames && (start_frame + k) < total_frames; ++k) {
            double env = 0.0;
            if (k < attack_frames) {
                // Smooth half-cosine attack for click-free warm swell
                const double u = static_cast<double>(k) / static_cast<double>(attack_frames);
                env = 0.5 - 0.5 * std::cos(kPi * u);
            } else {
                const double u = static_cast<double>(k - attack_frames) / static_cast<double>(release_frames);
                env = std::exp(-5.4 * u);
            }

            const double s =
                triangle_wave(p1) * 0.52 +
                std::sin(p2) * 0.38 +
                std::sin(p3) * over_gain;

            mono[start_frame + k] += s * env * 0.44;
            p1 += w1;
            p2 += w2;
            p3 += w3;
        }
    }

    // 2-pole Butterworth warm low-pass filter controlled by warmth_hz (default 600 Hz)
    const double timbre_bias =
        (cfg.timbre == PadTimbre::Glass) ? 1.25 :
        (cfg.timbre == PadTimbre::Velvet) ? 0.80 : 1.0;

    BiquadLowpass lpf{};
    lpf.configure(static_cast<double>(cfg.warmth_hz) * timbre_bias, 0.707, static_cast<double>(sr));

    // Stereo diffused delay lines (280ms L / 430ms R)
    const size_t d1_len = static_cast<size_t>(0.28 * sr);
    const size_t d2_len = static_cast<size_t>(0.43 * sr);
    std::vector<double> buf1(d1_len, 0.0);
    std::vector<double> buf2(d2_len, 0.0);
    size_t i1 = 0, i2 = 0;

    BiquadLowpass damp{};
    damp.configure(std::min(2200.0, static_cast<double>(cfg.warmth_hz) * 1.1), 0.707, static_cast<double>(sr));

    std::vector<int16_t> pcm(total_frames * 2, 0);

    for (size_t i = 0; i < total_frames; ++i) {
        const double dry = lpf.process(mono[i]);
        const double tap1 = buf1[i1];
        const double tap2 = buf2[i2];
        const double damped = damp.process(tap1);

        buf1[i1] = dry + tap2 * 0.28;
        buf2[i2] = damped;

        if (++i1 >= d1_len) i1 = 0;
        if (++i2 >= d2_len) i2 = 0;

        // Soft-knee limiter (tanh) + speaker-friendly gain
        const double out_l = std::tanh((dry + damped * 0.34) * 1.45);
        const double out_r = std::tanh((dry + tap2 * 0.34) * 1.45);

        pcm[i * 2]     = static_cast<int16_t>(std::clamp(out_l, -0.98, 0.98) * 32000.0);
        pcm[i * 2 + 1] = static_cast<int16_t>(std::clamp(out_r, -0.98, 0.98) * 32000.0);
    }

    return pcm;
}

} // namespace lucent
