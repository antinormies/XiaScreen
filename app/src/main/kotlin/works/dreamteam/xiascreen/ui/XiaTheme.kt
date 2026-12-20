package works.dreamteam.xiascreen.ui

import android.app.Activity
import android.content.Context
import android.content.ContextWrapper
import androidx.compose.foundation.isSystemInDarkTheme
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.remember
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalView
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.view.WindowCompat
import works.dreamteam.xiascreen.ThemePreference

@Immutable
internal data class XiaColors(
    val background: Color,
    val foreground: Color,
    val surface: Color,
    val muted: Color,
    val quiet: Color,
    val border: Color,
    val subtle: Color,
    val disabled: Color,
    val primary: Color,
    val onPrimary: Color,
    val focus: Color,
    val success: Color,
    val successSurface: Color,
    val successBorder: Color,
    val warning: Color,
    val warningSurface: Color,
    val warningBorder: Color,
    val destructive: Color,
    val onDestructive: Color,
    val artworkLine: Color,
    val artworkHalo: Color,
    val artworkDetail: Color,
)

private val lightColors = XiaColors(
    background = Color(0xFFFAFAFA),
    foreground = Color(0xFF18181B),
    surface = Color.White,
    muted = Color(0xFF52525B),
    quiet = Color(0xFF62626C),
    border = Color(0xFFE4E4E7),
    subtle = Color(0xFFF4F4F5),
    disabled = Color(0xFFE9E9ED),
    primary = Color(0xFF18181B),
    onPrimary = Color.White,
    focus = Color(0xFF52525B),
    success = Color(0xFF047857),
    successSurface = Color(0xFFE9F7EF),
    successBorder = Color(0xFFCBE8DB),
    warning = Color(0xFF92400E),
    warningSurface = Color(0xFFFFF6E5),
    warningBorder = Color(0xFFF1D7AE),
    destructive = Color(0xFFB91C1C),
    onDestructive = Color.White,
    artworkLine = Color(0xFFDEDEE3),
    artworkHalo = Color(0xFFEDEDF0),
    artworkDetail = Color(0xFFB4B4BC),
)

private val darkColors = XiaColors(
    background = Color(0xFF101012),
    foreground = Color(0xFFFAFAFA),
    surface = Color(0xFF18181B),
    muted = Color(0xFFB0B0B9),
    quiet = Color(0xFFA3A3AE),
    border = Color(0xFF303036),
    subtle = Color(0xFF222227),
    disabled = Color(0xFF28282E),
    primary = Color(0xFFFAFAFA),
    onPrimary = Color(0xFF18181B),
    focus = Color(0xFFA1A1AA),
    success = Color(0xFF6EE7B7),
    successSurface = Color(0xFF142C24),
    successBorder = Color(0xFF214839),
    warning = Color(0xFFF8BD76),
    warningSurface = Color(0xFF312217),
    warningBorder = Color(0xFF593A23),
    destructive = Color(0xFFFCA5A5),
    onDestructive = Color(0xFF450A0A),
    artworkLine = Color(0xFF34343A),
    artworkHalo = Color(0xFF29292E),
    artworkDetail = Color(0xFF71717A),
)

private val XiaTypography = Typography(
    headlineSmall = TextStyle(
        fontSize = 24.sp,
        lineHeight = 29.sp,
        letterSpacing = (-0.55).sp,
        fontWeight = FontWeight.Bold,
    ),
    titleLarge = TextStyle(
        fontSize = 19.sp,
        lineHeight = 24.sp,
        letterSpacing = (-0.3).sp,
        fontWeight = FontWeight.Bold,
    ),
    titleSmall = TextStyle(
        fontSize = 15.sp,
        lineHeight = 20.sp,
        fontWeight = FontWeight.Bold,
    ),
    bodyLarge = TextStyle(fontSize = 16.sp, lineHeight = 24.sp),
    bodyMedium = TextStyle(fontSize = 13.sp, lineHeight = 19.sp),
    bodySmall = TextStyle(fontSize = 12.sp, lineHeight = 17.sp),
    labelLarge = TextStyle(
        fontSize = 14.sp,
        lineHeight = 18.sp,
        fontWeight = FontWeight.SemiBold,
    ),
    labelSmall = TextStyle(
        fontSize = 11.sp,
        lineHeight = 15.sp,
        fontWeight = FontWeight.SemiBold,
    ),
)

internal val XiaControlShape = RoundedCornerShape(8.dp)
internal val XiaCardShape = RoundedCornerShape(12.dp)
internal val XiaContentWidth = 520.dp
internal val LocalXiaColors = staticCompositionLocalOf { lightColors }

@Composable
internal fun XiaTheme(preference: ThemePreference, content: @Composable () -> Unit) {
    val dark = when (preference) {
        ThemePreference.SYSTEM -> isSystemInDarkTheme()
        ThemePreference.LIGHT -> false
        ThemePreference.DARK -> true
    }
    val colors = if (dark) darkColors else lightColors
    val scheme = remember(colors) {
        val base = if (dark) darkColorScheme() else lightColorScheme()
        base.copy(
            primary = colors.primary,
            onPrimary = colors.onPrimary,
            secondary = colors.muted,
            secondaryContainer = colors.subtle,
            onSecondaryContainer = colors.foreground,
            background = colors.background,
            onBackground = colors.foreground,
            surface = colors.surface,
            onSurface = colors.foreground,
            surfaceVariant = colors.subtle,
            onSurfaceVariant = colors.muted,
            error = colors.destructive,
            onError = colors.onDestructive,
            outline = colors.focus,
            outlineVariant = colors.border,
            scrim = Color.Black,
        )
    }

    CompositionLocalProvider(LocalXiaColors provides colors) {
        MaterialTheme(colorScheme = scheme, typography = XiaTypography, content = content)
    }
}

@Composable
internal fun XiaSystemBars(lightBackground: Boolean) {
    val view = LocalView.current
    val window = remember(view) { view.context.findActivity()?.window }
    SideEffect {
        if (!view.isInEditMode && window != null) {
            WindowCompat.getInsetsController(window, view).apply {
                isAppearanceLightStatusBars = lightBackground
                isAppearanceLightNavigationBars = lightBackground
            }
        }
    }
}

private tailrec fun Context.findActivity(): Activity? = when (this) {
    is Activity -> this
    is ContextWrapper -> baseContext.findActivity()
    else -> null
}
