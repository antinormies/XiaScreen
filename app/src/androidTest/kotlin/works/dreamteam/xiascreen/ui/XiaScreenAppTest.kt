package works.dreamteam.xiascreen.ui

import android.view.KeyEvent
import androidx.activity.ComponentActivity
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import androidx.compose.ui.semantics.SemanticsProperties
import androidx.compose.ui.test.DeviceConfigurationOverride
import androidx.compose.ui.test.FontScale
import androidx.compose.ui.test.ForcedSize
import androidx.compose.ui.test.LayoutDirection
import androidx.compose.ui.test.SemanticsMatcher
import androidx.compose.ui.test.assert
import androidx.compose.ui.test.assertHeightIsAtLeast
import androidx.compose.ui.test.assertIsDisplayed
import androidx.compose.ui.test.assertIsNotEnabled
import androidx.compose.ui.test.assertIsNotSelected
import androidx.compose.ui.test.assertIsSelected
import androidx.compose.ui.test.hasAnyAncestor
import androidx.compose.ui.test.hasClickAction
import androidx.compose.ui.test.hasText
import androidx.compose.ui.test.junit4.StateRestorationTester
import androidx.compose.ui.test.junit4.createAndroidComposeRule
import androidx.compose.ui.test.onNodeWithContentDescription
import androidx.compose.ui.test.onNodeWithText
import androidx.compose.ui.test.performClick
import androidx.compose.ui.test.performScrollTo
import androidx.compose.ui.test.then
import androidx.compose.ui.unit.DpSize
import androidx.compose.ui.unit.LayoutDirection
import androidx.compose.ui.unit.dp
import androidx.test.ext.junit.runners.AndroidJUnit4
import androidx.test.platform.app.InstrumentationRegistry
import java.text.NumberFormat
import org.junit.Assert.assertEquals
import org.junit.Rule
import org.junit.Test
import org.junit.runner.RunWith
import works.dreamteam.xiascreen.CompanionUiState
import works.dreamteam.xiascreen.ConnectionIssue
import works.dreamteam.xiascreen.ConnectionState
import works.dreamteam.xiascreen.ControlChange
import works.dreamteam.xiascreen.DisconnectError
import works.dreamteam.xiascreen.FpsSample
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.SetupTransport
import works.dreamteam.xiascreen.StreamControls
import works.dreamteam.xiascreen.StreamMetrics
import works.dreamteam.xiascreen.StreamSelection
import works.dreamteam.xiascreen.VideoQuality
import works.dreamteam.xiascreen.ThemePreference
import works.dreamteam.xiascreen.WifiLink
import works.dreamteam.xiascreen.XiaScreenAction
import works.dreamteam.xiascreen.direct.PairedPc

@RunWith(AndroidJUnit4::class)
class XiaScreenAppTest {
    @get:Rule
    val compose = createAndroidComposeRule<ComponentActivity>()

    private var state by mutableStateOf(CompanionUiState())

    private fun update(action: XiaScreenAction) {
        state = when (action) {
            is XiaScreenAction.ChangeStream -> state.copy(controls = state.controls?.copy(selected = action.selection))
            is XiaScreenAction.SelectTheme -> state.copy(themePreference = action.theme)
            is XiaScreenAction.SelectTransport -> state.copy(setupTransport = action.transport)
            XiaScreenAction.Retry -> state.copy(
                isChecking = true,
                disconnectedByUser = false,
                disconnectedTransport = null,
                disconnectError = null,
            )
            XiaScreenAction.Disconnect -> state.copy(isDisconnecting = true, disconnectError = null)
            is XiaScreenAction.PairWithInvitation -> state
            XiaScreenAction.CancelPairing -> state
            is XiaScreenAction.SelectPairedPc -> state.copy(selectedPcId = action.pcId)
            is XiaScreenAction.ForgetPc -> state.copy(pairedPcs = state.pairedPcs.filterNot { it.pcId == action.pcId })
            XiaScreenAction.ForgetAllPcs -> state.copy(pairedPcs = emptyList(), selectedPcId = null)
            is XiaScreenAction.SetIncludeAudio -> state.copy(includeAudio = action.enabled)
            is XiaScreenAction.SetUsbNetworkFallback -> state.copy(allowUsbNetworkFallback = action.enabled)
            is XiaScreenAction.SetAdvancedAdbMode -> state.copy(advancedAdbMode = action.enabled)
            XiaScreenAction.StopDirectShare -> state.copy(directActive = false, disconnectedByUser = true)
        }
    }

