package works.dreamteam.xiascreen

import kotlinx.serialization.json.Json
import kotlinx.serialization.json.jsonObject
import org.junit.Assert.assertEquals
import org.junit.Assert.assertFalse
import org.junit.Assert.assertTrue
import org.junit.Test

class StreamControlsTest {
    private fun controls(transport: SetupTransport, width: Int, height: Int) =
        Json.parseToJsonElement(
            """{
                "sourceWidth":$width, "sourceHeight":$height, "autoSize":1920, "autoFps":60,
                "quality":"auto", "fps":0, "change":"ready",
                "qualities":["auto","native","720","1080","1440","2160"],
                "rates":[24,30,60,90,120,144]
            }""",
        ).jsonObject.parseControls(transport)

    @Test
    fun nativeUsesThePhoneAndPresetsKeepItsAspectRatio() {
        val tall = controls(SetupTransport.USB, 1080, 2436)
        assertEquals(1080 to 2436, tall.target(VideoQuality.NATIVE))
        assertEquals(720 to 1624, tall.target(VideoQuality.HD))
        assertEquals(1080 to 2436, tall.target(VideoQuality.FHD))
        assertEquals(851 to 1920, tall.target(VideoQuality.AUTO))
        assertEquals(listOf(VideoQuality.AUTO, VideoQuality.NATIVE, VideoQuality.HD, VideoQuality.FHD), tall.qualities)
        val small = controls(SetupTransport.USB, 1600, 720)
        assertFalse(small.allows(StreamSelection(VideoQuality.FHD)))
        assertEquals(1600 to 720, small.target(VideoQuality.AUTO))
    }

    @Test
    fun capsDependOnTheCurrentResolutionAndChosenRate() {
        val controls = controls(SetupTransport.USB, 3840, 2160)
        fun supported(width: Int, height: Int, rate: Int) = (width <= 1920 && height <= 1080) || rate <= 30
        val atNative = controls.copy(selected = StreamSelection(VideoQuality.NATIVE)).supportedBy(::supported)
        assertEquals(listOf(24, 30), atNative.rates)
        assertFalse(atNative.allows(StreamSelection(VideoQuality.NATIVE, 60)))
        val atHd = controls.copy(selected = StreamSelection(VideoQuality.HD, 120)).supportedBy(::supported)
        assertTrue(atHd.allows(StreamSelection(VideoQuality.HD, 144)))
        assertTrue(atHd.allows(StreamSelection(VideoQuality.FHD, 120)))
        assertFalse(atHd.allows(StreamSelection(VideoQuality.FHD, 144)))
        assertFalse(atHd.allows(StreamSelection(VideoQuality.UHD, 120)))
        assertFalse(atHd.allows(StreamSelection(VideoQuality.NATIVE, 120)))
        assertTrue(atHd.allows(StreamSelection(VideoQuality.HD, 0)))
    }

    @Test
    fun ultraHdRequiresUsbAndACapableEncoder() {
        val usb = controls(SetupTransport.USB, 2160, 3840)
        val wifi = controls(SetupTransport.WIFI, 2160, 3840)
        assertTrue(usb.allows(StreamSelection(VideoQuality.UHD)))
        assertTrue(usb.allows(StreamSelection(VideoQuality.NATIVE)))
        assertTrue(usb.allows(StreamSelection(VideoQuality.QHD)))
        assertFalse(wifi.allows(StreamSelection(VideoQuality.UHD)))
        // Native on a 4K display cannot bypass the USB-only 4K rule over Wi-Fi.
        assertFalse(wifi.allows(StreamSelection(VideoQuality.NATIVE)))
        assertTrue(wifi.qualities.contains(VideoQuality.QHD))
        assertTrue(wifi.allows(StreamSelection(VideoQuality.FHD)))
        val unavailable = usb.supportedBy { _, _, _ -> false }
        assertEquals(listOf(VideoQuality.AUTO), unavailable.qualities)
        assertTrue(unavailable.rates.isEmpty())
    }

