#pragma once

#include "lucent/types.hpp"

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

namespace lucent::win {

class AudioPlayer {
public:
    AudioPlayer() = default;
    ~AudioPlayer();

    AudioPlayer(const AudioPlayer&) = delete;
    AudioPlayer& operator=(const AudioPlayer&) = delete;

    // Synthesizes and plays the warm pad asynchronously on a background thread.
    // Smoothly interrupts any previous cue if clicked rapidly.
    void play_async(const PadConfig& cfg);
    void stop();

private:
    std::mutex mu_;
    std::atomic<uint64_t> generation_{0};
    std::thread worker_;
};

} // namespace lucent::win
