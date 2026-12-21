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
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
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
import works.dreamteam.xiascreen.PairingUiState
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.SetupTransport
import works.dreamteam.xiascreen.WifiLink
import works.dreamteam.xiascreen.direct.PairedPc
import works.dreamteam.xiascreen.direct.PairingInvitation
import works.dreamteam.xiascreen.direct.isValidSha256Hex
import works.dreamteam.xiascreen.direct.parsePairingUri

internal data class SetupStep(@StringRes val title: Int, @StringRes val detail: Int)

private val usbSteps = listOf(
    SetupStep(R.string.usb_step_pc, R.string.usb_step_pc_detail),
    SetupStep(R.string.usb_step_cable, R.string.usb_step_cable_detail),
    SetupStep(R.string.usb_step_debug, R.string.usb_step_debug_detail),
)
private val wifiSteps = listOf(
    SetupStep(R.string.wifi_step_network, R.string.wifi_step_network_detail),
    SetupStep(R.string.wifi_step_pair, R.string.wifi_step_pair_detail),
    SetupStep(R.string.wifi_step_switch, R.string.wifi_step_switch_detail),
)

@Composable
internal fun SetupScreen(
    transport: SetupTransport,
    liveWifi: WifiLink,
    pairedPcs: List<PairedPc>,
    selectedPcId: String?,
    pairingState: PairingUiState,
    includeAudio: Boolean,
    allowUsbNetworkFallback: Boolean,
    localNetworkDenied: Boolean,
    directStatusDetail: String?,
    onSelect: (SetupTransport) -> Unit,
    onCheck: () -> Unit,
    onStartSharing: () -> Unit,
    onScanQr: () -> Unit,
    onManualPair: () -> Unit,
    onCancelPairing: () -> Unit,
    onSelectPc: (String) -> Unit,
    onForgetPc: (String) -> Unit,
    onIncludeAudio: (Boolean) -> Unit,
    onUsbNetworkFallback: (Boolean) -> Unit,
    onRequestLocalNetwork: () -> Unit,
    onOpenAppSettings: () -> Unit,
    onTroubleshoot: () -> Unit,
    troubleshootingFocus: FocusRequester,
) {
    val usb = transport == SetupTransport.USB
    val hasPairedPc = pairedPcs.isNotEmpty()
    XiaScreenLayout(
        actions = {
            if (hasPairedPc) {
                XiaButton(
                    stringResource(R.string.start_sharing),
                    onStartSharing,
                    Modifier.fillMaxWidth(),
                    icon = R.drawable.ic_xia_arrow_right,
                    trailingIcon = true,
                )
            }
            XiaButton(
                stringResource(R.string.check_connection),
                onCheck,
                Modifier.fillMaxWidth(),
                variant = if (hasPairedPc) ButtonVariant.SECONDARY else ButtonVariant.PRIMARY,
                icon = R.drawable.ic_xia_arrow_right,
                trailingIcon = true,
            )
            XiaButton(
                stringResource(R.string.troubleshooting),
                onTroubleshoot,
                Modifier.fillMaxWidth().focusRequester(troubleshootingFocus),
                variant = ButtonVariant.GHOST,
            )
        },
    ) {
        XiaHeading(
            stringResource(if (usb) R.string.usb_setup_title else R.string.wifi_setup_title),
            stringResource(if (usb) R.string.usb_setup_description else R.string.wifi_setup_description),
        )
        ConnectionArtwork(transport)
        TransportSelector(transport, onSelect)
        StepList(if (usb) usbSteps else wifiSteps, modifier = Modifier.padding(horizontal = 4.dp))
        if (!usb) {
            WifiStatusCard(liveWifi)
        }
        if (localNetworkDenied && !usb) {
            InlineAlert(
                title = stringResource(R.string.permission_local_network_title),
                description = stringResource(R.string.permission_local_network_detail),
                action = {
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        XiaButton(
                            stringResource(R.string.grant_permission),
                            onRequestLocalNetwork,
                            variant = ButtonVariant.SECONDARY,
                        )
                        XiaButton(
                            stringResource(R.string.open_app_settings),
                            onOpenAppSettings,
                            variant = ButtonVariant.GHOST,
                        )
                    }
                },
            )
        }
        if (!directStatusDetail.isNullOrBlank()) {
            InlineAlert(
                title = stringResource(R.string.stream_status),
                description = directStatusDetail,
                tone = StatusTone.NEUTRAL,
            )
        }
        when (pairingState) {
            PairingUiState.Idle -> Unit
            is PairingUiState.Connecting -> InlineAlert(
                title = stringResource(R.string.pairing_connecting, pairingState.pcName),
                description = stringResource(R.string.looking_for_pc_detail),
                tone = StatusTone.NEUTRAL,
                action = {
                    XiaButton(stringResource(R.string.cancel), onCancelPairing, variant = ButtonVariant.GHOST)
                },
            )
            is PairingUiState.ConfirmCode -> InlineAlert(
                title = stringResource(R.string.pairing_confirm_title, pairingState.pcName),
                description = stringResource(R.string.pairing_confirm_detail, pairingState.verifyCode),
                tone = StatusTone.WARNING,
                action = {
                    XiaButton(stringResource(R.string.cancel), onCancelPairing, variant = ButtonVariant.GHOST)
                },
            )
            is PairingUiState.Error -> InlineAlert(
                title = stringResource(R.string.pairing_failed_title),
                description = pairingState.message,
                tone = StatusTone.WARNING,
            )
        }
        PairedPcCard(
            pairedPcs = pairedPcs,
            selectedPcId = selectedPcId,
            onSelectPc = onSelectPc,
            onForgetPc = onForgetPc,
            onScanQr = onScanQr,
            onManualPair = onManualPair,
        )
        if (hasPairedPc) {
            ConnectionCard(contentPadding = PaddingValues(12.dp)) {
                ToggleOptionRow(
                    title = stringResource(R.string.share_audio_title),
                    description = stringResource(R.string.share_audio_detail),
                    checked = includeAudio,
                    onCheckedChange = onIncludeAudio,
                )
                if (usb) {
                    Spacer(Modifier.height(8.dp))
                    XiaDivider()
                    Spacer(Modifier.height(8.dp))
                    ToggleOptionRow(
                        title = stringResource(R.string.usb_net_fallback_title),
                        description = stringResource(R.string.usb_net_fallback_detail),
                        checked = allowUsbNetworkFallback,
                        onCheckedChange = onUsbNetworkFallback,
                    )
                }
            }
        }
    }
}

