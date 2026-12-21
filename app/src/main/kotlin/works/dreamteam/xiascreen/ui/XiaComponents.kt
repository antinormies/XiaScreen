package works.dreamteam.xiascreen.ui

import androidx.annotation.DrawableRes
import androidx.annotation.StringRes
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.interaction.MutableInteractionSource
import androidx.compose.foundation.interaction.collectIsFocusedAsState
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.selection.selectable
import androidx.compose.foundation.selection.selectableGroup
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.HorizontalDivider
import androidx.compose.material3.Icon
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.ProvideTextStyle
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.remember
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.semantics.LiveRegionMode
import androidx.compose.ui.semantics.Role
import androidx.compose.ui.semantics.clearAndSetSemantics
import androidx.compose.ui.semantics.contentDescription
import androidx.compose.ui.semantics.heading
import androidx.compose.ui.semantics.liveRegion
import androidx.compose.ui.semantics.semantics
import androidx.compose.ui.semantics.stateDescription
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import works.dreamteam.xiascreen.R
import works.dreamteam.xiascreen.SetupTransport

internal enum class ButtonVariant { PRIMARY, SECONDARY, OUTLINE, GHOST, DESTRUCTIVE }
internal enum class StatusTone { NEUTRAL, SUCCESS, WARNING }

@Composable
internal fun XiaIcon(@DrawableRes icon: Int, size: Dp = 20.dp, tint: Color = Color.Unspecified) {
    if (tint == Color.Unspecified) {
        Icon(painterResource(icon), contentDescription = null, modifier = Modifier.size(size))
    } else {
        Icon(painterResource(icon), contentDescription = null, modifier = Modifier.size(size), tint = tint)
    }
}

@Composable
internal fun XiaButton(
    label: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    variant: ButtonVariant = ButtonVariant.PRIMARY,
    @DrawableRes icon: Int? = null,
    trailingIcon: Boolean = false,
    enabled: Boolean = true,
    busy: Boolean = false,
) {
    val colors = LocalXiaColors.current
    val interaction = remember { MutableInteractionSource() }
    val focused by interaction.collectIsFocusedAsState()
    val (background, foreground) = when (variant) {
        ButtonVariant.PRIMARY -> colors.primary to colors.onPrimary
        ButtonVariant.SECONDARY -> colors.subtle to colors.foreground
        ButtonVariant.OUTLINE -> colors.surface to colors.foreground
        ButtonVariant.GHOST -> Color.Transparent to colors.muted
        ButtonVariant.DESTRUCTIVE -> colors.destructive to colors.onDestructive
    }
    Button(
        onClick = onClick,
        modifier = modifier.defaultMinSize(minWidth = 48.dp, minHeight = 48.dp),
        enabled = enabled && !busy,
        shape = XiaControlShape,
        colors = ButtonDefaults.buttonColors(
            containerColor = background,
            contentColor = foreground,
            disabledContainerColor = colors.disabled,
            disabledContentColor = colors.quiet,
        ),
        border = when {
            focused -> BorderStroke(2.dp, colors.focus)
            variant == ButtonVariant.OUTLINE -> BorderStroke(1.dp, colors.border)
            else -> null
        },
        contentPadding = PaddingValues(horizontal = 12.dp, vertical = 8.dp),
        interactionSource = interaction,
    ) {
        Row(
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (busy) {
                CircularProgressIndicator(
                    modifier = Modifier.size(16.dp).clearAndSetSemantics { },
                    color = colors.quiet,
                    strokeWidth = 1.5.dp,
                )
            } else if (icon != null && !trailingIcon) {
                XiaIcon(icon, 18.dp)
            }
            Text(label, modifier = Modifier.weight(1f, fill = false),
                textAlign = TextAlign.Center, style = MaterialTheme.typography.labelLarge)
            if (icon != null && trailingIcon && !busy) XiaIcon(icon, 18.dp)
        }
    }
}

@Composable
internal fun XiaIconButton(
    @DrawableRes icon: Int,
    label: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    outlined: Boolean = false,
) {
    val colors = LocalXiaColors.current
    val interaction = remember { MutableInteractionSource() }
    val focused by interaction.collectIsFocusedAsState()
    Box(
        modifier = modifier
            .size(48.dp)
            .clip(XiaControlShape)
            .background(if (outlined) colors.subtle else Color.Transparent)
            .border(
                if (focused) 2.dp else 1.dp,
                when {
                    focused -> colors.focus
                    outlined -> colors.border
                    else -> Color.Transparent
                },
                XiaControlShape,
            )
            .clickable(interactionSource = interaction, indication = androidx.compose.material3.ripple(),
                role = Role.Button, onClick = onClick)
            .semantics { contentDescription = label },
        contentAlignment = Alignment.Center,
    ) {
        XiaIcon(icon, tint = colors.foreground)
    }
}

