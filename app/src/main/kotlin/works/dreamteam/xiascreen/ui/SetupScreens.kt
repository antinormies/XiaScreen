package works.dreamteam.xiascreen.ui

import androidx.annotation.StringRes
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.heightIn
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawBehind
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import works.dreamteam.xiascreen.ConnectionIssue
import works.dreamteam.xiascreen.ConnectionState
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.SetupTransport

internal data class SetupStep(@StringRes val title: Int, @StringRes val detail: Int)

private val usbSteps = listOf(
    SetupStep(R.string.usb_step_pc, R.string.usb_step_pc_detail),
    SetupStep(R.string.usb_step_cable, R.string.usb_step_cable_detail),
    SetupStep(R.string.usb_step_debug, R.string.usb_step_debug_detail),
)
private val wifiSteps = listOf(
    SetupStep(R.string.wifi_step_usb, R.string.wifi_step_usb_detail),
    SetupStep(R.string.wifi_step_network, R.string.wifi_step_network_detail),
    SetupStep(R.string.wifi_step_switch, R.string.wifi_step_switch_detail),
)

@Composable
internal fun SetupScreen(
    transport: SetupTransport,
    onSelect: (SetupTransport) -> Unit,
    onCheck: () -> Unit,
    onTroubleshoot: () -> Unit,
    troubleshootingFocus: FocusRequester,
) {
    val usb = transport == SetupTransport.USB
    XiaScreenLayout(
        actions = {
            XiaButton(stringResource(R.string.check_connection), onCheck, Modifier.fillMaxWidth(),
                icon = R.drawable.ic_xia_arrow_right, trailingIcon = true)
            XiaButton(stringResource(R.string.troubleshooting), onTroubleshoot,
                Modifier.fillMaxWidth().focusRequester(troubleshootingFocus),
                variant = ButtonVariant.GHOST)
        },
    ) {
        XiaHeading(
            stringResource(if (usb) R.string.usb_setup_title else R.string.wifi_setup_title),
            stringResource(if (usb) R.string.usb_setup_description else R.string.wifi_setup_description),
        )
        ConnectionArtwork(transport)
        TransportSelector(transport, onSelect)
        StepList(if (usb) usbSteps else wifiSteps, modifier = Modifier.padding(horizontal = 4.dp))
    }
}

@Composable
internal fun CheckingScreen(
    transport: SetupTransport,
    connection: ConnectionState,
    isChecking: Boolean,
    onCheck: () -> Unit,
    onSetup: () -> Unit,
) {
    val pending = !isChecking && connection in setOf(
        ConnectionState.IDLE, ConnectionState.CONNECTING, ConnectionState.RECONNECTING,
    )
    val usb = transport == SetupTransport.USB
    val title = when {
        pending && connection == ConnectionState.RECONNECTING -> R.string.status_reconnecting
        pending -> R.string.waiting_title
        else -> R.string.checking_title
    }
    val description = when {
        pending && connection == ConnectionState.RECONNECTING -> R.string.reconnecting_description
        pending -> R.string.waiting_description
        usb -> R.string.checking_usb_description
        else -> R.string.checking_wifi_description
    }
    val badge = when {
        !pending -> R.string.status_checking
        connection == ConnectionState.IDLE -> R.string.status_waiting
        connection == ConnectionState.RECONNECTING -> R.string.status_reconnecting
        else -> R.string.status_connecting
    }
    val steps = rememberCheckSteps(usb, pending)
    XiaScreenLayout(
        actions = {
            if (pending) {
                XiaButton(stringResource(R.string.check_connection), onCheck, Modifier.fillMaxWidth(),
                    icon = R.drawable.ic_xia_refresh)
            } else {
                XiaButton(stringResource(R.string.checking_busy), onCheck, Modifier.fillMaxWidth(), busy = true)
            }
            BackToSetup(onSetup)
        },
    ) {
        XiaHeading(stringResource(title), stringResource(description))
        ConnectionArtwork(transport, checking = true)
        ConnectionCard(
            contentPadding = PaddingValues(start = 16.dp, top = 16.dp, end = 16.dp, bottom = 10.dp),
            heading = {
                CardHeading(stringResource(R.string.connection_check)) {
                    StatusBadge(stringResource(badge), StatusTone.NEUTRAL)
                }
            },
        ) {
            Spacer(Modifier.height(16.dp))
            StepList(steps, current = if (pending) 2 else 1)
        }
    }
}

@Composable
private fun rememberCheckSteps(usb: Boolean, pcFound: Boolean): List<SetupStep> =
    androidx.compose.runtime.remember(usb, pcFound) {
        listOf(
            if (usb) SetupStep(R.string.usb_selected, R.string.usb_selected_detail)
            else SetupStep(R.string.wifi_selected, R.string.wifi_selected_detail),
            if (pcFound) SetupStep(R.string.pc_found, R.string.pc_found_detail)
            else SetupStep(R.string.looking_for_pc, R.string.looking_for_pc_detail),
            SetupStep(R.string.check_stream, R.string.check_stream_detail),
        )
    }

