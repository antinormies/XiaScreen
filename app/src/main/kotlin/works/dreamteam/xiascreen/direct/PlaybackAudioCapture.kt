package works.dreamteam.xiascreen.direct

import android.content.Context
import android.media.AudioAttributes
import android.media.AudioFormat
import android.media.AudioPlaybackCaptureConfiguration
import android.media.AudioRecord
import android.media.MediaCodec
import android.media.MediaFormat
import android.media.projection.MediaProjection
import java.nio.ByteBuffer
import java.nio.ByteOrder
import java.util.concurrent.atomic.AtomicBoolean

// Captures eligible Android 10+ app/game playback audio via AudioPlaybackCapture and encodes
// directly to 48 kHz stereo Opus. Never falls back to microphone audio.
internal class PlaybackAudioCapture(
    private val context: Context,
    private val projection: MediaProjection,
    private val onAudioConfig: (codecFourCc: Int, opusHead: ByteArray) -> Unit,
    private val onAudioPacket: (ptsUs: Long, payload: ByteArray) -> Unit,
) {
    private val stopped = AtomicBoolean(false)
    private var audioRecord: AudioRecord? = null
    private var encoder: MediaCodec? = null
    private var captureThread: Thread? = null
    private var drainThread: Thread? = null

    fun start(): Boolean {
        // Dynamically check permission at invocation time; video-only if denied.
        if (!DirectPermissions.hasAudioPermission(context)) {
            onAudioConfig(CODEC_FOURCC_DISABLED, ByteArray(0))
            return false
        }

        return try {
            val captureConfig = AudioPlaybackCaptureConfiguration.Builder(projection)
                .addMatchingUsage(AudioAttributes.USAGE_MEDIA)
                .addMatchingUsage(AudioAttributes.USAGE_GAME)
                .addMatchingUsage(AudioAttributes.USAGE_UNKNOWN)
                .build()

            val audioFormat = AudioFormat.Builder()
                .setEncoding(AudioFormat.ENCODING_PCM_16BIT)
                .setSampleRate(SAMPLE_RATE)
                .setChannelMask(AudioFormat.CHANNEL_IN_STEREO)
                .build()

            val minBuf = AudioRecord.getMinBufferSize(
                SAMPLE_RATE,
                AudioFormat.CHANNEL_IN_STEREO,
                AudioFormat.ENCODING_PCM_16BIT,
            ).coerceAtLeast(FRAME_BYTES * 4)

            val recorder = AudioRecord.Builder()
                .setAudioPlaybackCaptureConfig(captureConfig)
                .setAudioFormat(audioFormat)
                .setBufferSizeInBytes(minBuf)
                .build()

            if (recorder.state != AudioRecord.STATE_INITIALIZED) {
                recorder.release()
                onAudioConfig(CODEC_FOURCC_DISABLED, ByteArray(0))
                return false
            }

            val enc = MediaCodec.createEncoderByType(MediaFormat.MIMETYPE_AUDIO_OPUS)
            val encFormat = MediaFormat.createAudioFormat(MediaFormat.MIMETYPE_AUDIO_OPUS, SAMPLE_RATE, CHANNELS).apply {
                setInteger(MediaFormat.KEY_BIT_RATE, BITRATE_BPS)
                setInteger(MediaFormat.KEY_MAX_INPUT_SIZE, FRAME_BYTES * 2)
            }
            enc.configure(encFormat, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            enc.start()
            recorder.startRecording()

            audioRecord = recorder
            encoder = enc

            onAudioConfig(CODEC_FOURCC_OPUS, buildStandardOpusHead(CHANNELS, SAMPLE_RATE))

            captureThread = Thread({ feedPcmLoop(recorder, enc) }, "XiaScreen-AudioIn").apply {
                isDaemon = true
                start()
            }
            drainThread = Thread({ drainOpusLoop(enc) }, "XiaScreen-AudioOut").apply {
                isDaemon = true
                start()
            }
            true
        } catch (_: SecurityException) {
            stop()
            onAudioConfig(CODEC_FOURCC_DISABLED, ByteArray(0))
            false
        } catch (_: Exception) {
            stop()
            onAudioConfig(CODEC_FOURCC_DISABLED, ByteArray(0))
            false
        }
    }

    fun stop() {
        if (!stopped.compareAndSet(false, true)) return
        runCatching { audioRecord?.stop() }
        runCatching { captureThread?.join(400) }
        runCatching { drainThread?.join(400) }
        runCatching { audioRecord?.release() }
        runCatching { encoder?.stop() }
        runCatching { encoder?.release() }
        audioRecord = null
        encoder = null
    }

    private fun feedPcmLoop(recorder: AudioRecord, enc: MediaCodec) {
        val pcm = ByteArray(FRAME_BYTES)
        var totalSamples = 0L
        while (!stopped.get()) {
            val read = runCatching { recorder.read(pcm, 0, pcm.size) }.getOrDefault(-1)
            if (read <= 0) continue
            val inputIdx = runCatching { enc.dequeueInputBuffer(20_000L) }.getOrDefault(-1)
            if (inputIdx < 0) continue
            val inputBuf = enc.getInputBuffer(inputIdx) ?: continue
            inputBuf.clear()
            val toCopy = minOf(read, inputBuf.remaining())
            inputBuf.put(pcm, 0, toCopy)
            val ptsUs = totalSamples * 1_000_000L / SAMPLE_RATE
            totalSamples += toCopy / (CHANNELS * 2)
            runCatching { enc.queueInputBuffer(inputIdx, 0, toCopy, ptsUs, 0) }
        }
    }

    private fun drainOpusLoop(enc: MediaCodec) {
        val info = MediaCodec.BufferInfo()
        while (!stopped.get()) {
            val idx = runCatching { enc.dequeueOutputBuffer(info, 25_000L) }.getOrDefault(-1)
            if (idx < 0) continue
            val buf = enc.getOutputBuffer(idx)
            if (buf != null && info.size > 0) {
                buf.position(info.offset)
                buf.limit(info.offset + info.size)
                val data = ByteArray(info.size)
                buf.get(data)
                val isConfig = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0
                if (isConfig) {
                    val cleanHead = extractOpusHead(data)
                    if (cleanHead != null) {
                        onAudioConfig(CODEC_FOURCC_OPUS, cleanHead)
                    }
                } else {
                    onAudioPacket(info.presentationTimeUs.coerceAtLeast(0L), data)
                }
            }
            runCatching { enc.releaseOutputBuffer(idx, false) }
        }
    }

    companion object {
        private const val SAMPLE_RATE = 48_000
        private const val CHANNELS = 2
        private const val BITRATE_BPS = 128_000
        private const val FRAME_BYTES = 960 * CHANNELS * 2 // 20 ms @ 48 kHz stereo PCM16

        // RFC 7845 19-byte OpusHead matching PC FFmpeg and WebCodecs Opus decoders.
        internal fun buildStandardOpusHead(channels: Int = CHANNELS, sampleRate: Int = SAMPLE_RATE): ByteArray {
            val buf = ByteBuffer.allocate(19).order(ByteOrder.LITTLE_ENDIAN)
            buf.put("OpusHead".toByteArray(Charsets.US_ASCII))
            buf.put(1.toByte()) // version
            buf.put(channels.toByte())
            buf.putShort(312.toShort()) // standard pre-skip
            buf.putInt(sampleRate)
            buf.putShort(0.toShort()) // output gain
            buf.put(0.toByte()) // channel mapping family 0
            return buf.array()
        }

        // Extracts raw 19-byte OpusHead even if Android MediaCodec wrapped it in AOPUSHDR.
        internal fun extractOpusHead(csd: ByteArray): ByteArray? {
            val magic = "OpusHead".toByteArray(Charsets.US_ASCII)
            for (i in 0..csd.size - 19) {
                var match = true
                for (j in magic.indices) {
                    if (csd[i + j] != magic[j]) {
                        match = false
                        break
                    }
                }
                if (match) return csd.copyOfRange(i, i + 19)
            }
            return null
        }
    }
}