    @Test
    fun setupShowsOnlySelectedGuideAndTroubleshootingCanStartCheck() {
        compose.setContent { XiaScreenApp(state, ::update) }
        text(R.string.usb_setup_title).assertIsDisplayed()
        action(R.string.usb_cable).assertIsSelected().assertHeightIsAtLeast(48.dp)
        text(R.string.usb_step_debug).performScrollTo().assertIsDisplayed()
        text(R.string.wifi_step_switch).assertDoesNotExist()
        action(R.string.wifi).performScrollTo().assertIsNotSelected().performClick()
        text(R.string.wifi_setup_title).performScrollTo().assertIsDisplayed()
        text(R.string.wifi_step_switch).performScrollTo().assertIsDisplayed()
        text(R.string.usb_step_debug).assertDoesNotExist()

        action(R.string.troubleshooting).performScrollTo().performClick()
        text(R.string.troubleshooting_wifi_title).performScrollTo().assertIsDisplayed()
        compose.onNode(
            hasText(resource(R.string.check_connection)) and hasClickAction() and
                hasAnyAncestor(SemanticsMatcher.keyIsDefined(SemanticsProperties.PaneTitle)),
        ).performScrollTo().performClick()

        text(R.string.checking_title).assertIsDisplayed()
        action(R.string.checking_busy).assertIsNotEnabled()
        pressBack()
        text(R.string.wifi_setup_title).performScrollTo().assertIsDisplayed()
        action(R.string.wifi).performScrollTo().assertIsSelected()
        text(R.string.usb_step_debug).assertDoesNotExist()
    }

    @Test
    fun explicitWifiCheckWaitsForWirelessFramesThenFollowsHandoffs() {
        val restoration = StateRestorationTester(compose)
        restoration.setContent { XiaScreenApp(state, ::update) }
        action(R.string.wifi).performClick()
        action(R.string.check_connection).performScrollTo().performClick()
        compose.runOnIdle { state = liveState() }
        text(R.string.waiting_wifi).assertIsDisplayed()
        text(R.string.wrong_usb).assertIsDisplayed()
        text(R.string.streaming_title).assertDoesNotExist()
        restoration.emulateSavedInstanceStateRestore()
        text(R.string.waiting_wifi).assertIsDisplayed()
        compose.runOnIdle {
            state = CompanionUiState(connectionState = ConnectionState.CONNECTING, observedTransport = SetupTransport.WIFI)
        }
        text(R.string.waiting_title).assertIsDisplayed()
        compose.runOnIdle { state = liveState().copy(observedTransport = SetupTransport.WIFI) }
        text(R.string.streaming_title).assertIsDisplayed()
        compose.runOnIdle { state = liveState() }
        text(R.string.streaming_title).assertIsDisplayed()
    }

    @Test
    fun explicitUsbCheckCanOpenExistingWifiStream() {
        compose.setContent { XiaScreenApp(state, ::update) }
        action(R.string.check_connection).performScrollTo().performClick()
        compose.runOnIdle { state = liveState().copy(observedTransport = SetupTransport.WIFI) }
        text(R.string.waiting_usb).assertIsDisplayed()
        text(R.string.wrong_wifi).assertIsDisplayed()
        action(R.string.view_current).performScrollTo().performClick()
        text(R.string.streaming_title).assertIsDisplayed()
    }

