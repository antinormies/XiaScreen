package works.dreamteam.xiascreen.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithCache
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.Path
import androidx.compose.ui.graphics.PathEffect
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.annotation.StringRes
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.res.pluralStringResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.role
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import java.text.NumberFormat
import kotlin.math.roundToInt
import works.dreamteam.xiascreen.DisconnectError
import works.dreamteam.xiascreen.FpsSample
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.SetupTransport
import works.dreamteam.xiascreen.StreamControls
import works.dreamteam.xiascreen.StreamMetrics
import works.dreamteam.xiascreen.StreamSelection

@Composable
internal fun StreamScreen(
    transport: SetupTransport?,
    metrics: StreamMetrics?,
    controls: StreamControls?,
    updating: Boolean,
    updateFailed: Boolean,
    onChange: (StreamSelection) -> Unit,
    isDisconnecting: Boolean,
    disconnectError: DisconnectError?,
    diagnosticsFocus: FocusRequester,
    settingsFocus: FocusRequester,
    onDisconnect: () -> Unit,
    onDiagnostics: () -> Unit,
    onSettings: () -> Unit,
    directActive: Boolean = false,
) {
    XiaScreenLayout(
        actions = {
            XiaButton(
                label = stringResource(
                    when {
                        isDisconnecting -> R.string.disconnecting_busy
                        directActive -> R.string.stop_sharing
                        else -> R.string.disconnect
                    },
                ),
                onClick = onDisconnect,
                modifier = Modifier.fillMaxWidth(),
                variant = ButtonVariant.DESTRUCTIVE,
                icon = R.drawable.ic_xia_close,
                enabled = !updating,
                busy = isDisconnecting,
            )
            XiaButton(stringResource(R.string.view_diagnostics), onDiagnostics,
                Modifier.fillMaxWidth().focusRequester(diagnosticsFocus),
                variant = ButtonVariant.SECONDARY, icon = R.drawable.ic_xia_gauge)
            XiaButton(stringResource(R.string.connection_settings), onSettings,
                Modifier.fillMaxWidth().focusRequester(settingsFocus), variant = ButtonVariant.GHOST,
                icon = R.drawable.ic_xia_chevron, trailingIcon = true)
        },
    ) {
        XiaHeading(stringResource(R.string.streaming_title), stringResource(R.string.streaming_description))
        if (disconnectError != null) {
            val (alertTitle, alertDescription) = when (disconnectError) {
                DisconnectError.UNSUPPORTED ->
                    R.string.disconnect_failed_title to R.string.disconnect_unsupported_description
                DisconnectError.UNREACHABLE ->
                    R.string.disconnect_failed_title to R.string.disconnect_unreachable_description
                DisconnectError.TIMEOUT ->
                    R.string.disconnect_failed_title to R.string.disconnect_timeout_description
                DisconnectError.INVALID_RESPONSE ->
                    R.string.disconnect_failed_title to R.string.disconnect_invalid_description
                DisconnectError.SESSION_CHANGED ->
                    R.string.disconnect_session_changed_title to R.string.disconnect_session_changed_description
            }
            InlineAlert(stringResource(alertTitle), stringResource(alertDescription))
        }
        IncomingRateCard(metrics?.incomingFps, metrics?.fpsHistory.orEmpty())
        if (controls != null) {
            if (updateFailed) {
                InlineAlert(stringResource(R.string.change_failed), stringResource(R.string.change_failed_detail))
            }
            StreamSettings(controls, updating, isDisconnecting, onChange)
        } else {
            Text(stringResource(R.string.controls_unavailable), color = LocalXiaColors.current.muted,
                style = MaterialTheme.typography.bodyMedium)
        }
        StreamDetails(
            title = stringResource(R.string.stream_details),
            transport = transport,
            width = metrics?.width,
            height = metrics?.height,
            videoCodec = metrics?.videoCodec,
            audioCodec = metrics?.audioCodec,
        )
    }
}

