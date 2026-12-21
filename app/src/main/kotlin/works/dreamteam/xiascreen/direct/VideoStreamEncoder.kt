package works.dreamteam.xiascreen.direct

import android.media.MediaCodec
import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import android.os.Build
import android.os.Bundle
import android.view.Surface
import java.util.concurrent.atomic.AtomicBoolean

internal data class VideoEncoderConfig(
    val mimeType: String,
    val codecFourCc: Int,
    val width: Int,
    val height: Int,
    val fps: Int,
    val bitrateBps: Int,
)

internal data class SurfaceEncoderCandidate(
    val name: String,
    val isSoftwareOnly: Boolean,
    val alignment: Int,
    val supportsSizeAndRate: (width: Int, height: Int, fps: Double) -> Boolean,
)

internal class VideoStreamEncoder(
    val config: VideoEncoderConfig,
    private val onConfigPacket: (width: Int, height: Int, csd: ByteArray) -> Unit,
    private val onEncodedFrame: (ptsUs: Long, isKeyframe: Boolean, data: ByteArray) -> Unit,
    private val onError: (String) -> Unit,
) {
    private val stopped = AtomicBoolean(false)
    private val codec: MediaCodec
    val inputSurface: Surface
    val alignedWidth: Int
    val alignedHeight: Int
    private var drainThread: Thread? = null

    init {
        val effectiveFps = config.fps.coerceAtLeast(1)
        val (selectedName, alignment) = findSurfaceEncoder(
            mime = config.mimeType,
            width = config.width,
            height = config.height,
            fps = effectiveFps,
        )
        alignedWidth = alignDimension(config.width, alignment)
        alignedHeight = alignDimension(config.height, alignment)

        val createdCodec = if (selectedName != null) {
            MediaCodec.createByCodecName(selectedName)
        } else {
            MediaCodec.createEncoderByType(config.mimeType)
        }

        try {
            val format = MediaFormat.createVideoFormat(config.mimeType, alignedWidth, alignedHeight).apply {
                setInteger(MediaFormat.KEY_COLOR_FORMAT, MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface)
                setInteger(MediaFormat.KEY_BIT_RATE, config.bitrateBps)
                setInteger(MediaFormat.KEY_FRAME_RATE, effectiveFps)
                // Enforce actual Surface input frame-rate cap (API 29+) so 90/120 Hz screens respect the chosen FPS cap.
                setFloat(MediaFormat.KEY_MAX_FPS_TO_ENCODER, effectiveFps.toFloat())
                setInteger(MediaFormat.KEY_I_FRAME_INTERVAL, 2)
                setInteger(MediaFormat.KEY_MAX_B_FRAMES, 0)
                // Repeat only after idle gap without exceeding the target cap or spamming duplicates.
                setLong(MediaFormat.KEY_REPEAT_PREVIOUS_FRAME_AFTER, computeRepeatFrameAfterUs(effectiveFps))
                if (Build.VERSION.SDK_INT >= 30) {
                    setInteger(MediaFormat.KEY_LOW_LATENCY, 1)
                }
            }
            createdCodec.configure(format, null, null, MediaCodec.CONFIGURE_FLAG_ENCODE)
            inputSurface = createdCodec.createInputSurface()
            codec = createdCodec
        } catch (e: Exception) {
            runCatching { createdCodec.release() }
            throw e
        }
    }

    fun start() {
        codec.start()
        drainThread = Thread({ drainLoop() }, "XiaScreen-VideoEnc").apply {
            isDaemon = true
            start()
        }
    }

    fun requestKeyFrame() {
        if (stopped.get()) return
        runCatching {
            val params = Bundle().apply {
                putInt(MediaCodec.PARAMETER_KEY_REQUEST_SYNC_FRAME, 0)
            }
            codec.setParameters(params)
        }
    }

    fun stop() {
        if (!stopped.compareAndSet(false, true)) return
        runCatching { codec.signalEndOfInputStream() }
        runCatching { drainThread?.join(500) }
        runCatching { codec.stop() }
        runCatching { codec.release() }
        runCatching { inputSurface.release() }
    }

    private fun drainLoop() {
        val info = MediaCodec.BufferInfo()
        var lastCsd: ByteArray? = null
        try {
            while (!stopped.get()) {
                val index = codec.dequeueOutputBuffer(info, 25_000L)
                when {
                    index == MediaCodec.INFO_TRY_AGAIN_LATER -> continue
                    index == MediaCodec.INFO_OUTPUT_FORMAT_CHANGED -> {
                        val fmt = codec.outputFormat
                        val csd = extractVideoCsd(fmt)
                        if (csd.isNotEmpty() && (lastCsd == null || !lastCsd.contentEquals(csd))) {
                            lastCsd = csd
                            onConfigPacket(alignedWidth, alignedHeight, csd)
                        }
                    }
                    index >= 0 -> {
                        val buffer = codec.getOutputBuffer(index)
                        if (buffer != null && info.size > 0) {
                            buffer.position(info.offset)
                            buffer.limit(info.offset + info.size)
                            val data = ByteArray(info.size)
                            buffer.get(data)
                            val isConfig = (info.flags and MediaCodec.BUFFER_FLAG_CODEC_CONFIG) != 0
                            val isKey = (info.flags and MediaCodec.BUFFER_FLAG_KEY_FRAME) != 0
                            if (isConfig) {
                                if (lastCsd == null || !lastCsd.contentEquals(data)) {
                                    lastCsd = data
                                    onConfigPacket(alignedWidth, alignedHeight, data)
                                }
                            } else {
                                onEncodedFrame(info.presentationTimeUs.coerceAtLeast(0L), isKey, data)
                            }
                        }
                        codec.releaseOutputBuffer(index, false)
                        if ((info.flags and MediaCodec.BUFFER_FLAG_END_OF_STREAM) != 0) break
                    }
                }
            }
        } catch (e: Exception) {
            if (!stopped.get()) {
                onError(e.message ?: "Hardware video encoder failed")
            }
        }
    }

    companion object {
        fun recommendedBitrateBps(shortEdge: Int, fps: Int, route: DirectRoute): Int {
            val usb = route != DirectRoute.WIFI
            val base = when {
                shortEdge >= 2160 -> if (usb) 24_000_000 else 12_000_000
                shortEdge >= 1440 -> if (usb) 16_000_000 else 10_000_000
                shortEdge >= 1080 -> if (usb) 12_000_000 else 8_000_000
                shortEdge >= 720 -> if (usb) 8_000_000 else 4_500_000
                shortEdge >= 480 -> if (usb) 4_000_000 else 2_500_000
                else -> if (usb) 2_500_000 else 1_500_000
            }
            return if (fps <= 30) (base * 7 / 10).coerceAtLeast(1_000_000) else base
        }

        internal fun computeRepeatFrameAfterUs(fps: Int): Long {
            val safeFps = fps.coerceAtLeast(1)
            // Never repeat faster than the configured FPS cap, and keep static refresh gentle (~5 Hz max).
            return maxOf(200_000L, 1_000_000L / safeFps)
        }

        internal fun alignDimension(value: Int, alignment: Int): Int {
            val align = maxOf(alignment, 2)
            val rounded = (value / align) * align
            return maxOf(rounded, align * 8)
        }

        internal fun selectSurfaceEncoderCandidate(
            candidates: List<SurfaceEncoderCandidate>,
            width: Int,
            height: Int,
            fps: Int,
        ): Pair<String?, Int> {
            if (candidates.isEmpty()) return null to 16
            val rate = fps.coerceAtLeast(1).toDouble()
            // Hardware first, then software; pick first encoder whose VideoCapabilities support exact aligned size & FPS.
            val ordered = candidates.sortedBy { if (it.isSoftwareOnly) 1 else 0 }
            val matched = ordered.firstOrNull { candidate ->
                val aw = alignDimension(width, candidate.alignment)
                val ah = alignDimension(height, candidate.alignment)
                runCatching { candidate.supportsSizeAndRate(aw, ah, rate) }.getOrDefault(false)
            } ?: ordered.first()
            return matched.name to maxOf(matched.alignment, 2)
        }

        private fun findSurfaceEncoder(mime: String, width: Int, height: Int, fps: Int): Pair<String?, Int> {
            val list = runCatching { MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos }.getOrNull()
                ?: return null to 16
            val candidates = list.mapNotNull { info ->
                if (!info.isEncoder || mime !in info.supportedTypes) return@mapNotNull null
                val caps = runCatching { info.getCapabilitiesForType(mime) }.getOrNull() ?: return@mapNotNull null
                if (MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface !in caps.colorFormats) {
                    return@mapNotNull null
                }
                val vc = caps.videoCapabilities
                val align = if (vc != null) maxOf(vc.widthAlignment, vc.heightAlignment, 2) else 16
                SurfaceEncoderCandidate(
                    name = info.name,
                    isSoftwareOnly = info.isSoftwareOnly,
                    alignment = align,
                    supportsSizeAndRate = { w, h, r -> vc?.areSizeAndRateSupported(w, h, r) ?: false },
                )
            }
            return selectSurfaceEncoderCandidate(candidates, width, height, fps)
        }

        private fun extractVideoCsd(format: MediaFormat): ByteArray {
            val parts = listOfNotNull(
                format.getByteBuffer("csd-0"),
                format.getByteBuffer("csd-1"),
                format.getByteBuffer("csd-2"),
            )
            if (parts.isEmpty()) return ByteArray(0)
            val total = parts.sumOf { it.remaining() }
            val out = ByteArray(total)
            var pos = 0
            for (buf in parts) {
                val dup = buf.duplicate()
                val len = dup.remaining()
                dup.get(out, pos, len)
                pos += len
            }
            return out
        }
    }
}