    @Test
    fun livePickersPreserveTheOtherSettingAndOfferOnlySupportedValues() {
        state = liveState().copy(controls = StreamControls(
            1080, 2436, 1920, 60, StreamSelection(VideoQuality.HD, 30),
            listOf(VideoQuality.AUTO, VideoQuality.NATIVE, VideoQuality.HD, VideoQuality.FHD),
            listOf(24, 30, 60, 90), ControlChange.READY,
        ))
        compose.setContent { XiaScreenApp(state, ::update) }
        action(R.string.video_quality).performScrollTo().performClick()
        text(R.string.choice_uhd).assertDoesNotExist()
        text(R.string.choice_qhd).assertDoesNotExist()
        val native = compose.activity.getString(R.string.choice_dimensions, resource(R.string.choice_native), 1080, 2436)
        compose.onNodeWithText(native).performScrollTo().performClick()
        compose.runOnIdle { assertEquals(StreamSelection(VideoQuality.NATIVE, 30), state.controls?.selected) }
        action(R.string.frame_rate).performScrollTo().performClick()
        compose.onNodeWithText(compose.activity.getString(R.string.choice_fps, 120)).assertDoesNotExist()
        compose.onNodeWithText(compose.activity.getString(R.string.choice_fps, 90)).performScrollTo().performClick()
        compose.runOnIdle { assertEquals(StreamSelection(VideoQuality.NATIVE, 90), state.controls?.selected) }
        compose.runOnIdle { state = state.copy(updating = true) }
        action(R.string.video_quality).assertIsNotEnabled()
        action(R.string.frame_rate).assertIsNotEnabled()
    }

    @Test
    fun failedCheckClearsMeasurementsAndRetryCanReachLive() {
        compose.setContent { XiaScreenApp(state, ::update) }
        action(R.string.check_connection).performScrollTo().performClick()
        text(R.string.checking_title).assertIsDisplayed()
        compose.runOnIdle {
            state = state.copy(issue = ConnectionIssue.TIMEOUT, isChecking = false)
        }
        text(R.string.connection_unreachable_title).assertIsDisplayed()
        text(R.string.connection_timeout_description).assertIsDisplayed()
        text(R.string.metric_resolution).assert(
            SemanticsMatcher.expectValue(SemanticsProperties.StateDescription, resource(R.string.status_unavailable)),
        )
        action(R.string.retry_connection).performScrollTo().performClick()
        action(R.string.checking_busy).assertIsNotEnabled()
        compose.runOnIdle { state = liveState() }

        text(R.string.streaming_title).assertIsDisplayed()
        text(R.string.metric_video_codec).assert(hasText(resource(R.string.codec_h264)))
        text(R.string.metric_audio_codec).assert(hasText(resource(R.string.disabled_value)))
        text(R.string.metric_resolution).assert(hasText(compose.activity.getString(R.string.resolution_value, 1920, 1080)))
    }

    @Test
    fun diagnosticsUsesReceivedSamplesAndBackLeavesStreamOpen() {
        state = liveState()
        compose.setContent { XiaScreenApp(state, ::update) }
        compose.onNodeWithText(decimal(59.9)).assertIsDisplayed()
        compose.onNodeWithText(compose.activity.resources.getQuantityString(R.plurals.seconds_ago, 12, 12)).assertIsDisplayed()
        action(R.string.view_diagnostics).performScrollTo().performClick()
        text(R.string.stream_diagnostics).assertIsDisplayed()
        text(R.string.video_frames_received).assert(hasText(integer(7188)))
        text(R.string.audio_packets_received).assert(hasText(integer(0)))

        compose.runOnIdle {
            state = state.copy(metrics = state.metrics?.copy(incomingFps = 0.0, videoFrames = 7201))
        }
        text(R.string.incoming_video_rate).assert(hasText(compose.activity.getString(R.string.fps_value, decimal(0.0))))
        text(R.string.video_frames_received).assert(hasText(integer(7201)))

        pressBack()
        text(R.string.stream_diagnostics).assertDoesNotExist()
        text(R.string.streaming_title).assertIsDisplayed()
        action(R.string.view_diagnostics).performScrollTo().performClick()
        action(R.string.done).performScrollTo().performClick()
        text(R.string.stream_diagnostics).assertDoesNotExist()
        text(R.string.streaming_title).assertIsDisplayed()
    }