    @Test
    fun twoKRequiresBothBandAndSignalRegardlessOfWhichPickerIsUsedFirst() {
        val source = controls(SetupTransport.WIFI, 1440, 3200)
        fun filtered(link: WifiLink, selected: StreamSelection) =
            source.copy(wifi = link, selected = selected).supportedBy { _, _, _ -> true }
        val qhd = StreamSelection(VideoQuality.QHD, 60)
        val full = StreamSelection(VideoQuality.FHD, 60)
        val slow = WifiLink(2437, 6, -50, 200) // Strong Wi-Fi 6 on 2.4 GHz (still blocked for 2K 60!)
        val good5 = WifiLink(5180, 5, -68, 72) // Good (non-strong) 5 GHz (still blocked for 2K 60!)
        val fast = WifiLink(5180, 5, -54, 180)
        for (link in listOf(slow, good5, fast.copy(rssi = -80), fast.copy(txMbps = 12), WifiLink())) {
            assertFalse(filtered(link, full).allows(qhd))
            assertFalse(filtered(link, full).allows(StreamSelection(VideoQuality.NATIVE, 60)))
            assertFalse(filtered(link, qhd.copy(fps = 30)).allows(qhd))
        }
        for (link in listOf(fast, fast.copy(frequency = 6145, generation = 7))) {
            assertTrue(filtered(link, full).allows(qhd))
            assertTrue(filtered(link, qhd.copy(fps = 30)).allows(qhd))
        }
        // USB (wifi == null) remains independent of Wi-Fi band and signal rules.
        val usb = controls(SetupTransport.USB, 1440, 3200)
        assertTrue(usb.copy(selected = full).supportedBy { _, _, _ -> true }.allows(qhd))
        assertTrue(usb.copy(selected = qhd.copy(fps = 30)).supportedBy { _, _, _ -> true }.allows(qhd))
    }

    @Test
    fun poorFairAndUnknownLinksOfferSafePairsAndPreventTrappingOrAutoBypass() {
        val base = controls(SetupTransport.WIFI, 1440, 3200).copy(
            qualities = listOf(
                VideoQuality.AUTO, VideoQuality.NATIVE, VideoQuality.LOW,
                VideoQuality.SD, VideoQuality.HD, VideoQuality.FHD, VideoQuality.QHD,
            ),
            autoSize = 0,
            autoFps = 0,
        )
        // Poor Wi-Fi: 360p and 480p available even when current selection is stuck at 2K 60.
        val poor = base.copy(
            selected = StreamSelection(VideoQuality.QHD, 60),
            wifi = WifiLink(5180, 6, -82, 130),
        ).supportedBy { _, _, _ -> true }
        assertTrue(poor.allows(StreamSelection(VideoQuality.LOW, 24)))
        assertTrue(poor.allows(StreamSelection(VideoQuality.LOW, 30)))
        assertTrue(poor.allows(StreamSelection(VideoQuality.SD, 30)))
        assertFalse(poor.allows(StreamSelection(VideoQuality.HD, 30)))
        assertFalse(poor.allows(StreamSelection(VideoQuality.HD, 60)))
        assertFalse(poor.allows(StreamSelection(VideoQuality.AUTO, 0)))
        assertFalse(poor.withinLink(poor.selected))

        // Fair Wi-Fi: 360p, 480p and 720p @ 30 fps available.
        val fair = base.copy(
            selected = StreamSelection(VideoQuality.QHD, 60),
            wifi = WifiLink(2437, 4, -72, 36),
        ).supportedBy { _, _, _ -> true }
        assertEquals(LinkGrade.FAIR, fair.wifi?.grade)
        assertEquals(WifiBand.GHZ_24, fair.wifi?.band)
        assertTrue(fair.allows(StreamSelection(VideoQuality.LOW, 24)))
        assertTrue(fair.allows(StreamSelection(VideoQuality.SD, 30)))
        assertTrue(fair.allows(StreamSelection(VideoQuality.HD, 30)))
        assertFalse(fair.allows(StreamSelection(VideoQuality.FHD, 30)))
        assertFalse(fair.allows(StreamSelection(VideoQuality.HD, 60)))

        // Unknown Wi-Fi telemetry stays unknown and conservatively limits to 480p @ 30 fps.
        assertEquals(LinkGrade.UNKNOWN, WifiLink().grade)
        assertEquals(WifiBand.UNKNOWN, WifiLink().band)
        val unknown = base.copy(
            selected = StreamSelection(VideoQuality.FHD, 60),
            wifi = WifiLink(),
        ).supportedBy { _, _, _ -> true }
        assertTrue(unknown.allows(StreamSelection(VideoQuality.LOW, 24)))
        assertTrue(unknown.allows(StreamSelection(VideoQuality.SD, 30)))
        assertFalse(unknown.allows(StreamSelection(VideoQuality.HD, 30)))

        // Fresh link recheck at application time rejects a choice if signal degraded since picker opened.
        val strongBefore = base.copy(
            selected = StreamSelection(VideoQuality.FHD, 60),
            wifi = WifiLink(5180, 6, -52, 240),
        ).supportedBy { _, _, _ -> true }
        assertTrue(strongBefore.allows(StreamSelection(VideoQuality.QHD, 60)))
        assertFalse(
            strongBefore.allowsWithFreshLink(
                StreamSelection(VideoQuality.QHD, 60),
                WifiLink(2437, 6, -52, 240),
            ),
        )
        assertFalse(
            strongBefore.allowsWithFreshLink(
                StreamSelection(VideoQuality.QHD, 60),
                WifiLink(5180, 6, -80, 12),
            ),
        )
    }

