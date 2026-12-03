package net.openwire

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioDeviceInfo
import android.media.AudioFormat
import android.media.AudioManager
import android.media.AudioTrack
import android.media.MediaCodec
import android.media.MediaCodecList
import android.media.MediaFormat
import java.nio.ByteBuffer

/**
 * PCM out, from one of two sources:
 *
 *  - **direct** (`direct = true`): the server sends raw s16le, so the frame goes
 *    straight into AudioTrack. No MediaCodec, no decoder, nothing to fail on a
 *    device that ships without an Opus decoder.
 *  - **opus**: the platform decoder (c2.android.opus.decoder) turns Opus into PCM.
 *
 * Buffer depth is the whole stutter story. The consumer drains the reorder tree
 * straight into the track, so the *track* buffer is what actually absorbs network
 * jitter — the tree only fixes ordering. This used to shrink the track to 3
 * frames (60 ms) for latency, which is less than one Wi-Fi power-save hiccup.
 * [TRACK_FRAMES] is the allocation request; the running depth is [SHALLOW_FRAMES]
 * stability.
 *
 * A null packet means "that frame never arrived": one frame of silence is written
 * so the output clock stays honest, instead of letting the track underrun and
 * re-prime, which is what makes packet loss audible as a stutter.
 *
 * Every write is guarded. A dead AudioTrack throws IllegalStateException, and an
 * exception on the jitter thread kills the whole process.
 */
