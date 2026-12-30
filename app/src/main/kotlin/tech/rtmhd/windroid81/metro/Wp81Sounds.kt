package tech.rtmhd.windroid81.metro

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioTrack
import java.util.concurrent.Executors
import kotlin.math.PI
import kotlin.math.exp
import kotlin.math.sin

/**
 * Lightweight PCM-synthesized Windows Phone 8.1 Metro UI and game sound effects.
 * Zero bundled audio assets required; plays asynchronously off the main thread.
 */
object Wp81Sounds {
    private const val SAMPLE_RATE = 22050
    private val pool = Executors.newSingleThreadExecutor()

    fun tileTap(context: Context) = playTone(context, 780.0, 620.0, 28, 0.16)
    fun back(context: Context) = playTone(context, 520.0, 390.0, 38, 0.15)
    fun start(context: Context) = playChord(context, doubleArrayOf(523.25, 659.25, 783.99), 95, 0.14)
    fun notify(context: Context) = playSequence(context, doubleArrayOf(880.0, 1174.66), 65, 0.18)
    fun lock(context: Context) = playSequence(context, doubleArrayOf(660.0, 440.0), 42, 0.14)
    fun unlock(context: Context) = playSequence(context, doubleArrayOf(440.0, 660.0), 42, 0.14)
    fun gameScore(context: Context) = playTone(context, 740.0, 1046.5, 55, 0.16)
    fun gameOver(context: Context) = playSequence(context, doubleArrayOf(392.0, 330.0, 261.63), 85, 0.18)

    private fun playTone(context: Context, fStart: Double, fEnd: Double, ms: Int, gain: Double) {
        if (!Wp81Theme.soundsEnabled(context)) return
        val samples = (SAMPLE_RATE * ms / 1000).coerceAtLeast(1)
        val pcm = ShortArray(samples)
        var phase = 0.0
        for (i in 0 until samples) {
            val t = i.toDouble() / samples
            val freq = fStart + (fEnd - fStart) * t
            val env = exp(-4.5 * t) * (1.0 - t * 0.1)
            phase += 2.0 * PI * freq / SAMPLE_RATE
            pcm[i] = (sin(phase) * env * gain * Short.MAX_VALUE).toInt().coerceIn(-32767, 32767).toShort()
        }
        emit(pcm)
    }

    private fun playChord(context: Context, freqs: DoubleArray, ms: Int, gain: Double) {
        if (!Wp81Theme.soundsEnabled(context)) return
        val samples = (SAMPLE_RATE * ms / 1000).coerceAtLeast(1)
        val pcm = ShortArray(samples)
        for (i in 0 until samples) {
            val t = i.toDouble() / samples
            val env = exp(-3.5 * t)
            var sum = 0.0
            for (f in freqs) sum += sin(2.0 * PI * f * i / SAMPLE_RATE)
            val v = (sum / freqs.size) * env * gain * Short.MAX_VALUE
            pcm[i] = v.toInt().coerceIn(-32767, 32767).toShort()
        }
        emit(pcm)
    }

    private fun playSequence(context: Context, freqs: DoubleArray, noteMs: Int, gain: Double) {
        if (!Wp81Theme.soundsEnabled(context)) return
        val per = (SAMPLE_RATE * noteMs / 1000).coerceAtLeast(1)
        val pcm = ShortArray(per * freqs.size)
        for (n in freqs.indices) {
            val f = freqs[n]
            for (i in 0 until per) {
                val t = i.toDouble() / per
                val env = exp(-4.0 * t)
                val v = sin(2.0 * PI * f * i / SAMPLE_RATE) * env * gain * Short.MAX_VALUE
                pcm[n * per + i] = v.toInt().coerceIn(-32767, 32767).toShort()
            }
        }
        emit(pcm)
    }

    private fun emit(pcm: ShortArray) {
        pool.execute {
            runCatching {
                val track = AudioTrack.Builder()
                    .setAudioAttributes(
                        AudioAttributes.Builder()
                            .setUsage(AudioAttributes.USAGE_ASSISTANCE_SONIFICATION)
                            .setContentType(AudioAttributes.CONTENT_TYPE_SONIFICATION)
                            .build(),
                    )
                    .setAudioFormat(
                        AudioFormat.Builder()
                            .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                            .setSampleRate(SAMPLE_RATE)
                            .setChannelMask(AudioFormat.CHANNEL_OUT_MONO)
                            .build(),
                    )
                    .setBufferSizeInBytes(pcm.size * 2)
                    .setTransferMode(AudioTrack.MODE_STATIC)
                    .build()
                track.write(pcm, 0, pcm.size)
                track.play()
                Thread.sleep((pcm.size * 1000L / SAMPLE_RATE) + 30L)
                track.release()
            }
        }
    }
}