    @Test
    fun downshiftFromCustomFpsWorksAcrossBothPickersOnLinkDegradation() {
        val base = controls(SetupTransport.WIFI, 1440, 3200).copy(
            qualities = listOf(
                VideoQuality.AUTO, VideoQuality.NATIVE, VideoQuality.LOW,
                VideoQuality.SD, VideoQuality.HD, VideoQuality.FHD, VideoQuality.QHD,
            ),
            rates = listOf(24, 30, 45, 60, 90, 120, 144),
            autoSize = 1920,
            autoFps = 60,
        )

        // Streaming at custom 90 fps or 120 fps on Strong 5 GHz, then link drops to Fair (max 720p @ 30) or Poor (max 480p @ 30).
        val degradedFrom90Fair = base.copy(
            selected = StreamSelection(VideoQuality.FHD, 90),
            wifi = WifiLink(2437, 5, -72, 36),
        ).supportedBy { _, _, _ -> true }
        assertFalse(degradedFrom90Fair.withinLink(degradedFrom90Fair.selected))
        assertTrue(degradedFrom90Fair.alternatives.isNotEmpty())
        assertTrue(degradedFrom90Fair.allows(StreamSelection(VideoQuality.HD, 30)))
        assertTrue(degradedFrom90Fair.allows(StreamSelection(VideoQuality.SD, 30)))
        assertTrue(degradedFrom90Fair.allows(StreamSelection(VideoQuality.LOW, 24)))
        assertFalse(degradedFrom90Fair.allows(StreamSelection(VideoQuality.FHD, 30)))

        val degradedFrom120Poor = base.copy(
            selected = StreamSelection(VideoQuality.QHD, 120),
            wifi = WifiLink(5180, 6, -82, 10),
        ).supportedBy { _, _, _ -> true }
        assertFalse(degradedFrom120Poor.withinLink(degradedFrom120Poor.selected))
        assertTrue(degradedFrom120Poor.allows(StreamSelection(VideoQuality.SD, 30)))
        assertTrue(degradedFrom120Poor.allows(StreamSelection(VideoQuality.LOW, 24)))
        assertFalse(degradedFrom120Poor.allows(StreamSelection(VideoQuality.HD, 30)))

        // Non-standard display refresh rates (e.g. 25/50 only) still generate safe fallback alternatives.
        val nonStandard = base.copy(
            selected = StreamSelection(VideoQuality.FHD, 50),
            rates = listOf(25, 50),
            wifi = WifiLink(5180, 6, -82, 10),
        ).supportedBy { _, _, _ -> true }
        assertTrue(nonStandard.alternatives.contains(StreamSelection(VideoQuality.SD, 25)))
        assertTrue(nonStandard.allows(StreamSelection(VideoQuality.SD, 25)))

        // Live Wi-Fi degradation via withUpdatedWifi immediately strips newly disallowed tiers from pickers & alternatives.
        val strong = base.copy(
            selected = StreamSelection(VideoQuality.FHD, 60),
            wifi = WifiLink(5180, 6, -52, 240),
        ).supportedBy { _, _, _ -> true }
        assertTrue(strong.alternatives.contains(StreamSelection(VideoQuality.QHD, 60)))
        val dropped = strong.withUpdatedWifi(WifiLink(2437, 4, -78, 12))
        assertFalse(dropped.qualities.contains(VideoQuality.QHD))
        assertFalse(dropped.alternatives.contains(StreamSelection(VideoQuality.QHD, 60)))
        assertFalse(dropped.alternatives.contains(StreamSelection(VideoQuality.FHD, 60)))
        assertTrue(dropped.alternatives.contains(StreamSelection(VideoQuality.SD, 30)))
    }

