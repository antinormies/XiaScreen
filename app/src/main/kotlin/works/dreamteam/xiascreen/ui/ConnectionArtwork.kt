package works.dreamteam.xiascreen.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.runtime.Composable
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.drawWithCache
import androidx.compose.ui.geometry.CornerRadius
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.StrokeCap
import androidx.compose.ui.graphics.StrokeJoin
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.withTransform
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.unit.dp
import works.dreamteam.xiascreen.SetupTransport

@Composable
internal fun ConnectionArtwork(transport: SetupTransport, checking: Boolean = false) {
    val colors = LocalXiaColors.current
    Box(
        Modifier.fillMaxWidth().height(136.dp)
            .background(colors.subtle, XiaCardShape)
            .border(1.dp, colors.border, XiaCardShape)
            .drawWithCache {
                val scale = minOf(size.width / 356f, size.height / 136f, 1.12f * density)
                val backdrop = PathParser().parsePathString(
                    "M20 42h17m-17 30h26m-22 30h23m252 -65h31m-27 30h33m-36 32h26M29 27v82m296 -82v82",
                ).toPath()
                val deviceDetails = PathParser().parsePathString(
                    "M98 33h8m-8 53h8M252 54h16m-16 5h11m-65 8h.01m-52 0h.01",
                ).toPath()
                val pcStand = PathParser().parsePathString("M260 85v11m-12 0h24").toPath()
                val check = PathParser().parsePathString("M94 60l5 5 10 -10").toPath()
                val wire = PathParser().parsePathString(
                    "M102 95v9a10 10 0 0 0 10 10h87a10 10 0 0 0 10 -10v-7a8 8 0 0 1 8 -8h16",
                ).toPath()
                val wifi = PathParser().parsePathString(
                    "M162 61a15 15 0 0 1 20 0m-16 4a9 9 0 0 1 12 0m-8 4a3 3 0 0 1 4 0m-2 3h.01",
                ).toPath()
                val waiting = PathParser().parsePathString("M164 109a5 5 0 0 1 5 5").toPath()
                val dashed = androidx.compose.ui.graphics.PathEffect.dashPathEffect(floatArrayOf(2f, 6f))
                val stroke = Stroke(width = 1.65f, cap = StrokeCap.Round, join = StrokeJoin.Round)
                onDrawBehind {
                    withTransform({
                        translate((size.width - 356f * scale) / 2f, (size.height - 130f * scale) / 2f)
                        scale(scale, scale, pivot = Offset.Zero)
                    }) {
                        drawPath(backdrop, colors.artworkLine, style = stroke)
                        drawCircle(colors.artworkHalo, radius = 42f, center = Offset(101f, 60f))
                        drawCircle(colors.artworkHalo, radius = 49f, center = Offset(260f, 60f))
                        drawDeviceFrame(80f, 27f, 44f, 65f, 8f, colors.surface, colors.muted, stroke)
                        drawDeviceFrame(86f, 39f, 32f, 40f, 3f, colors.subtle, colors.artworkDetail, stroke)
                        drawDeviceFrame(219f, 31f, 82f, 54f, 6f, colors.surface, colors.muted, stroke)
                        drawDeviceFrame(225f, 37f, 70f, 38f, 2f, colors.subtle, colors.artworkDetail, stroke)
                        drawPath(pcStand, colors.muted, style = stroke)
                        drawPath(deviceDetails, colors.artworkDetail, style = stroke)
                        drawPath(check, colors.success, style = stroke)
                        if (transport == SetupTransport.WIFI) {
                            drawLine(colors.artworkDetail, Offset(125f, 67f), Offset(218f, 67f),
                                strokeWidth = 1.5f, pathEffect = dashed)
                            drawCircle(colors.successSurface, radius = 18f, center = Offset(172f, 63f))
                            drawPath(wifi, colors.success, style = stroke)
                        } else {
                            drawPath(wire, colors.success, style = stroke)
                            drawDeviceFrame(95f, 92f, 14f, 4f, 0f, colors.successSurface, colors.success, stroke)
                            drawDeviceFrame(233f, 85f, 8f, 8f, 0f, colors.successSurface, colors.success, stroke)
                            if (checking) {
                                drawCircle(colors.surface, radius = 9f, center = Offset(164f, 114f))
                                drawCircle(colors.success, radius = 9f, center = Offset(164f, 114f), style = stroke)
                                drawPath(waiting, colors.success, style = stroke)
                            }
                        }
                    }
                }
            },
    )
}

private fun DrawScope.drawDeviceFrame(
    x: Float,
    y: Float,
    width: Float,
    height: Float,
    radius: Float,
    fill: Color,
    outline: Color,
    stroke: Stroke,
) {
    val origin = Offset(x, y)
    val bounds = Size(width, height)
    val corners = CornerRadius(radius)
    drawRoundRect(fill, origin, bounds, corners)
    drawRoundRect(outline, origin, bounds, corners, style = stroke)
}