@Composable
private fun IncomingRateCard(rate: Double?, history: List<FpsSample>) {
    val colors = LocalXiaColors.current
    val rateText = rate?.let { formatDecimal(it) }
    ConnectionCard(
        heading = {
            CardHeading(stringResource(R.string.incoming_rate), icon = R.drawable.ic_xia_activity) {
                StatusBadge(stringResource(R.string.status_live), StatusTone.SUCCESS)
            }
        },
    ) {
        Spacer(Modifier.height(8.dp))
        Row(
            Modifier.semantics(mergeDescendants = true) { },
            horizontalArrangement = Arrangement.spacedBy(8.dp),
        ) {
            Text(
                rateText ?: stringResource(R.string.unavailable_value),
                modifier = Modifier.alignByBaseline().weight(1f, fill = false),
                style = TextStyle(
                    fontSize = 53.sp, lineHeight = 64.sp, fontWeight = FontWeight.Bold,
                    letterSpacing = (-2.5).sp, fontFeatureSettings = "tnum",
                ),
            )
            if (rateText != null) {
                Text(stringResource(R.string.fps_unit), Modifier.alignByBaseline(), color = colors.muted,
                    style = MaterialTheme.typography.titleLarge)
            }
        }
        Spacer(Modifier.height(6.dp))
        Text(stringResource(R.string.incoming_rate_description), color = colors.muted,
            style = MaterialTheme.typography.bodyMedium)
        Spacer(Modifier.height(8.dp))
        FrameRateGraph(history)
    }
}

@Composable
private fun FrameRateGraph(samples: List<FpsSample>) {
    val colors = LocalXiaColors.current
    val highest = samples.maxOfOrNull(FpsSample::fps)
    val lowest = samples.minOfOrNull(FpsSample::fps)
    if (highest == null || lowest == null) {
        Text(stringResource(R.string.graph_unavailable), color = colors.quiet,
            style = MaterialTheme.typography.bodySmall)
        return
    }
    val first = samples.first().elapsedRealtimeMillis
    val elapsed = samples.last().elapsedRealtimeMillis - first
    val seconds = (elapsed / 1000.0).roundToInt().coerceAtLeast(1)
    val accessibilityLabel = if (samples.size == 1) {
        stringResource(R.string.fps_value, formatDecimal(highest))
    } else {
        stringResource(R.string.graph_description,
            pluralStringResource(R.plurals.seconds, seconds, seconds), formatDecimal(lowest), formatDecimal(highest))
    }

    Box(
        Modifier.fillMaxWidth().height(60.dp)
            .semantics {
                contentDescription = accessibilityLabel
                role = Role.Image
            }
            .drawWithCache {
                val inset = 3.dp.toPx()
                val base = size.height - 2.dp.toPx()
                val width = (size.width - 2 * inset).coerceAtLeast(0f)
                val range = (highest - lowest).coerceAtLeast(1.0)
                val center = lowest + (highest - lowest) / 2.0
                val stroke = Stroke(width = 1.7.dp.toPx(), cap = StrokeCap.Round, join = StrokeJoin.Round)
                val dotted = PathEffect.dashPathEffect(floatArrayOf(2.dp.toPx(), 4.dp.toPx()))
                val guidePositions = floatArrayOf(.28f, .61f, .94f)
                val graph = Path()
                val fill = Path()
                val rtl = layoutDirection == LayoutDirection.Rtl
                var last = Offset.Zero
                samples.forEachIndexed { index, sample ->
                    val fraction = if (elapsed > 0) {
                        ((sample.elapsedRealtimeMillis - first).toDouble() / elapsed).toFloat()
                    } else {
                        1f
                    }
                    val x = inset + (if (rtl) 1f - fraction else fraction) * width
                    val y = base - size.height / 2f - ((sample.fps - center) / range).toFloat() * size.height * .66f
                    if (index == 0) {
                        graph.moveTo(x, y)
                        fill.moveTo(x, base)
                    } else {
                        graph.lineTo(x, y)
                    }
                    fill.lineTo(x, y)
                    last = Offset(x, y)
                }
                fill.lineTo(last.x, base)
                fill.close()
                onDrawBehind {
                    for (position in guidePositions) {
                        val y = base * position
                        drawLine(colors.border, Offset(inset, y), Offset(inset + width, y),
                            strokeWidth = 1.dp.toPx(), pathEffect = dotted)
                    }
                    if (samples.size > 1) {
                        drawPath(fill, colors.successSurface)
                        drawPath(graph, colors.success, style = stroke)
                    }
                    drawCircle(colors.success, radius = 3.dp.toPx(), center = last)
                }
            },
    )
    if (samples.size > 1) {
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Text(pluralStringResource(R.plurals.seconds_ago, seconds, seconds), Modifier.weight(1f),
                color = colors.quiet, style = MaterialTheme.typography.bodySmall)
            Text(stringResource(R.string.graph_now), color = colors.quiet,
                style = MaterialTheme.typography.bodySmall, textAlign = TextAlign.End)
        }
    }
}

