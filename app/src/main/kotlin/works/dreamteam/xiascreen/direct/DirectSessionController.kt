package works.dreamteam.xiascreen.direct

import android.content.Context
import android.content.Intent
import android.hardware.display.DisplayManager
import android.os.Build
import android.view.Display
import android.view.WindowManager
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import works.dreamteam.xiascreen.ConnectionIssue
import works.dreamteam.xiascreen.ConnectionState
import works.dreamteam.xiascreen.ControlChange
import works.dreamteam.xiascreen.PhoneEncoder
import works.dreamteam.xiascreen.SetupTransport
import works.dreamteam.xiascreen.StreamControls
import works.dreamteam.xiascreen.StreamMetrics
import works.dreamteam.xiascreen.StreamSelection
import works.dreamteam.xiascreen.VideoQuality
import works.dreamteam.xiascreen.WifiLink

internal data class DirectSessionSnapshot(
    val active: Boolean = false,
    val state: ConnectionState = ConnectionState.IDLE,
    val route: DirectRoute? = null,
    val peer: PairedPc? = null,
    val sessionId: String? = null,
    val issue: ConnectionIssue? = null,
    val statusDetail: String? = null,
    val metrics: StreamMetrics? = null,
    val controls: StreamControls? = null,
    val updating: Boolean = false,
    val updateFailed: Boolean = false,
    val includeAudio: Boolean = true,
) {
    val transport: SetupTransport?
        get() = when (route) {
            DirectRoute.WIFI -> SetupTransport.WIFI
            DirectRoute.USB_AOA, DirectRoute.USB_NET -> SetupTransport.USB
            null -> null
        }
}

// Process-scoped coordinator bridging MainActivity/ViewModel with ScreenShareService.
internal object DirectSessionBridge {
    private val mutableState = MutableStateFlow(DirectSessionSnapshot())
    val state: StateFlow<DirectSessionSnapshot> = mutableState.asStateFlow()

    @Volatile
    private var pendingStart: PendingStartRequest? = null

    @Volatile
    private var onQualityChangeHandler: ((StreamSelection) -> Boolean)? = null

    @Volatile
    private var onRetryRouteHandler: ((DirectRoute, PairedPc) -> Boolean)? = null

    internal data class PendingStartRequest(
        val attemptId: Long,
        val resultCode: Int,
        val resultData: Intent,
        val peer: PairedPc,
        val route: DirectRoute,
        val deviceId: String,
        val includeAudio: Boolean,
    )

    private var nextAttemptId = 1L

    @Synchronized
    fun enqueueStart(
        resultCode: Int,
        resultData: Intent,
        peer: PairedPc,
        route: DirectRoute,
        deviceId: String,
        includeAudio: Boolean,
    ): Long {
        val id = nextAttemptId++
        pendingStart = PendingStartRequest(id, resultCode, resultData, peer, route, deviceId, includeAudio)
        return id
    }

    @Synchronized
    fun consumePendingStart(expectedAttemptId: Long): PendingStartRequest? {
        val req = pendingStart ?: return null
        if (req.attemptId != expectedAttemptId) return null
        pendingStart = null
        return req
    }

    fun registerHandlers(
        onQualityChange: (StreamSelection) -> Boolean,
        onRetryRoute: (DirectRoute, PairedPc) -> Boolean,
    ) {
        onQualityChangeHandler = onQualityChange
        onRetryRouteHandler = onRetryRoute
    }

    fun clearHandlers() {
        onQualityChangeHandler = null
        onRetryRouteHandler = null
    }

    fun requestQualityChange(selection: StreamSelection): Boolean =
        onQualityChangeHandler?.invoke(selection) ?: false

    fun requestRouteRetry(route: DirectRoute, peer: PairedPc): Boolean =
        onRetryRouteHandler?.invoke(route, peer) ?: false

    fun publish(snapshot: DirectSessionSnapshot) {
        mutableState.value = snapshot
    }

    fun resetToIdle(detail: String? = null) {
        mutableState.value = DirectSessionSnapshot(
            active = false,
            state = ConnectionState.IDLE,
            statusDetail = detail,
        )
    }

