package works.dreamteam.xiascreen

import android.media.MediaCodecInfo
import android.media.MediaCodecList
import android.media.MediaFormat
import kotlinx.serialization.json.JsonArray
import kotlinx.serialization.json.JsonObject
import kotlinx.serialization.json.JsonPrimitive
import kotlinx.serialization.json.intOrNull

enum class VideoQuality(val wire: String, val shortEdge: Int = 0) {
    AUTO("auto"), NATIVE("native"), LOW("360", 360), SD("480", 480),
    HD("720", 720), FHD("1080", 1080),
    QHD("1440", 1440), UHD("2160", 2160),
}

data class StreamSelection(val quality: VideoQuality = VideoQuality.AUTO, val fps: Int = 0)

enum class ControlChange { READY, APPLYING, RESTORED }

data class StreamControls(
    val sourceWidth: Int,
    val sourceHeight: Int,
    val autoSize: Int,
    val autoFps: Int,
    val selected: StreamSelection,
    val qualities: List<VideoQuality>,
    val rates: List<Int>,
    val change: ControlChange,
    val wifi: WifiLink? = null,
    val alternatives: List<StreamSelection> = emptyList(),
) {
    fun target(quality: VideoQuality): Pair<Int, Int> {
        val major = maxOf(sourceWidth, sourceHeight)
        val minor = minOf(sourceWidth, sourceHeight)
        val limit = when (quality) {
            VideoQuality.AUTO -> autoSize.takeIf { it in 1 until major } ?: major
            VideoQuality.NATIVE -> major
            else -> (major * quality.shortEdge + minor - 1) / minor
        }
        val short = minor * limit / major
        return if (sourceWidth < sourceHeight) short to limit else limit to short
    }

    fun withinLink(selection: StreamSelection): Boolean {
        val link = wifi ?: return true
        val (w, h) = target(selection.quality)
        val shortEdge = minOf(w, h)
        // 4K is strictly USB-only; Native/Auto on a 4K display cannot bypass this over Wi-Fi.
        if (shortEdge > 1440) return false
        val rate = selection.fps.takeIf { it > 0 } ?: autoFps.takeIf { it > 0 } ?: Int.MAX_VALUE
        return rate <= link.maxFps(shortEdge)
    }

    fun allows(selection: StreamSelection): Boolean =
        withinLink(selection) && (selection in alternatives ||
            (selection.quality in qualities && (selection.fps == 0 || selection.fps in rates) &&
                (selection.quality == selected.quality || selection.fps == selected.fps)))

    fun allowsWithFreshLink(selection: StreamSelection, freshWifi: WifiLink?): Boolean {
        if (!allows(selection)) return false
        return if (wifi != null) copy(wifi = freshWifi ?: WifiLink()).withinLink(selection) else true
    }

    // Re-gates already encoder-filtered choices immediately when live Wi-Fi telemetry changes.
    fun withUpdatedWifi(link: WifiLink): StreamControls {
        if (wifi == null) return this
        val updated = copy(wifi = link)
        return updated.copy(
            qualities = qualities.filter { updated.withinLink(selected.copy(quality = it)) },
            rates = rates.filter { updated.withinLink(selected.copy(fps = it)) },
            alternatives = alternatives.filter { updated.withinLink(it) },
        )
    }

    internal fun supportedBy(
        supports: (width: Int, height: Int, fps: Int) -> Boolean,
    ): StreamControls {
        val (width, height) = target(selected.quality)
        // Offer complete pairs too, so a link downgrade cannot strand either picker (even from custom FPS).
        val standardPairs = listOf(
            StreamSelection(VideoQuality.LOW, 24),
            StreamSelection(VideoQuality.LOW, 30),
            StreamSelection(VideoQuality.SD, 30),
            StreamSelection(VideoQuality.HD, 30),
            StreamSelection(VideoQuality.HD, 60),
            StreamSelection(VideoQuality.FHD, 30),
            StreamSelection(VideoQuality.FHD, 60),
            StreamSelection(VideoQuality.QHD, 60),
        )
        val safe = if (wifi == null) {
            emptyList()
        } else {
            val matchedStandard = standardPairs.filter { choice ->
                val (w, h) = target(choice.quality)
                choice.quality in qualities && choice.fps in rates && withinLink(choice) && supports(w, h, choice.fps)
            }
            if (matchedStandard.isNotEmpty()) {
                matchedStandard
            } else {
                // Fallback for non-standard/custom display refresh rates so Wi-Fi users are never trapped.
                val dynamic = mutableListOf<StreamSelection>()
                for (q in qualities) {
                    if (q == VideoQuality.AUTO || q == VideoQuality.NATIVE) continue
                    val (w, h) = target(q)
                    val bestRate = rates.filter { r ->
                        withinLink(StreamSelection(q, r)) && supports(w, h, r)
                    }.maxOrNull()
                    if (bestRate != null) {
                        dynamic.add(StreamSelection(q, bestRate))
                    }
                }
                dynamic
            }
        }
        val effectiveSelectedFps = selected.fps.takeIf { it > 0 } ?: autoFps
        return copy(
            qualities = qualities.filter { quality ->
                val (w, h) = target(quality)
                withinLink(selected.copy(quality = quality)) &&
                    (quality == selected.quality || supports(w, h, effectiveSelectedFps))
            },
            rates = rates.filter {
                withinLink(selected.copy(fps = it)) && (it == selected.fps || supports(width, height, it))
            },
            alternatives = safe,
        )
    }
}