class OpusPlayer(
    private val rate: Int = SAMPLE_RATE,
    private val channels: Int = CHANNELS,
    private val direct: Boolean = false,
    private val context: Context? = null
) {
    private var codec: MediaCodec? = null
    private var track: AudioTrack? = null
    private var presentationUs = 0L
    private var trimNext = 0
    private var frameSamples = rate * FRAME_MS / 1000
    private var frameBytes = frameSamples * channels * 2
    private var silence = ByteArray(frameBytes)

    // What the decoder actually reports, which is not guaranteed to be what we
    // asked for.
    private var trackRate = rate
    private var trackChannels = channels

    @Volatile private var released = false

    /** Smoothed output level 0..1, for the UI meter. */
    @Volatile var level: Float = 0f
        private set

    /** AudioTrack buffer depth in ms, for the UI. */
    @Volatile var bufferMs: Int = 0
        private set

    /** True when frames go through MediaCodec rather than straight to the track. */
    @Volatile var decoding: Boolean = false
        private set

    /** Frames handed to the decoder, and bytes it has produced. */
    @Volatile var fed: Long = 0
        private set
    @Volatile var produced: Long = 0
        private set

    /** Loudest sample the decoder has produced. */
    @Volatile var peak: Float = 0f
        private set

    /** First exception the decode path hit, for the UI. */
    @Volatile var firstError: String = ""
        private set

    fun start() {
        if (direct) {
            decoding = false
        } else {
            if (!hasOpusDecoder()) {
                // Falling through would write Opus bytes into a PCM track, which
                // is a wall of full-scale noise, not silence. Fail visibly.
                throw IllegalStateException("this device has no opus decoder")
            }
            val format = MediaFormat.createAudioFormat(
                MediaFormat.MIMETYPE_AUDIO_OPUS, rate, channels
            )
            format.setByteBuffer("csd-0", ByteBuffer.wrap(opusHead()))
            format.setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, 2048)

            val decoder = MediaCodec.createDecoderByType(MediaFormat.MIMETYPE_AUDIO_OPUS)
            decoder.configure(format, null, null, 0)
            decoder.start()
            codec = decoder
            decoding = true
        }

        openTrack()
    }

    private fun openTrack() {
        val minBuffer = AudioTrack.getMinBufferSize(
            trackRate,
            AudioFormat.CHANNEL_OUT_STEREO,
            AudioFormat.ENCODING_PCM_16BIT
        )
        val bytesPerFrame = frameSamples * trackChannels * 2
        val want = maxOf(minBuffer, bytesPerFrame * TRACK_FRAMES)

        // Low-latency mode only pays off on a local output. Over A2DP the codec
        // adds far more than the track ever will, and a fast track on a deep
        // Bluetooth path is where the underruns come from.
        val wired = !bluetoothOut()
        val player = buildTrack(want, lowLatency = wired)

        player.play()

        // Allocate deep, then shrink. getMinBufferSize() reports 280 ms on this
        // ROM, and a blocking write keeps whatever is allocated completely full,
        // so the listener pays that as delay. setBufferSizeInFrames() lowers the
        // running target without rebuilding the track. A fast track can hold one
        // frame; the mixer path needs two to survive a scheduling hiccup.
        val shallow = frameSamples * (if (wired) 1 else SHALLOW_FRAMES)
        val got = try {
            player.setBufferSizeInFrames(shallow)
        } catch (_: Throwable) {
            want / (trackChannels * 2)
        }
        bufferMs = try {
            (if (got > 0) got else player.bufferSizeInFrames) * 1000 / trackRate
        } catch (_: Throwable) {
            want * 1000 / (trackRate * trackChannels * 2)
        }

        track = player
    }

    /**
     * True when the media route is a Bluetooth sink. A fast track on an A2DP
     * path trades a few milliseconds for underruns it cannot hear the benefit
     * of, so the flag is only turned on for a local output.
     */
    private fun bluetoothOut(): Boolean {
        val ctx = context ?: return false
        val am = ctx.getSystemService(Context.AUDIO_SERVICE) as? AudioManager ?: return false
        return try {
            @Suppress("DEPRECATION")
            if (am.isBluetoothA2dpOn || am.isBluetoothScoOn) return true
            am.getDevices(AudioManager.GET_DEVICES_OUTPUTS).any {
                it.type == AudioDeviceInfo.TYPE_BLUETOOTH_A2DP ||
                    it.type == AudioDeviceInfo.TYPE_BLUETOOTH_SCO
            }
        } catch (_: Throwable) {
            false
        }
    }

    private fun buildTrack(want: Int, lowLatency: Boolean): AudioTrack {
        val builder = AudioTrack.Builder()
            .setAudioAttributes(
                AudioAttributes.Builder()
                    .setUsage(AudioAttributes.USAGE_MEDIA)
                    .setContentType(AudioAttributes.CONTENT_TYPE_MUSIC)
                    .build()
            )
            .setAudioFormat(
                AudioFormat.Builder()
                    .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                    .setSampleRate(trackRate)
                    .setChannelMask(
                        if (trackChannels == 1) AudioFormat.CHANNEL_OUT_MONO
                        else AudioFormat.CHANNEL_OUT_STEREO
                    )
                    .build()
            )
            .setTransferMode(AudioTrack.MODE_STREAM)
            .setBufferSizeInBytes(want)

        if (lowLatency) builder.setPerformanceMode(AudioTrack.PERFORMANCE_MODE_LOW_LATENCY)
        return builder.build()
    }

    fun push(packet: ByteArray?, trim: Int = 0) {
        val player = track ?: return
        if (released) return

        // A decoder that has already thrown is not going to recover: every
        // further queueInputBuffer throws again at 50 Hz. Keep the track clock
        // running with silence and let the probe above take the raw tier.
        if (firstError.isNotEmpty()) {
            try { player.write(silence, 0, silence.size) } catch (_: Throwable) {}
            level *= 0.85f
            return
        }

        try {
            if (packet == null) {
                player.write(silence, 0, silence.size)
                level *= 0.85f
                return
            }

            if (!decoding) {
                // A short or oversized frame would desync the track clock, so
                // anything that is not exactly one frame becomes silence.
                if (packet.size == frameBytes) {
                    // `trim` is the queue-drain nudge: a few bytes off the tail,
                    // never enough to be heard as anything but a hair of pitch.
                    val n = (packet.size - trim.coerceIn(0, 32)).coerceAtLeast(0)
                    player.write(packet, 0, n)
                    level = rms(packet)
                } else {
                    player.write(silence, 0, silence.size)
                }
                return
            }

            trimNext = trim

            val decoder = codec ?: return
            val inIndex = decoder.dequeueInputBuffer(2_000)
            if (inIndex >= 0) {
                val buffer = decoder.getInputBuffer(inIndex) ?: return
                buffer.clear()
                if (packet.size > buffer.capacity()) return
                buffer.put(packet)
                decoder.queueInputBuffer(inIndex, 0, packet.size, presentationUs, 0)
                presentationUs += FRAME_MS * 1000L
                fed++
            }
            drain(decoder)
        } catch (t: Throwable) {
            // Track or decoder died mid-stream. Dropping the frame is correct:
            // the service reconnects and rebuilds both.
            if (firstError.isEmpty()) {
                firstError = t.javaClass.simpleName + ": " + (t.message ?: "no message")
            }
        }
    }

    private fun drain(decoder: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        while (true) {
            val outIndex = decoder.dequeueOutputBuffer(info, 0)
            if (outIndex == MediaCodec.INFO_TRY_AGAIN_LATER) return
            if (outIndex == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED) {
                adoptOutputFormat(decoder)
                continue
            }
            if (outIndex < 0) continue

            val buffer = decoder.getOutputBuffer(outIndex)
            val player = track
            if (buffer != null && info.size > 0 && player != null) {
                buffer.position(info.offset)
                buffer.limit(info.offset + info.size)
                val pcm = ByteArray(info.size)
                buffer.get(pcm)
                val drop = trimNext.coerceIn(0, 32)
                trimNext = 0
                player.write(pcm, 0, (pcm.size - drop).coerceAtLeast(0))
                val l = rms(pcm)
                level = l
                if (l > peak) peak = l
                produced += pcm.size
            }
            decoder.releaseOutputBuffer(outIndex, false)
        }
    }

    /**
     * The decoder may report a different rate or channel count than requested.
     * Writing mismatched PCM into the track is silence or garbage, so rebuild.
     */
    private fun adoptOutputFormat(decoder: MediaCodec) {
        val format = decoder.outputFormat
        val newRate = try {
            format.getInteger(MediaFormat.KEY_SAMPLE_RATE)
        } catch (_: Throwable) {
            trackRate
        }
        val newChannels = try {
            format.getInteger(MediaFormat.KEY_CHANNEL_COUNT)
        } catch (_: Throwable) {
            trackChannels
        }
        if (newRate == trackRate && newChannels == trackChannels) return
        if (newRate <= 0 || newChannels <= 0) return

        trackRate = newRate
        trackChannels = newChannels
        frameSamples = trackRate * FRAME_MS / 1000
        frameBytes = frameSamples * trackChannels * 2
        silence = ByteArray(frameBytes)

        val old = track
        openTrack()
        try {
            old?.pause()
            old?.flush()
            old?.release()
        } catch (_: Throwable) {
        }
    }

    /**
     * Decoder is running but the result is silence. Two shapes were seen on a
     * real device: no PCM at all, and PCM that is all zeros while the track is
     * happily playing. Both sound like "Opus has no sound".
     */
    /**
     * True when the decode path is not producing audio.
     *
     * The original test was `fed > 60 && (produced == 0 || peak < 0.01)`, which
     * assumed the decoder keeps accepting input. A decoder that dies mid-stream
     * (MediaCodec reports err 0xe on this class of device) stops accepting input
     * after the first frame, so `fed` never reaches 60 and the check returned
     * false forever: silent playback, no fallback, every frame dropped.
     */
    fun stalled(): Boolean =
        firstError.isNotEmpty() ||
            (decoding && fed > 60 && (produced == 0L || peak < 0.01f))

    fun stop() {
        released = true
        try {
            codec?.stop()
        } catch (_: Exception) {
        }
        try {
            codec?.release()
        } catch (_: Exception) {
        }
        codec = null

        try {
            track?.pause()
            track?.flush()
            track?.release()
        } catch (_: Exception) {
        }
        track = null
        level = 0f
    }

    private fun rms(pcm: ByteArray): Float {
        var sum = 0.0
        var i = 0
        while (i + 1 < pcm.size) {
            val s = ((pcm[i + 1].toInt() shl 8) or (pcm[i].toInt() and 0xFF)).toShort()
            val f = s / 32768.0
            sum += f * f
            i += 2
        }
        val samples = (pcm.size / 2).coerceAtLeast(1)
        return (Math.sqrt(sum / samples) * 3.0).toFloat().coerceIn(0f, 1f)
    }

    /** 19-byte OpusHead: pre-skip 312, 48 kHz, mapping family 0. */
    private fun opusHead(): ByteArray {
        val b = ByteArray(19)
        "OpusHead".toByteArray(Charsets.US_ASCII).copyInto(b, 0)
        b[8] = 1
        b[9] = channels.toByte()
        b[10] = 0x38
        b[11] = 0x01
        b[12] = (rate and 0xFF).toByte()
        b[13] = ((rate ushr 8) and 0xFF).toByte()
        b[14] = ((rate ushr 16) and 0xFF).toByte()
        b[15] = ((rate ushr 24) and 0xFF).toByte()
        return b
    }

    companion object {
        /** Track buffer depth in 20 ms frames. Latency/stability knob. */
        const val TRACK_FRAMES = 8

        /**
         * Frames the track is allowed to hold once running. Two frames is 40 ms
         * of queue; anything deeper is pure delay on a link that already adds
         * a couple of hundred milliseconds of its own.
         */
        const val SHALLOW_FRAMES = 2

        /**
         * Probe before trusting MediaCodec. A device without an Opus decoder
         * throws IOException out of createDecoderByType, on the caller's thread,
         * and takes the process with it.
         */
        fun hasOpusDecoder(): Boolean = try {
            MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos.any { info ->
                !info.isEncoder && info.supportedTypes.any {
                    it.equals(MediaFormat.MIMETYPE_AUDIO_OPUS, ignoreCase = true)
                }
            }
        } catch (_: Throwable) {
            false
        }
    }
}
