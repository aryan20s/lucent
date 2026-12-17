#include "audio_win.hpp"

#include "lucent/pad_synth.hpp"

#include <windows.h>
#include <mmsystem.h>

#include <chrono>

namespace lucent::win {

AudioPlayer::~AudioPlayer() {
    stop();
}

void AudioPlayer::stop() {
    generation_.fetch_add(1, std::memory_order_relaxed);
    std::lock_guard<std::mutex> lock(mu_);
    if (worker_.joinable()) {
        worker_.join();
    }
}

void AudioPlayer::play_async(const PadConfig& cfg) {
    const uint64_t my_gen = generation_.fetch_add(1, std::memory_order_relaxed) + 1;
    std::lock_guard<std::mutex> lock(mu_);
    if (worker_.joinable()) {
        worker_.join();
    }

    PadConfig copy = cfg;
    worker_ = std::thread([this, copy, my_gen]() {
        constexpr int kSampleRate = 44100;
        std::vector<int16_t> pcm = PadSynth::synthesize_pcm16(copy, kSampleRate);
        if (pcm.empty() || generation_.load(std::memory_order_relaxed) != my_gen) {
            return;
        }

        WAVEFORMATEX wfx{};
        wfx.wFormatTag = WAVE_FORMAT_PCM;
        wfx.nChannels = 2;
        wfx.nSamplesPerSec = kSampleRate;
        wfx.wBitsPerSample = 16;
        wfx.nBlockAlign = static_cast<WORD>(wfx.nChannels * (wfx.wBitsPerSample / 8));
        wfx.nAvgBytesPerSec = wfx.nSamplesPerSec * wfx.nBlockAlign;

        HWAVEOUT hwo = nullptr;
        if (waveOutOpen(&hwo, WAVE_MAPPER, &wfx, 0, 0, CALLBACK_NULL) != MMSYSERR_NOERROR || !hwo) {
            return;
        }

        WAVEHDR hdr{};
        hdr.lpData = reinterpret_cast<LPSTR>(pcm.data());
        hdr.dwBufferLength = static_cast<DWORD>(pcm.size() * sizeof(int16_t));

        if (waveOutPrepareHeader(hwo, &hdr, sizeof(hdr)) == MMSYSERR_NOERROR) {
            waveOutWrite(hwo, &hdr, sizeof(hdr));
            while ((hdr.dwFlags & WHDR_DONE) == 0) {
                if (generation_.load(std::memory_order_relaxed) != my_gen) {
                    waveOutReset(hwo);
                    break;
                }
                std::this_thread::sleep_for(std::chrono::milliseconds(15));
            }
            waveOutUnprepareHeader(hwo, &hdr, sizeof(hdr));
        }

        waveOutClose(hwo);
    });
}

} // namespace lucent::win