// Queries available surface encoders (hardware-first, software fallback) once per codec.
internal class PhoneEncoder {
    private val cache = mutableMapOf<String, List<MediaCodecInfo.VideoCapabilities>>()

    @Synchronized
    private fun capabilitiesFor(codec: String?): List<MediaCodecInfo.VideoCapabilities> {
        val mime = when (codec) {
            "h264" -> MediaFormat.MIMETYPE_VIDEO_AVC
            "h265" -> MediaFormat.MIMETYPE_VIDEO_HEVC
            else -> return emptyList()
        }
        return cache.getOrPut(mime) {
            runCatching {
                MediaCodecList(MediaCodecList.REGULAR_CODECS).codecInfos
                    .filter { it.isEncoder && mime in it.supportedTypes }
                    .sortedBy { if (it.isSoftwareOnly) 1 else 0 }
                    .mapNotNull { info ->
                        val caps = runCatching { info.getCapabilitiesForType(mime) }.getOrNull() ?: return@mapNotNull null
                        if (MediaCodecInfo.CodecCapabilities.COLOR_FormatSurface !in caps.colorFormats) {
                            return@mapNotNull null
                        }
                        caps.videoCapabilities
                    }
            }.getOrDefault(emptyList())
        }
    }

    private fun capsSupports(
        caps: MediaCodecInfo.VideoCapabilities,
        width: Int,
        height: Int,
        fps: Int,
    ): Boolean {
        val alignment = maxOf(caps.widthAlignment, caps.heightAlignment, 2)
        val alignedW = maxOf((width / alignment) * alignment, alignment * 8)
        val alignedH = maxOf((height / alignment) * alignment, alignment * 8)
        return runCatching {
            if (fps <= 0) caps.isSizeSupported(alignedW, alignedH)
            else caps.areSizeAndRateSupported(alignedW, alignedH, fps.toDouble())
        }.getOrDefault(false)
    }

    // Exact orientation match used by Direct MediaCodec Surface encoding on the phone.
    @Synchronized
    fun supportsExact(codec: String?, width: Int, height: Int, fps: Int): Boolean {
        val list = capabilitiesFor(codec)
        if (list.isEmpty()) return false
        return list.any { caps -> capsSupports(caps, width, height, fps) }
    }

    @Synchronized
    fun filterExact(controls: StreamControls, codec: String?): StreamControls =
        controls.supportedBy { w, h, fps -> supportsExact(codec, w, h, fps) }

    // Orientation-tolerant filter used by ADB/scrcpy loopback status controls.
    @Synchronized
    fun filter(controls: StreamControls, codec: String?): StreamControls {
        val list = capabilitiesFor(codec)
        return controls.supportedBy { w, h, fps ->
            list.any { caps -> capsSupports(caps, w, h, fps) || capsSupports(caps, h, w, fps) }
        }
    }
}

internal fun JsonObject.parseControls(transport: SetupTransport?): StreamControls {
    fun quality(value: String) = VideoQuality.entries.first { it.wire == value }
    val width = requiredInt("sourceWidth").also { require(it in 1..32768) }
    val height = requiredInt("sourceHeight").also { require(it in 1..32768) }
    val selected = StreamSelection(quality(requiredString("quality")), requiredInt("fps"))
    val change = when (requiredString("change")) {
        "applying" -> ControlChange.APPLYING
        "restored" -> ControlChange.RESTORED
        "ready" -> ControlChange.READY
        else -> throw IllegalArgumentException("Unknown stream change")
    }
    val minEdge = minOf(width, height)
    val qualities = (get("qualities") as? JsonArray ?: error("Expected quality list")).map {
        require(it is JsonPrimitive && it.isString)
        quality(it.content)
    }.distinct().filter { q ->
        val effectiveShort = if (q == VideoQuality.NATIVE) minEdge else q.shortEdge
        effectiveShort <= minEdge && (transport == SetupTransport.USB || effectiveShort <= 1440)
    }
    val rates = (get("rates") as? JsonArray ?: error("Expected frame rates")).map {
        require(it is JsonPrimitive && !it.isString)
        requireNotNull(it.intOrNull).also { fps -> require(fps in 1..1000) }
    }.distinct().sorted()
    require(VideoQuality.AUTO in qualities && selected.quality in qualities)
    require(selected.fps == 0 || selected.fps in rates)
    return StreamControls(
        width, height, requiredInt("autoSize"), requiredInt("autoFps"),
        selected, qualities, rates, change,
    )
}

internal enum class UpdateResult { ACCEPTED, STALE, UNSUPPORTED, FAILED }

internal fun interface StreamControlSource {
    suspend fun update(sessionId: String, selection: StreamSelection): UpdateResult
}
