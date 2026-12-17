package com.lucent.app

import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicLong

/**
 * Low-overhead native AudioTrack player streaming stereo PCM16 directly from C++20 lucent::PadSynth.
 * Runs on a single reused background thread with instant generation-based interruption for old phones.
 */
object PadAudioPlayer {
    private val executor = Executors.newSingleThreadExecutor()
    private val gen = AtomicLong(0)
    @Volatile private var currentTrack: AudioTrack? = null

    fun play(cfg: PadTuning) {
        val myGen = gen.incrementAndGet()
        val snap = cfg.copy()

        // Interrupt any active playback immediately
        try {
            currentTrack?.pause()
            currentTrack?.flush()
        } catch (_: Throwable) {}

        executor.execute {
            if (gen.get() != myGen) return@execute
            // 32 kHz stereo is light on older phone CPUs while preserving 100% fidelity for warm pads!
            val sampleRate = 32000
            val pcm = LucentCore.nativeSynthesizePadPcm16(
                snap.seed, snap.timbre, snap.minHz, snap.maxHz,
                snap.stepSec, snap.noteCount, snap.attackSec, snap.releaseSec, snap.warmthHz,
                sampleRate
            )
            if (pcm.isEmpty() || gen.get() != myGen) return@execute

            val minBuf = AudioTrack.getMinBufferSize(
                sampleRate,
                AudioFormat.CHANNEL_OUT_STEREO,
                AudioFormat.ENCODING_PCM_16BIT
            )
            val chunkShorts = maxOf(minBuf, 2048)

            val track = AudioTrack.Builder()
                .setAudioAttributes(
                    AudioAttributes.Builder()
                        .setUsage(AudioAttributes.USAGE_ASSISTANCE_SONIFICATION)
                        .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                        .build()
                )
                .setAudioFormat(
                    AudioFormat.Builder()
                        .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                        .setSampleRate(sampleRate)
                        .setChannelMask(AudioFormat.CHANNEL_OUT_STEREO)
                        .build()
                )
                .setBufferSizeInBytes(chunkShorts * 2)
                .setTransferMode(AudioTrack.MODE_STREAM)
                .build()

            currentTrack = track
            try {
                track.play()
                var offset = 0
                while (offset < pcm.size && gen.get() == myGen) {
                    val count = minOf(chunkShorts, pcm.size - offset)
                    val written = track.write(pcm, offset, count)
                    if (written <= 0) break
                    offset += written
                }
            } catch (_: Throwable) {
            } finally {
                try {
                    track.stop()
                    track.release()
                } catch (_: Throwable) {}
                if (currentTrack === track) currentTrack = null
            }
        }
    }
}
