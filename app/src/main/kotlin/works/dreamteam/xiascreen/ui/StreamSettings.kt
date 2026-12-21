package works.dreamteam.xiascreen.ui

import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.StreamControls
import works.dreamteam.xiascreen.StreamSelection
import works.dreamteam.xiascreen.VideoQuality
import works.dreamteam.xiascreen.WifiBand
import works.dreamteam.xiascreen.WifiLink
import works.dreamteam.xiascreen.LinkGrade

private enum class Picker { QUALITY, RATE }

@Composable
internal fun StreamSettings(
    controls: StreamControls,
    updating: Boolean,
    disconnecting: Boolean,
    onChange: (StreamSelection) -> Unit,
) {
    val selected = controls.selected
    val enabled = !updating && !disconnecting
    val autoRate = controls.autoFps.takeIf { it in controls.rates } ?: 0
    var picker by remember(enabled, selected) { mutableStateOf<Picker?>(null) }
    val qualityTitle = stringResource(R.string.video_quality)
    val rateTitle = stringResource(R.string.frame_rate)
    controls.wifi?.let { WifiStatusCard(it) }
    ConnectionCard(contentPadding = PaddingValues(4.dp)) {
        SettingRow(
            qualityTitle, R.drawable.ic_xia_phone, { picker = Picker.QUALITY },
            description = qualityLabel(selected.quality, controls), enabled = enabled,
        )
        XiaDivider()
        SettingRow(
            rateTitle, R.drawable.ic_xia_gauge, { picker = Picker.RATE },
            description = rateLabel(selected.fps, autoRate), enabled = enabled,
        )
    }
    if (controls.wifi != null && !controls.withinLink(selected)) {
        InlineAlert(stringResource(R.string.wifi_changed), stringResource(R.string.wifi_changed_detail))
        if (controls.alternatives.isNotEmpty() && enabled) {
            ConnectionCard(contentPadding = PaddingValues(4.dp)) {
                controls.alternatives.forEachIndexed { idx, choice ->
                    if (idx > 0) XiaDivider()
                    SettingRow(
                        stringResource(R.string.wifi_pair, qualityLabel(choice.quality, controls), choice.fps),
                        R.drawable.ic_xia_wifi,
                        { onChange(choice) },
                        selected = choice == selected,
                    )
                }
            }
        }
    }
    if (updating) {
        Text(stringResource(R.string.applying_title), style = MaterialTheme.typography.bodyMedium)
    }

    fun choose(choice: StreamSelection) {
        picker = null
        if (choice != selected) onChange(choice)
    }

    val quality = when (picker) {
        null -> return
        Picker.QUALITY -> true
        Picker.RATE -> false
    }
    XiaSheet(
        title = if (quality) qualityTitle else rateTitle,
        description = stringResource(if (quality) R.string.quality_description else R.string.rate_description),
        closeLabel = stringResource(R.string.close_picker),
        onDismiss = { picker = null },
        actions = { close -> XiaButton(stringResource(R.string.done), close, Modifier.fillMaxWidth()) },
    ) {
        if (controls.wifi != null) {
            Text(stringResource(R.string.wifi_quality_limits), style = MaterialTheme.typography.bodyMedium)
        }
        Column(Modifier.selectableGroup()) {
            if (quality) {
                controls.qualities.forEach { option ->
                    SettingRow(
                        qualityLabel(option, controls), R.drawable.ic_xia_phone,
                        { choose(selected.copy(quality = option)) }, selected = option == selected.quality,
                    )
                }
            } else {
                val auto = if (controls.withinLink(selected.copy(fps = 0))) listOf(0) else emptyList()
                (auto + controls.rates).forEach { fps ->
                    SettingRow(
                        rateLabel(fps, autoRate), R.drawable.ic_xia_gauge,
                        { choose(selected.copy(fps = fps)) }, selected = fps == selected.fps,
                    )
                }
            }
        }
        if (controls.alternatives.isNotEmpty()) {
            Text(stringResource(R.string.wifi_presets), style = MaterialTheme.typography.titleMedium)
            Column(Modifier.selectableGroup()) {
                controls.alternatives.forEach { choice ->
                    SettingRow(
                        stringResource(R.string.wifi_pair, qualityLabel(choice.quality, controls), choice.fps),
                        R.drawable.ic_xia_wifi, { choose(choice) }, selected = choice == selected,
                    )
                }
            }
        }
    }
}

@Composable
internal fun WifiStatusCard(link: WifiLink) {
    val grade = when (link.grade) {
        LinkGrade.POOR -> R.string.wifi_poor
        LinkGrade.FAIR -> R.string.wifi_fair
        LinkGrade.GOOD -> R.string.wifi_good
        LinkGrade.STRONG -> R.string.wifi_strong
        LinkGrade.UNKNOWN -> R.string.status_unavailable
    }
    val band = when (link.band) {
        WifiBand.GHZ_24 -> R.string.band_24
        WifiBand.GHZ_5 -> R.string.band_5
        WifiBand.GHZ_6 -> R.string.band_6
        WifiBand.UNKNOWN -> R.string.band_unknown
    }
    val gradeTone = when (link.grade) {
        LinkGrade.STRONG, LinkGrade.GOOD -> StatusTone.SUCCESS
        LinkGrade.POOR, LinkGrade.UNKNOWN -> StatusTone.WARNING
        LinkGrade.FAIR -> StatusTone.NEUTRAL
    }
    ConnectionCard {
        CardHeading(stringResource(R.string.wifi_quality), icon = R.drawable.ic_xia_wifi) {
            StatusBadge(stringResource(grade), gradeTone)
        }
        val standard = link.generation?.let { stringResource(R.string.wifi_generation, it) }
            ?: stringResource(R.string.generation_unknown)
        Text(stringResource(R.string.wifi_summary, standard, stringResource(band)))
        val measurements = listOfNotNull(
            link.rssi?.let { stringResource(R.string.wifi_rssi, it) },
            link.txMbps?.let { stringResource(R.string.wifi_speed, it) },
        )
        if (measurements.isNotEmpty()) {
            Text(measurements.joinToString(" · "), style = MaterialTheme.typography.bodyMedium)
        }
        Text(stringResource(R.string.wifi_cap, link.maxEdge, link.maxFps(link.maxEdge)),
            color = LocalXiaColors.current.muted, style = MaterialTheme.typography.bodyMedium)
    }
}

@Composable
private fun qualityLabel(quality: VideoQuality, controls: StreamControls): String {
    val title = stringResource(
        when (quality) {
            VideoQuality.AUTO -> R.string.choice_auto
            VideoQuality.NATIVE -> R.string.choice_native
            VideoQuality.LOW -> R.string.choice_low
            VideoQuality.SD -> R.string.choice_sd
            VideoQuality.HD -> R.string.choice_hd
            VideoQuality.FHD -> R.string.choice_fhd
            VideoQuality.QHD -> R.string.choice_qhd
            VideoQuality.UHD -> R.string.choice_uhd
        },
    )
    return if (quality == VideoQuality.NATIVE) {
        stringResource(R.string.choice_dimensions, title, controls.sourceWidth, controls.sourceHeight)
    } else title
}

@Composable
private fun rateLabel(fps: Int, autoFps: Int) = when {
    fps > 0 -> stringResource(R.string.choice_fps, fps)
    autoFps > 0 -> stringResource(R.string.choice_limit, autoFps)
    else -> stringResource(R.string.choice_auto)
}