@Composable
private fun PairedPcCard(
    pairedPcs: List<PairedPc>,
    selectedPcId: String?,
    onSelectPc: (String) -> Unit,
    onForgetPc: (String) -> Unit,
    onScanQr: () -> Unit,
    onManualPair: () -> Unit,
) {
    val colors = LocalXiaColors.current
    ConnectionCard {
        CardHeading(stringResource(R.string.pair_pc_title))
        Spacer(Modifier.height(8.dp))
        if (pairedPcs.isEmpty()) {
            Text(stringResource(R.string.no_paired_pc), style = MaterialTheme.typography.labelLarge)
            Spacer(Modifier.height(2.dp))
            Text(
                stringResource(R.string.no_paired_pc_detail),
                color = colors.muted,
                style = MaterialTheme.typography.bodyMedium,
            )
        } else {
            Column(Modifier.selectableGroup()) {
                val activeId = selectedPcId ?: pairedPcs.first().pcId
                pairedPcs.forEachIndexed { index, pc ->
                    if (index > 0) XiaDivider()
                    val desc = if (pc.remembered) {
                        stringResource(R.string.paired_pc_trusted, pc.shortFingerprint)
                    } else {
                        stringResource(R.string.paired_pc_session_only, pc.shortFingerprint)
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        SettingRow(
                            title = pc.pcName,
                            description = desc,
                            icon = R.drawable.ic_xia_phone,
                            selected = pc.pcId == activeId,
                            onClick = { onSelectPc(pc.pcId) },
                            modifier = Modifier.weight(1f),
                        )
                        XiaButton(
                            label = stringResource(R.string.forget_pc),
                            onClick = { onForgetPc(pc.pcId) },
                            variant = ButtonVariant.GHOST,
                        )
                    }
                }
            }
        }
        Spacer(Modifier.height(12.dp))
        Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
            XiaButton(
                stringResource(R.string.scan_qr_code),
                onScanQr,
                Modifier.fillMaxWidth(),
                variant = ButtonVariant.SECONDARY,
            )
            XiaButton(
                stringResource(R.string.enter_code_manually),
                onManualPair,
                Modifier.fillMaxWidth(),
                variant = ButtonVariant.OUTLINE,
            )
        }
    }
}

@Composable
internal fun ToggleOptionRow(
    title: String,
    description: String,
    checked: Boolean,
    onCheckedChange: (Boolean) -> Unit,
) {
    val colors = LocalXiaColors.current
    Row(
        modifier = Modifier.fillMaxWidth().padding(vertical = 4.dp),
        horizontalArrangement = Arrangement.spacedBy(12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(title, style = MaterialTheme.typography.labelLarge)
            Text(description, color = colors.muted, style = MaterialTheme.typography.bodySmall)
        }
        Switch(checked = checked, onCheckedChange = onCheckedChange)
    }
}