    @Test
    fun dialogKeepsReadingStateAndShowsUnavailableAfterDisconnect() {
        state = liveState(metrics = liveMetrics.copy(incomingFps = null, fpsHistory = emptyList()))
        compose.setContent { XiaScreenApp(state, ::update) }
        text(R.string.graph_unavailable).assertIsDisplayed()
        action(R.string.view_diagnostics).performScrollTo().performClick()
        text(R.string.incoming_video_rate).assert(
            SemanticsMatcher.expectValue(SemanticsProperties.StateDescription, resource(R.string.status_unavailable)),
        )
        compose.runOnIdle {
            state = CompanionUiState(
                connectionState = ConnectionState.RECONNECTING,
                issue = ConnectionIssue.UNREACHABLE,
            )
        }
        text(R.string.stream_diagnostics_unavailable).assertIsDisplayed()
        text(R.string.video_frames_received).assert(
            SemanticsMatcher.expectValue(SemanticsProperties.StateDescription, resource(R.string.status_unavailable)),
        )
        pressBack()
        text(R.string.connection_lost_title).assertIsDisplayed()
    }

    @Test
    fun preferencesRemainOpenAcrossRestorationAndThemeCanBeChanged() {
        val restoration = StateRestorationTester(compose)
        restoration.setContent { XiaScreenApp(state, ::update) }
        compose.onNodeWithContentDescription(resource(R.string.settings)).performClick()
        action(R.string.theme_system).assertIsSelected()
        action(R.string.theme_dark).performClick().assertIsSelected()
        restoration.emulateSavedInstanceStateRestore()
        text(R.string.preferences).assertIsDisplayed()
        action(R.string.theme_dark).assertIsSelected()
        action(R.string.theme_light).performClick().assertIsSelected()
        action(R.string.theme_dark).assertIsNotSelected()

        pressBack()
        text(R.string.usb_setup_title).assertIsDisplayed()
    }

    @Test
    fun resumedStatusShowsCheckingBeforeDecidingThatConnectionWasLost() {
        state = liveState()
        compose.setContent { XiaScreenApp(state, ::update) }
        text(R.string.streaming_title).assertIsDisplayed()
        compose.runOnIdle { state = CompanionUiState() }
        text(R.string.connection_lost_title).assertDoesNotExist()
        text(R.string.checking_title).assertIsDisplayed()
        compose.runOnIdle { state = CompanionUiState(issue = ConnectionIssue.UNREACHABLE) }
        text(R.string.connection_lost_title).assertIsDisplayed()
    }

    @Test
    fun recoveryAfterChangingSetupMethodUsesNewSelection() {
        state = liveState()
        compose.setContent { XiaScreenApp(state, ::update) }
        action(R.string.connection_settings).performScrollTo().performClick()
        action(R.string.wifi).performScrollTo().performClick()
        text(R.string.wifi_setup_title).assertIsDisplayed()
        action(R.string.check_connection).performScrollTo().performClick()
        compose.runOnIdle {
            state = CompanionUiState(setupTransport = SetupTransport.WIFI, issue = ConnectionIssue.UNREACHABLE)
        }
        text(R.string.recovery_wifi_title).assertIsDisplayed()
        text(R.string.recovery_usb_title).assertDoesNotExist()
    }

    @Test
    fun streamDisconnectShowsBusyErrorAndDisconnectedReconnectGuide() {
        state = liveState()
        compose.setContent { XiaScreenApp(state, ::update) }

        action(R.string.disconnect).performScrollTo().assertHeightIsAtLeast(48.dp).performClick()
        action(R.string.disconnecting_busy).assertIsNotEnabled()

        compose.runOnIdle {
            state = state.copy(isDisconnecting = false, disconnectError = DisconnectError.UNSUPPORTED)
        }
        text(R.string.disconnect_failed_title).assertIsDisplayed()
        text(R.string.disconnect_unsupported_description).assertIsDisplayed()

        compose.runOnIdle {
            state = CompanionUiState(
                connectionState = ConnectionState.IDLE,
                disconnectedByUser = true,
                disconnectedTransport = SetupTransport.WIFI,
            )
        }
        text(R.string.disconnected_title).assertIsDisplayed()
        text(R.string.reconnect_guide_title).assertIsDisplayed()
        text(R.string.reconnect_wifi_description).assertIsDisplayed()
        text(R.string.check_connection).assertDoesNotExist()
        text(R.string.connection_lost_title).assertDoesNotExist()
        action(R.string.back_to_setup).performScrollTo().performClick()
        text(R.string.usb_setup_title).assertIsDisplayed()
    }