@Composable
internal fun StreamDetails(
    title: String,
    transport: SetupTransport?,
    width: Int?,
    height: Int?,
    videoCodec: String?,
    audioCodec: String?,
    includeRate: Boolean = false,
    status: (@Composable () -> Unit)? = null,
) {
    val resolution = if (width != null && height != null) stringResource(R.string.resolution_value, width, height)
    else null
    val connection = when (transport) {
        SetupTransport.USB -> stringResource(R.string.usb_short)
        SetupTransport.WIFI -> stringResource(R.string.wifi)
        null -> null
    }
    val video = when (videoCodec) {
        "h264" -> stringResource(R.string.codec_h264)
        "h265" -> stringResource(R.string.codec_h265)
        else -> null
    }
    val audio = when (audioCodec) {
        "opus" -> stringResource(R.string.codec_opus)
        "disabled" -> stringResource(R.string.disabled_value)
        else -> null
    }
    ConnectionCard(
        contentPadding = PaddingValues(start = 16.dp, top = 12.dp, end = 16.dp, bottom = 3.dp),
        heading = { CardHeading(title, status = status) },
    ) {
        Spacer(Modifier.height(6.dp))
        MetricRow(stringResource(R.string.metric_connection), connection, icon = transport?.icon)
        XiaDivider()
        MetricRow(stringResource(R.string.metric_resolution), resolution)
        if (includeRate) {
            XiaDivider()
            MetricRow(stringResource(R.string.incoming_rate), null)
        }
        XiaDivider()
        MetricRow(stringResource(R.string.metric_video_codec), video)
        XiaDivider()
        MetricRow(stringResource(R.string.metric_audio_codec), audio)
    }
}

@Composable
internal fun DiagnosticsSheet(metrics: StreamMetrics?, onDismiss: () -> Unit) {
    XiaSheet(
        title = stringResource(R.string.stream_diagnostics),
        description = stringResource(
            if (metrics == null) R.string.stream_diagnostics_unavailable else R.string.stream_diagnostics_description,
        ),
        closeLabel = stringResource(R.string.close_diagnostics),
        onDismiss = onDismiss,
        actions = { close -> XiaButton(stringResource(R.string.done), close, Modifier.fillMaxWidth()) },
    ) {
        Column {
            XiaDivider()
            DiagnosticRow(R.string.incoming_video_rate, metrics?.incomingFps?.let {
                stringResource(R.string.fps_value, formatDecimal(it))
            })
            DiagnosticRow(R.string.video_frames_received, metrics?.videoFrames?.let { formatInteger(it) })
            DiagnosticRow(R.string.video_data_received, metrics?.videoBytes?.let { formatBytes(it) })
            DiagnosticRow(R.string.audio_packets_received, metrics?.audioPackets?.let { formatInteger(it) })
            DiagnosticRow(R.string.audio_data_received, metrics?.audioBytes?.let { formatBytes(it) })
            DiagnosticRow(R.string.connected_viewers, metrics?.clients?.let { formatInteger(it.toLong()) })
        }
    }
}

@Composable
private fun DiagnosticRow(@StringRes label: Int, value: String?) {
    MetricRow(stringResource(label), value, minHeight = 42.dp)
    XiaDivider()
}

@Composable
private fun formatDecimal(value: Double): String {
    val locale = LocalConfiguration.current.locales[0]
    val formatter = remember(locale) {
        NumberFormat.getNumberInstance(locale).apply {
            maximumFractionDigits = 1
            minimumFractionDigits = 1
        }
    }
    return formatter.format(value)
}

@Composable
private fun formatInteger(value: Long): String {
    val locale = LocalConfiguration.current.locales[0]
    return remember(locale) { NumberFormat.getIntegerInstance(locale) }.format(value)
}

@Composable
private fun formatBytes(value: Long): String {
    val (display, unit) = when {
        value >= 1_000_000_000_000 -> formatDecimal(value / 1_000_000_000_000.0) to R.string.unit_terabytes
        value >= 1_000_000_000 -> formatDecimal(value / 1_000_000_000.0) to R.string.unit_gigabytes
        value >= 1_000_000 -> formatDecimal(value / 1_000_000.0) to R.string.unit_megabytes
        value >= 1_000 -> formatDecimal(value / 1_000.0) to R.string.unit_kilobytes
        else -> formatInteger(value) to R.string.unit_bytes
    }
    return stringResource(R.string.data_size_value, display, stringResource(unit))
}