@Composable
internal fun ManualPairingSheet(
    onDismiss: () -> Unit,
    onSubmit: (PairingInvitation, Boolean) -> Unit,
) {
    var uriText by remember { mutableStateOf("") }
    var host by remember { mutableStateOf("") }
    var portText by remember { mutableStateOf("18766") }
    var fingerprint by remember { mutableStateOf("") }
    var token by remember { mutableStateOf("") }
    var rememberPc by remember { mutableStateOf(false) }

    val parsedFromUri = remember(uriText) { parsePairingUri(uriText) }
    val manualInvitation = remember(parsedFromUri, host, portText, fingerprint, token) {
        if (parsedFromUri != null) {
            parsedFromUri
        } else {
            val p = portText.trim().toIntOrNull()
            val fp = fingerprint.trim().replace("-", "").replace(":", "").lowercase()
            val h = host.trim()
            val t = token.trim()
            if (h.isNotEmpty() && p != null && p in 1..65535 && isValidSha256Hex(fp) && t.length >= 8) {
                PairingInvitation(h, p, fp, t, "XiaScreen PC")
            } else {
                null
            }
        }
    }

    XiaSheet(
        title = stringResource(R.string.manual_pairing_title),
        description = stringResource(R.string.manual_pairing_description),
        closeLabel = stringResource(R.string.close_pairing),
        onDismiss = onDismiss,
        actions = { close ->
            XiaButton(
                label = stringResource(R.string.pair_now),
                onClick = {
                    val inv = manualInvitation ?: return@XiaButton
                    close()
                    onSubmit(inv, rememberPc)
                },
                modifier = Modifier.fillMaxWidth(),
                enabled = manualInvitation != null,
            )
        },
    ) {
        Column(verticalArrangement = Arrangement.spacedBy(10.dp)) {
            OutlinedTextField(
                value = uriText,
                onValueChange = { uriText = it },
                label = { Text(stringResource(R.string.pairing_uri_label)) },
                singleLine = true,
                modifier = Modifier.fillMaxWidth(),
            )
            if (parsedFromUri == null) {
                OutlinedTextField(
                    value = host,
                    onValueChange = { host = it },
                    label = { Text(stringResource(R.string.pairing_host_label)) },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = portText,
                    onValueChange = { portText = it },
                    label = { Text(stringResource(R.string.pairing_port_label)) },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = fingerprint,
                    onValueChange = { fingerprint = it },
                    label = { Text(stringResource(R.string.pairing_fp_label)) },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
                OutlinedTextField(
                    value = token,
                    onValueChange = { token = it },
                    label = { Text(stringResource(R.string.pairing_token_label)) },
                    singleLine = true,
                    modifier = Modifier.fillMaxWidth(),
                )
            }
            ToggleOptionRow(
                title = stringResource(R.string.remember_this_pc),
                description = stringResource(R.string.remember_this_pc_detail),
                checked = rememberPc,
                onCheckedChange = { rememberPc = it },
            )
        }
    }
}

@Composable
internal fun CheckingScreen(
    transport: SetupTransport,
    observedTransport: SetupTransport?,
    applying: Boolean,
    connection: ConnectionState,
    onViewCurrent: () -> Unit,
    isChecking: Boolean,
    onCheck: () -> Unit,
    onSetup: () -> Unit,
    detail: String? = null,
    onStartSharing: (() -> Unit)? = null,
) {
    val live = !isChecking && connection == ConnectionState.STREAMING
    val pending = live || (!isChecking && connection in setOf(
        ConnectionState.IDLE, ConnectionState.CONNECTING, ConnectionState.RECONNECTING,
    ))
    val waitingForMethod = pending && transport != observedTransport
    val usb = transport == SetupTransport.USB
    val title = when {
        applying -> R.string.applying_title
        waitingForMethod -> if (usb) R.string.waiting_usb else R.string.waiting_wifi
        pending && connection == ConnectionState.RECONNECTING -> R.string.status_reconnecting
        pending -> R.string.waiting_title
        else -> R.string.checking_title
    }
    val description = when {
        applying -> R.string.applying_detail
        waitingForMethod && observedTransport != null ->
            if (usb) R.string.wrong_wifi else R.string.wrong_usb
        waitingForMethod -> if (usb) R.string.checking_usb_description else R.string.checking_wifi_description
        pending && connection == ConnectionState.RECONNECTING -> R.string.reconnecting_description
        pending -> R.string.waiting_description
        usb -> R.string.checking_usb_description
        else -> R.string.checking_wifi_description
    }
    val badge = when {
        waitingForMethod -> R.string.status_waiting
        !pending -> R.string.status_checking
        connection == ConnectionState.IDLE -> R.string.status_waiting
        connection == ConnectionState.RECONNECTING -> R.string.status_reconnecting
        else -> R.string.status_connecting
    }
    val steps = rememberCheckSteps(usb, pending, waitingForMethod)
    XiaScreenLayout(
        actions = {
            if (live) {
                XiaButton(stringResource(R.string.view_current), onViewCurrent, Modifier.fillMaxWidth())
            } else if (pending && !applying) {
                if (!waitingForMethod && onStartSharing != null) {
                    XiaButton(
                        stringResource(R.string.start_sharing),
                        onStartSharing,
                        Modifier.fillMaxWidth(),
                        icon = R.drawable.ic_xia_arrow_right,
                        trailingIcon = true,
                    )
                }
                XiaButton(
                    stringResource(R.string.check_connection),
                    onCheck,
                    Modifier.fillMaxWidth(),
                    variant = if (!waitingForMethod && onStartSharing != null) ButtonVariant.SECONDARY else ButtonVariant.PRIMARY,
                    icon = R.drawable.ic_xia_refresh,
                )
            } else {
                XiaButton(stringResource(R.string.checking_busy), onCheck, Modifier.fillMaxWidth(), busy = true)
            }
            BackToSetup(onSetup)
        },
    ) {
        XiaHeading(stringResource(title), stringResource(description))
        ConnectionArtwork(transport, checking = true)
        if (!detail.isNullOrBlank() && pending && !waitingForMethod) {
            InlineAlert(
                title = stringResource(R.string.pc_found),
                description = detail,
                tone = StatusTone.SUCCESS,
            )
        }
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
private fun rememberCheckSteps(usb: Boolean, pcFound: Boolean, waitingForMethod: Boolean): List<SetupStep> =
    remember(usb, pcFound, waitingForMethod) {
        listOf(
            if (usb) SetupStep(R.string.usb_selected, R.string.usb_selected_detail)
            else SetupStep(R.string.wifi_selected, R.string.wifi_selected_detail),
            if (pcFound) SetupStep(R.string.pc_found, R.string.pc_found_detail)
            else SetupStep(R.string.looking_for_pc, R.string.looking_for_pc_detail),
            when {
                !waitingForMethod -> SetupStep(R.string.check_stream, R.string.check_stream_detail)
                usb -> SetupStep(R.string.usb_step_debug, R.string.usb_step_debug_detail)
                else -> SetupStep(R.string.wifi_step_pair, R.string.wifi_step_pair_detail)
            },
        )
    }

@Composable
internal fun RecoveryScreen(
    transport: SetupTransport,
    issue: ConnectionIssue?,
    hadConnection: Boolean,
    onRetry: () -> Unit,
    onSetup: () -> Unit,
    detail: String? = null,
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
            XiaButton(
                stringResource(R.string.retry_connection),
                onRetry,
                Modifier.fillMaxWidth(),
                icon = R.drawable.ic_xia_refresh,
            )
            BackToSetup(onSetup)
        },
    ) {
        XiaHeading(
            stringResource(if (hadConnection) R.string.connection_lost_title else R.string.connection_unreachable_title),
            stringResource(description),
        )
        InlineAlert(stringResource(alert.first), detail?.takeIf { it.isNotBlank() } ?: stringResource(alert.second))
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
internal fun DisconnectedScreen(
    transport: SetupTransport,
    onSetup: () -> Unit,
) {
    val guideDescription = if (transport == SetupTransport.WIFI) {
        R.string.reconnect_wifi_description
    } else {
        R.string.reconnect_usb_description
    }
    XiaScreenLayout(
        actions = {
            XiaButton(
                stringResource(R.string.back_to_setup),
                onSetup,
                Modifier.fillMaxWidth(),
                icon = R.drawable.ic_xia_arrow_left,
            )
        },
    ) {
        XiaHeading(
            stringResource(R.string.disconnected_title),
            stringResource(R.string.disconnected_description),
        )
        InlineAlert(
            title = stringResource(R.string.reconnect_guide_title),
            description = stringResource(guideDescription),
            tone = StatusTone.NEUTRAL,
        )
    }
}

@Composable
private fun BackToSetup(onSetup: () -> Unit) {
    XiaButton(
        stringResource(R.string.back_to_setup),
        onSetup,
        Modifier.fillMaxWidth(),
        variant = ButtonVariant.GHOST,
        icon = R.drawable.ic_xia_arrow_left,
    )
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
                    Text(
                        stringResource(step.title),
                        style = MaterialTheme.typography.labelLarge,
                        color = if (pending) colors.muted else colors.foreground,
                    )
                    Text(stringResource(step.detail), color = colors.muted, style = MaterialTheme.typography.bodyMedium)
                }
            }
        }
    }
}