    // Pure, deterministic Auto-target resolver honoring display geometry, live Wi-Fi caps,
    // PC ceilings, AND the phone's real hardware encoder support predicate.
    internal fun computeAutoTarget(
        sourceWidth: Int,
        sourceHeight: Int,
        isWifi: Boolean,
        wifi: WifiLink?,
        maxSizeCeiling: Int,
        maxFpsCeiling: Int,
        supports: (width: Int, height: Int, fps: Int) -> Boolean,
    ): Pair<Int, Int> {
        val minEdge = minOf(sourceWidth, sourceHeight).coerceAtLeast(1)
        val majorEdge = maxOf(sourceWidth, sourceHeight).coerceAtLeast(1)
        val effectiveWifi = if (isWifi) (wifi ?: WifiLink()) else null
        val edgeLimit = if (isWifi) {
            minOf(minEdge, (effectiveWifi?.maxEdge ?: 480).coerceAtMost(1080))
        } else {
            minOf(minEdge, 1080)
        }

        // Ordered from preferred smooth consumer targets downward.
        val preferredPairs = listOf(
            1080 to 60,
            720 to 60,
            1080 to 30,
            720 to 30,
            480 to 30,
            360 to 30,
            360 to 24,
        )

        fun dimensionsForShortEdge(shortTarget: Int): Triple<Int, Int, Int> {
            val clampedShort = minOf(shortTarget, minEdge)
            val rawMajor = (majorEdge * clampedShort + minEdge - 1) / minEdge
            val limit = minOf(majorEdge, rawMajor).let { m ->
                if (maxSizeCeiling > 0) minOf(m, maxSizeCeiling) else m
            }.coerceAtLeast(1)
            val actualShort = (minEdge * limit / majorEdge).coerceAtLeast(1)
            val w = if (sourceWidth < sourceHeight) actualShort else limit
            val h = if (sourceWidth < sourceHeight) limit else actualShort
            return Triple(limit, w, h)
        }

        for ((edgeCandidate, fpsCandidate) in preferredPairs) {
            if (edgeCandidate > edgeLimit) continue
            val (limitMajor, w, h) = dimensionsForShortEdge(edgeCandidate)
            val actualShort = minOf(w, h)
            if (isWifi && actualShort > 1440) continue
            val allowedFps = buildList {
                if (maxFpsCeiling > 0) add(maxFpsCeiling)
                if (effectiveWifi != null) add(effectiveWifi.maxFps(actualShort))
            }.minOrNull() ?: 60
            if (fpsCandidate > allowedFps) continue
            if (supports(w, h, fpsCandidate)) {
                return limitMajor to fpsCandidate
            }
        }

        // Conservative fallback if display is smaller than 360p or codec reported no matches.
        val fallbackEdge = minOf(minEdge, edgeLimit, 480)
        val (fallbackMajor, fw, fh) = dimensionsForShortEdge(fallbackEdge)
        val fallbackFpsLimit = buildList {
            add(30)
            if (maxFpsCeiling > 0) add(maxFpsCeiling)
            if (effectiveWifi != null) add(effectiveWifi.maxFps(minOf(fw, fh)))
        }.minOrNull()?.coerceAtLeast(1) ?: 24
        val fallbackFps = if (supports(fw, fh, fallbackFpsLimit)) fallbackFpsLimit else minOf(fallbackFpsLimit, 24)
        return fallbackMajor to fallbackFps
    }

    internal fun buildControlsForDisplay(
        context: Context,
        encoder: PhoneEncoder,
        route: DirectRoute,
        videoCodec: String,
        sourceWidth: Int,
        sourceHeight: Int,
        selected: StreamSelection,
        wifi: WifiLink?,
        maxSizeCeiling: Int,
        maxFpsCeiling: Int,
        change: ControlChange,
    ): StreamControls {
        val isWifi = route == DirectRoute.WIFI
        val minEdge = minOf(sourceWidth, sourceHeight)
        val majorEdge = maxOf(sourceWidth, sourceHeight)
        val effectiveWifi = if (isWifi) (wifi ?: WifiLink()) else null
        val (autoSize, autoFps) = computeAutoTarget(
            sourceWidth = sourceWidth,
            sourceHeight = sourceHeight,
            isWifi = isWifi,
            wifi = effectiveWifi,
            maxSizeCeiling = maxSizeCeiling,
            maxFpsCeiling = maxFpsCeiling,
            supports = { w, h, fps -> encoder.supportsExact(videoCodec, w, h, fps) },
        )

        val allQualities = VideoQuality.entries.filter { q ->
            if (q == VideoQuality.AUTO) return@filter true
            val effectiveShort = if (q == VideoQuality.NATIVE) minEdge else q.shortEdge
            if (effectiveShort > minEdge) return@filter false
            if (isWifi && effectiveShort > 1440) return@filter false
            if (maxSizeCeiling > 0) {
                val targetMajor = if (q == VideoQuality.NATIVE) majorEdge
                else (majorEdge * q.shortEdge + minEdge - 1) / minEdge
                if (targetMajor > maxSizeCeiling) return@filter false
            }
            true
        }

        val displayRates = queryDisplayRefreshRates(context)
        val ceiling = listOfNotNull(displayRates.maxOrNull(), maxFpsCeiling.takeIf { it > 0 }).minOrNull() ?: 60
        val rates = (listOf(24, 30, 60, 90, 120) + displayRates)
            .filter { it in 1..ceiling }
            .distinct()
            .sorted()

        val raw = StreamControls(
            sourceWidth = sourceWidth,
            sourceHeight = sourceHeight,
            autoSize = autoSize,
            autoFps = autoFps,
            selected = selected,
            qualities = allQualities,
            rates = rates,
            change = change,
            wifi = effectiveWifi,
        )
        return encoder.filterExact(raw, videoCodec)
    }

    internal fun queryDisplayMetrics(context: Context): Triple<Int, Int, Int> {
        val wm = context.getSystemService(WindowManager::class.java)
        val dm = context.resources.displayMetrics
        val (w, h) = if (Build.VERSION.SDK_INT >= 30 && wm != null) {
            val bounds = wm.maximumWindowMetrics.bounds
            bounds.width().coerceAtLeast(1) to bounds.height().coerceAtLeast(1)
        } else {
            dm.widthPixels.coerceAtLeast(1) to dm.heightPixels.coerceAtLeast(1)
        }
        return Triple(w, h, dm.densityDpi.coerceAtLeast(160))
    }

    private fun queryDisplayRefreshRates(context: Context): List<Int> {
        val dm = context.getSystemService(DisplayManager::class.java)
        val display = dm?.getDisplay(Display.DEFAULT_DISPLAY) ?: return listOf(60)
        return runCatching {
            display.supportedModes.map { kotlin.math.round(it.refreshRate).toInt() }.filter { it in 1..1000 }
        }.getOrDefault(listOf(60)).ifEmpty { listOf(60) }
    }
}
