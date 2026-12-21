package works.dreamteam.xiascreen.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ModalBottomSheet
import androidx.compose.material3.SheetValue
import androidx.compose.material3.Text
import androidx.compose.material3.rememberBottomSheetState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.paneTitle
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.launch
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.SetupTransport

@OptIn(ExperimentalMaterial3Api::class)
@Composable
internal fun XiaSheet(
    title: String,
    description: String,
    closeLabel: String,
    onDismiss: () -> Unit,
    actions: @Composable (close: () -> Unit) -> Unit,
    content: @Composable () -> Unit,
) {
    val colors = LocalXiaColors.current
    val state = rememberBottomSheetState(
        initialValue = SheetValue.Hidden,
        enabledValues = setOf(SheetValue.Hidden, SheetValue.Expanded),
    )
    val scope = rememberCoroutineScope()
    fun close(complete: () -> Unit) {
        scope.launch {
            state.hide()
            if (!state.isVisible) complete()
        }
    }
    ModalBottomSheet(
        onDismissRequest = onDismiss,
        sheetState = state,
        sheetMaxWidth = XiaContentWidth,
        shape = RoundedCornerShape(topStart = 22.dp, topEnd = 22.dp),
        containerColor = colors.surface,
        contentColor = colors.foreground,
        scrimColor = Color(0x7009090B),
    ) {
        Column(
            modifier = Modifier.fillMaxWidth().verticalScroll(rememberScrollState())
                .padding(start = 16.dp, end = 16.dp, bottom = 12.dp)
                .semantics { paneTitle = title },
            verticalArrangement = Arrangement.spacedBy(16.dp),
        ) {
            Row(
                horizontalArrangement = Arrangement.spacedBy(8.dp),
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(4.dp)) {
                    Text(title, Modifier.semantics { heading() }, style = MaterialTheme.typography.headlineSmall)
                    Text(description, color = colors.muted, style = MaterialTheme.typography.bodyMedium)
                }
                XiaIconButton(R.drawable.ic_xia_close, closeLabel, { close(onDismiss) }, outlined = true)
            }
            content()
            actions { close(onDismiss) }
        }
    }
}

private val troubleshootingSteps = listOf(
    SetupStep(R.string.troubleshooting_cable_title, R.string.troubleshooting_cable_detail),
    SetupStep(R.string.troubleshooting_debug_title, R.string.troubleshooting_debug_detail),
    SetupStep(R.string.troubleshooting_pc_title, R.string.troubleshooting_pc_detail),
)
private val troubleshootingWifiSteps = listOf(
    SetupStep(R.string.wifi_step_network, R.string.wifi_step_network_detail),
    SetupStep(R.string.wifi_step_pair, R.string.wifi_step_pair_detail),
    SetupStep(R.string.troubleshooting_wifi_title, R.string.troubleshooting_wifi_detail),
)

@Composable
internal fun TroubleshootingSheet(
    transport: SetupTransport,
    onDismiss: () -> Unit,
    onCheck: () -> Unit,
) {
    XiaSheet(
        title = stringResource(R.string.troubleshooting),
        description = stringResource(R.string.troubleshooting_sheet_description),
        closeLabel = stringResource(R.string.close_troubleshooting),
        onDismiss = onDismiss,
        actions = {
            XiaButton(stringResource(R.string.check_connection), onCheck, Modifier.fillMaxWidth(),
                icon = R.drawable.ic_xia_refresh)
        },
    ) {
        StepList(if (transport == SetupTransport.WIFI) troubleshootingWifiSteps else troubleshootingSteps)
    }
}