@Composable
internal fun ConnectionCard(
    modifier: Modifier = Modifier,
    contentPadding: PaddingValues = PaddingValues(16.dp),
    heading: (@Composable () -> Unit)? = null,
    actions: (@Composable () -> Unit)? = null,
    content: @Composable ColumnScope.() -> Unit,
) {
    val colors = LocalXiaColors.current
    Surface(
        modifier = modifier.fillMaxWidth(),
        shape = XiaCardShape,
        color = colors.surface,
        contentColor = colors.foreground,
        border = BorderStroke(1.dp, colors.border),
    ) {
        Column(Modifier.padding(contentPadding)) {
            if (heading != null) heading()
            content()
            if (actions != null) actions()
        }
    }
}

@Composable
internal fun CardHeading(
    title: String,
    modifier: Modifier = Modifier,
    @DrawableRes icon: Int? = null,
    status: (@Composable () -> Unit)? = null,
) {
    val colors = LocalXiaColors.current
    FlowRow(
        modifier = modifier.fillMaxWidth(),
        horizontalArrangement = Arrangement.SpaceBetween,
        verticalArrangement = Arrangement.spacedBy(4.dp),
    ) {
        Row(
            modifier = Modifier.padding(end = 8.dp).align(Alignment.CenterVertically),
            horizontalArrangement = Arrangement.spacedBy(8.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (icon != null) XiaIcon(icon, size = 16.dp, tint = colors.success)
            Text(title, Modifier.semantics { heading() }, style = MaterialTheme.typography.titleSmall)
        }
        if (status != null) {
            Box(Modifier.align(Alignment.CenterVertically)) { status() }
        }
    }
}

@Composable
internal fun StatusBadge(
    label: String,
    tone: StatusTone,
    @DrawableRes icon: Int? = null,
) {
    val colors = LocalXiaColors.current
    val (foreground, background, border) = when (tone) {
        StatusTone.NEUTRAL -> Triple(colors.muted, colors.subtle, colors.border)
        StatusTone.SUCCESS -> Triple(colors.success, colors.successSurface, colors.successBorder)
        StatusTone.WARNING -> Triple(colors.warning, colors.warningSurface, colors.warningBorder)
    }
    Row(
        modifier = Modifier
            .background(background, CircleShape)
            .border(1.dp, border, CircleShape)
            .defaultMinSize(minHeight = 26.dp)
            .padding(horizontal = 8.dp, vertical = 3.dp)
            .semantics(mergeDescendants = true) { liveRegion = LiveRegionMode.Polite },
        horizontalArrangement = Arrangement.spacedBy(5.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        when {
            icon != null -> XiaIcon(icon, 12.dp, foreground)
            tone == StatusTone.NEUTRAL -> CircularProgressIndicator(
                Modifier.size(12.dp).clearAndSetSemantics { }, color = foreground, strokeWidth = 1.dp,
            )
            else -> Box(Modifier.size(6.dp).background(foreground, CircleShape))
        }
        Text(label, color = foreground, style = MaterialTheme.typography.labelSmall)
    }
}

@Composable
internal fun MetricRow(
    label: String,
    value: String?,
    modifier: Modifier = Modifier,
    @DrawableRes icon: Int? = null,
    minHeight: Dp = 38.dp,
) {
    val colors = LocalXiaColors.current
    val unavailable = stringResource(R.string.status_unavailable)
    Row(
        modifier = modifier
            .fillMaxWidth()
            .defaultMinSize(minHeight = minHeight)
            .padding(vertical = 7.dp)
            .semantics(mergeDescendants = true) {
                if (value == null) stateDescription = unavailable
            },
        horizontalArrangement = Arrangement.spacedBy(8.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Text(label, Modifier.weight(1.2f), color = colors.muted, style = MaterialTheme.typography.bodyMedium)
        Row(
            modifier = Modifier.weight(1f),
            horizontalArrangement = Arrangement.spacedBy(4.dp, Alignment.End),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (icon != null) XiaIcon(icon, 15.dp, colors.muted)
            Text(
                value ?: stringResource(R.string.unavailable_value),
                modifier = Modifier.weight(1f, fill = false),
                style = MaterialTheme.typography.bodyMedium.copy(
                    fontWeight = androidx.compose.ui.text.font.FontWeight.SemiBold,
                    fontFeatureSettings = "tnum",
                    textAlign = TextAlign.End,
                ),
            )
        }
    }
}

@Composable
internal fun XiaDivider() {
    HorizontalDivider(color = LocalXiaColors.current.border)
}

@Composable
internal fun TransportSelector(selected: SetupTransport, onSelect: (SetupTransport) -> Unit) {
    val colors = LocalXiaColors.current
    val description = stringResource(R.string.setup_method)
    BoxWithConstraints(
        Modifier.fillMaxWidth()
            .background(colors.subtle, XiaCardShape)
            .border(1.dp, colors.border, XiaCardShape)
            .padding(4.dp)
            .selectableGroup()
            .semantics { contentDescription = description },
    ) {
        val stacked = maxWidth < 284.dp || LocalDensity.current.fontScale >= 1.65f
        if (stacked) {
            Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
                SetupTransport.entries.forEach { transport ->
                    TransportOption(transport, transport == selected, { onSelect(transport) }, Modifier.fillMaxWidth())
                }
            }
        } else {
            Row(horizontalArrangement = Arrangement.spacedBy(4.dp)) {
                SetupTransport.entries.forEach { transport ->
                    TransportOption(transport, transport == selected, { onSelect(transport) }, Modifier.weight(1f))
                }
            }
        }
    }
}

@Composable
private fun TransportOption(
    transport: SetupTransport,
    selected: Boolean,
    onClick: () -> Unit,
    modifier: Modifier,
) {
    val colors = LocalXiaColors.current
    val interaction = remember { MutableInteractionSource() }
    val focused by interaction.collectIsFocusedAsState()
    val foreground = if (selected) colors.foreground else colors.muted
    Row(
        modifier = modifier
            .defaultMinSize(minHeight = 48.dp)
            .clip(XiaControlShape)
            .background(if (selected) colors.surface else Color.Transparent)
            .border(
                if (focused) 2.dp else 1.dp,
                when {
                    focused -> colors.focus
                    selected -> colors.border
                    else -> Color.Transparent
                },
                XiaControlShape,
            )
            .selectable(selected = selected, role = Role.RadioButton, onClick = onClick,
                interactionSource = interaction, indication = androidx.compose.material3.ripple())
            .padding(horizontal = 8.dp, vertical = 8.dp),
        horizontalArrangement = Arrangement.spacedBy(6.dp, Alignment.CenterHorizontally),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        XiaIcon(transport.icon, 18.dp, foreground)
        Text(stringResource(transport.label), Modifier.weight(1f, fill = false),
            color = foreground, style = MaterialTheme.typography.labelLarge)
    }
}

@Composable
internal fun SettingRow(
    title: String,
    @DrawableRes icon: Int,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    description: String? = null,
    selected: Boolean? = null,
    enabled: Boolean = true,
) {
    val colors = LocalXiaColors.current
    val interaction = remember { MutableInteractionSource() }
    val focused by interaction.collectIsFocusedAsState()
    val interactionModifier = if (selected != null) {
        Modifier.selectable(enabled = enabled, selected = selected, role = Role.RadioButton, onClick = onClick,
            interactionSource = interaction, indication = androidx.compose.material3.ripple())
    } else {
        Modifier.clickable(enabled = enabled, role = Role.Button, onClick = onClick,
            interactionSource = interaction, indication = androidx.compose.material3.ripple())
    }
    Row(
        modifier = modifier.fillMaxWidth()
            .defaultMinSize(minHeight = 52.dp)
            .clip(XiaControlShape)
            .border(2.dp, if (focused) colors.focus else Color.Transparent, XiaControlShape)
            .then(interactionModifier)
            .padding(horizontal = 12.dp, vertical = 8.dp),
        horizontalArrangement = Arrangement.spacedBy(12.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        XiaIcon(icon, tint = colors.muted)
        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(2.dp)) {
            Text(title, style = MaterialTheme.typography.labelLarge)
            if (description != null) {
                Text(description, color = colors.muted, style = MaterialTheme.typography.bodySmall)
            }
        }
        if (selected != null) {
            Box(
                Modifier.size(19.dp).border(1.dp, if (selected) colors.foreground else colors.quiet, CircleShape),
                contentAlignment = Alignment.Center,
            ) {
                if (selected) Box(Modifier.size(9.dp).background(colors.foreground, CircleShape))
            }
        } else {
            XiaIcon(R.drawable.ic_xia_chevron, 16.dp, colors.muted)
        }
    }
}

@Composable
internal fun InlineAlert(
    title: String,
    description: String,
    tone: StatusTone = StatusTone.WARNING,
    action: (@Composable () -> Unit)? = null,
) {
    val colors = LocalXiaColors.current
    val warning = tone == StatusTone.WARNING
    val foreground = if (warning) colors.warning else colors.muted
    Surface(
        shape = XiaCardShape,
        color = if (warning) colors.warningSurface else colors.subtle,
        contentColor = foreground,
        border = BorderStroke(1.dp, if (warning) colors.warningBorder else colors.border),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth().padding(14.dp),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            XiaIcon(if (warning) R.drawable.ic_xia_alert else R.drawable.ic_xia_info)
            Column(verticalArrangement = Arrangement.spacedBy(3.dp)) {
                Text(title, style = MaterialTheme.typography.labelLarge)
                ProvideTextStyle(MaterialTheme.typography.bodyMedium) { Text(description) }
                if (action != null) action()
            }
        }
    }
}

@get:StringRes
internal val SetupTransport.label: Int
    get() = when (this) {
        SetupTransport.USB -> R.string.usb_cable
        SetupTransport.WIFI -> R.string.wifi
    }

@get:DrawableRes
internal val SetupTransport.icon: Int
    get() = when (this) {
        SetupTransport.USB -> R.drawable.ic_xia_usb
        SetupTransport.WIFI -> R.drawable.ic_xia_wifi
    }