    @Test
    fun wifiSetupShowsLiveWifiCardPairedPcAndManualPairingSheet() {
        val sampleFp = "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef"
        state = CompanionUiState(
            setupTransport = SetupTransport.WIFI,
            liveWifi = WifiLink(frequency = 5180, generation = 6, rssi = -56, txMbps = 240),
            pairedPcs = listOf(PairedPc("pc-1", "Linux Workstation", "192.168.1.9", 18766, sampleFp, "tok", true)),
            selectedPcId = "pc-1",
        )
        compose.setContent { XiaScreenApp(state, ::update) }
        text(R.string.wifi_quality).performScrollTo().assertIsDisplayed()
        text(R.string.wifi_strong).assertIsDisplayed()
        compose.onNodeWithText("Linux Workstation").performScrollTo().assertIsDisplayed()
        action(R.string.start_sharing).performScrollTo().assertIsDisplayed()
        action(R.string.enter_code_manually).performScrollTo().performClick()
        text(R.string.manual_pairing_title).assertIsDisplayed()
    }

    @Test
    fun narrowRtlWindowWithLargeTextKeepsControlsReachable() {
        compose.setContent {
            DeviceConfigurationOverride(
                DeviceConfigurationOverride.ForcedSize(DpSize(280.dp, 470.dp)) then
                    DeviceConfigurationOverride.FontScale(2f) then
                    DeviceConfigurationOverride.LayoutDirection(LayoutDirection.Rtl),
            ) {
                XiaScreenApp(state, ::update)
            }
        }
        text(R.string.usb_setup_title).assert(SemanticsMatcher.keyIsDefined(SemanticsProperties.Heading))
        action(R.string.wifi).performScrollTo().assertHeightIsAtLeast(48.dp).performClick()
        action(R.string.wifi).performScrollTo().assertIsSelected()
        action(R.string.check_connection).performScrollTo().assertIsDisplayed().assertHeightIsAtLeast(48.dp)
        action(R.string.troubleshooting).performScrollTo().assertIsDisplayed()
    }

    private fun integer(value: Long): String =
        NumberFormat.getIntegerInstance(compose.activity.resources.configuration.locales[0]).format(value)

    private fun decimal(value: Double): String =
        NumberFormat.getNumberInstance(compose.activity.resources.configuration.locales[0]).apply {
            minimumFractionDigits = 1
            maximumFractionDigits = 1
        }.format(value)

    private fun resource(id: Int) = compose.activity.getString(id)
    private fun text(id: Int) = compose.onNodeWithText(resource(id))
    private fun action(id: Int) = compose.onNode(hasText(resource(id)) and hasClickAction())

    private fun pressBack() {
        InstrumentationRegistry.getInstrumentation().sendKeyDownUpSync(KeyEvent.KEYCODE_BACK)
        compose.waitForIdle()
    }

    private fun liveState(metrics: StreamMetrics = liveMetrics) = CompanionUiState(
        connectionState = ConnectionState.STREAMING,
        observedTransport = SetupTransport.USB,
        metrics = metrics,
    )

    private companion object {
        val liveMetrics = StreamMetrics(
            width = 1920,
            height = 1080,
            incomingFps = 59.9,
            fpsHistory = List(13) { FpsSample(it * 1_000L, 59.9 - (it % 4) * 0.1) },
            videoCodec = "h264",
            audioCodec = "disabled",
            videoFrames = 7188,
            videoBytes = 122_400_000,
            audioPackets = 0,
            audioBytes = 0,
            clients = 1,
        )
    }
}