    @Test
    fun autoTargetHonorsRealDeviceEncoderCapsAndWifiCeilings() {
        // Capable encoder on strong 5 GHz Wi-Fi picks 1080p @ 60fps.
        val (size1, fps1) = works.dreamteam.xiascreen.direct.DirectSessionBridge.computeAutoTarget(
            sourceWidth = 1440,
            sourceHeight = 3200,
            isWifi = true,
            wifi = WifiLink(5180, 6, -52, 240),
            maxSizeCeiling = 0,
            maxFpsCeiling = 0,
            supports = { _, _, _ -> true },
        )
        assertEquals(60, fps1)
        assertTrue(size1 in 2300..2400)

        // Device whose hardware encoder only supports <= 720p @ 60fps steps Auto down to 720p @ 60fps.
        val (size2, fps2) = works.dreamteam.xiascreen.direct.DirectSessionBridge.computeAutoTarget(
            sourceWidth = 1080,
            sourceHeight = 2400,
            isWifi = true,
            wifi = WifiLink(5180, 6, -52, 240),
            maxSizeCeiling = 0,
            maxFpsCeiling = 0,
            supports = { w, h, f -> minOf(w, h) <= 720 && f <= 60 },
        )
        assertEquals(60, fps2)
        assertEquals(1600, size2)

        // Poor Wi-Fi forces Auto to <= 480p @ 30fps even if hardware encoder supports 4K @ 60.
        val (size3, fps3) = works.dreamteam.xiascreen.direct.DirectSessionBridge.computeAutoTarget(
            sourceWidth = 1080,
            sourceHeight = 1920,
            isWifi = true,
            wifi = WifiLink(2437, 4, -84, 8),
            maxSizeCeiling = 0,
            maxFpsCeiling = 0,
            supports = { _, _, _ -> true },
        )
        assertEquals(30, fps3)
        assertTrue(size3 <= 854)

        // USB honors PC maxSizeCeiling & maxFpsCeiling independently of Wi-Fi.
        val (size4, fps4) = works.dreamteam.xiascreen.direct.DirectSessionBridge.computeAutoTarget(
            sourceWidth = 1080,
            sourceHeight = 1920,
            isWifi = false,
            wifi = null,
            maxSizeCeiling = 1280,
            maxFpsCeiling = 30,
            supports = { _, _, _ -> true },
        )
        assertEquals(30, fps4)
        assertEquals(1280, size4)
    }
}