@Composable
internal fun RecoveryScreen(
    transport: SetupTransport,
    issue: ConnectionIssue?,
    hadConnection: Boolean,
    onRetry: () -> Unit,
    onSetup: () -> Unit,
) {
    val usb = transport == SetupTransport.USB
    val description = when (issue) {
        ConnectionIssue.INVALID_RESPONSE -> R.string.connection_invalid_description
        ConnectionIssue.TIMEOUT -> R.string.connection_timeout_description
        else -> R.string.connection_lost_description
    }
    val alert = when {
        issue == ConnectionIssue.INVALID_RESPONSE -> R.string.recovery_pc_title to R.string.recovery_pc_description
        usb -> R.string.recovery_usb_title to R.string.recovery_usb_description
        else -> R.string.recovery_wifi_title to R.string.recovery_wifi_description
    }
    XiaScreenLayout(
        actions = {
            XiaButton(stringResource(R.string.retry_connection), onRetry, Modifier.fillMaxWidth(),
                icon = R.drawable.ic_xia_refresh)
            BackToSetup(onSetup)
        },
    ) {
        XiaHeading(
            stringResource(if (hadConnection) R.string.connection_lost_title else R.string.connection_unreachable_title),
            stringResource(description),
        )
        InlineAlert(stringResource(alert.first), stringResource(alert.second))
        StreamDetails(
            title = stringResource(R.string.stream_status),
            transport = null,
            width = null,
            height = null,
            videoCodec = null,
            audioCodec = null,
            includeRate = true,
            status = { StatusBadge(stringResource(R.string.status_unavailable), StatusTone.WARNING, R.drawable.ic_xia_alert) },
        )
    }
}

@Composable
private fun BackToSetup(onSetup: () -> Unit) {
    XiaButton(stringResource(R.string.back_to_setup), onSetup, Modifier.fillMaxWidth(),
        variant = ButtonVariant.GHOST, icon = R.drawable.ic_xia_arrow_left)
}

@Composable
internal fun StepList(steps: List<SetupStep>, modifier: Modifier = Modifier, current: Int? = null) {
    val colors = LocalXiaColors.current
    Column(modifier) {
        steps.forEachIndexed { index, step ->
            val done = current != null && index < current
            val active = index == current
            val pending = current != null && index > current
            val hasNext = index < steps.lastIndex
            val status = when {
                done -> stringResource(R.string.step_completed)
                active -> stringResource(R.string.step_in_progress)
                else -> null
            }
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .heightIn(min = if (hasNext) 57.dp else 46.dp)
                    .drawBehind {
                        if (hasNext) {
                            val x = if (layoutDirection == LayoutDirection.Ltr) 14.dp.toPx()
                            else size.width - 14.dp.toPx()
                            drawLine(colors.border, Offset(x, 32.dp.toPx()), Offset(x, size.height - 4.dp.toPx()), 1.dp.toPx())
                        }
                    }
                    .semantics(mergeDescendants = true) {
                        if (status != null) stateDescription = status
                    }
                    .padding(bottom = if (hasNext) 12.dp else 0.dp),
                horizontalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                val color = when {
                    done -> colors.success
                    active -> colors.onPrimary
                    pending -> colors.muted
                    else -> colors.foreground
                }
                val surface = when {
                    done -> colors.successSurface
                    active -> colors.primary
                    else -> colors.surface
                }
                Box(
                    Modifier.defaultMinSize(minWidth = 28.dp, minHeight = 28.dp)
                        .background(surface, CircleShape)
                        .border(1.dp, if (done) colors.successBorder else if (active) colors.primary else colors.border, CircleShape)
                        .padding(horizontal = 4.dp, vertical = 2.dp)
                        .clearAndSetSemantics { },
                    contentAlignment = Alignment.Center,
                ) {
                    when {
                        done -> XiaIcon(R.drawable.ic_xia_check, 15.dp, color)
                        active -> CircularProgressIndicator(Modifier.size(16.dp), color = color, strokeWidth = 1.dp)
                        else -> Text((index + 1).toString(), color = color, style = MaterialTheme.typography.labelSmall)
                    }
                }
                Column(Modifier.weight(1f).padding(top = 1.dp), verticalArrangement = Arrangement.spacedBy(2.dp)) {
                    Text(stringResource(step.title), style = MaterialTheme.typography.labelLarge,
                        color = if (pending) colors.muted else colors.foreground)
                    Text(stringResource(step.detail), color = colors.muted, style = MaterialTheme.typography.bodyMedium)
                }
            }
        }
    }
}
