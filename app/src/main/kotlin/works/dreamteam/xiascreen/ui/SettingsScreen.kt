package works.dreamteam.xiascreen.ui

import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.focus.FocusRequester
import androidx.compose.ui.focus.focusRequester
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.unit.dp
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.SetupTransport
import works.dreamteam.xiascreen.ThemePreference
import works.dreamteam.xiascreen.direct.PairedPc

@Composable
internal fun SettingsScreen(
    theme: ThemePreference,
    pairedPcs: List<PairedPc>,
    advancedAdbMode: Boolean,
    onTheme: (ThemePreference) -> Unit,
    onSetupTransport: (SetupTransport) -> Unit,
    onForgetPc: (String) -> Unit,
    onForgetAll: () -> Unit,
    onAdvancedAdbMode: (Boolean) -> Unit,
    onTroubleshoot: () -> Unit,
    troubleshootingFocus: FocusRequester,
) {
    XiaScreenLayout {
        Column(verticalArrangement = Arrangement.spacedBy(24.dp)) {
            XiaHeading(stringResource(R.string.preferences), stringResource(R.string.preferences_description))
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                SectionTitle(stringResource(R.string.appearance))
                ConnectionCard(
                    modifier = Modifier.selectableGroup(),
                    contentPadding = PaddingValues(1.dp),
                ) {
                    SettingRow(
                        title = stringResource(R.string.theme_system),
                        description = stringResource(R.string.theme_system_description),
                        icon = R.drawable.ic_xia_phone,
                        selected = theme == ThemePreference.SYSTEM,
                        onClick = { onTheme(ThemePreference.SYSTEM) },
                    )
                    XiaDivider()
                    SettingRow(
                        title = stringResource(R.string.theme_light),
                        icon = R.drawable.ic_xia_sun,
                        selected = theme == ThemePreference.LIGHT,
                        onClick = { onTheme(ThemePreference.LIGHT) },
                    )
                    XiaDivider()
                    SettingRow(
                        title = stringResource(R.string.theme_dark),
                        icon = R.drawable.ic_xia_moon,
                        selected = theme == ThemePreference.DARK,
                        onClick = { onTheme(ThemePreference.DARK) },
                    )
                }
            }
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                SectionTitle(stringResource(R.string.connection_setup))
                ConnectionCard(contentPadding = PaddingValues(1.dp)) {
                    SettingRow(
                        title = stringResource(R.string.usb_cable),
                        description = stringResource(R.string.settings_usb_description),
                        icon = R.drawable.ic_xia_usb,
                        onClick = { onSetupTransport(SetupTransport.USB) },
                    )
                    XiaDivider()
                    SettingRow(
                        title = stringResource(R.string.wifi),
                        description = stringResource(R.string.settings_wifi_description),
                        icon = R.drawable.ic_xia_wifi,
                        onClick = { onSetupTransport(SetupTransport.WIFI) },
                    )
                    XiaDivider()
                    SettingRow(
                        title = stringResource(R.string.troubleshooting),
                        description = stringResource(R.string.troubleshooting_description),
                        icon = R.drawable.ic_xia_alert,
                        onClick = onTroubleshoot,
                        modifier = Modifier.focusRequester(troubleshootingFocus),
                    )
                }
            }
            if (pairedPcs.isNotEmpty()) {
                Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                    SectionTitle(stringResource(R.string.paired_pcs_section))
                    ConnectionCard(contentPadding = PaddingValues(12.dp)) {
                        pairedPcs.forEachIndexed { index, pc ->
                            if (index > 0) XiaDivider()
                            Row(
                                modifier = Modifier.fillMaxWidth(),
                                verticalAlignment = Alignment.CenterVertically,
                            ) {
                                Column(Modifier.weight(1f)) {
                                    Text(pc.pcName, style = MaterialTheme.typography.labelLarge)
                                    Text(
                                        if (pc.remembered) {
                                            stringResource(R.string.paired_pc_trusted, pc.shortFingerprint)
                                        } else {
                                            stringResource(R.string.paired_pc_session_only, pc.shortFingerprint)
                                        },
                                        color = LocalXiaColors.current.muted,
                                        style = MaterialTheme.typography.bodySmall,
                                    )
                                }
                                XiaButton(
                                    stringResource(R.string.forget_pc),
                                    { onForgetPc(pc.pcId) },
                                    variant = ButtonVariant.GHOST,
                                )
                            }
                        }
                        if (pairedPcs.size > 1) {
                            XiaDivider()
                            XiaButton(
                                stringResource(R.string.forget_all_pcs),
                                onForgetAll,
                                Modifier.fillMaxWidth(),
                                variant = ButtonVariant.DESTRUCTIVE,
                            )
                        }
                    }
                }
            }
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                SectionTitle(stringResource(R.string.advanced_mode_section))
                ConnectionCard(contentPadding = PaddingValues(12.dp)) {
                    ToggleOptionRow(
                        title = stringResource(R.string.advanced_adb_title),
                        description = stringResource(R.string.advanced_adb_detail),
                        checked = advancedAdbMode,
                        onCheckedChange = onAdvancedAdbMode,
                    )
                }
            }
        }
    }
}

@Composable
private fun SectionTitle(title: String) {
    Text(title, Modifier.semantics { heading() }, style = MaterialTheme.typography.titleSmall)
}
