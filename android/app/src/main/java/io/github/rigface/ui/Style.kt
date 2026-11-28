package io.github.rigface.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.defaultMinSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.BasicText
import androidx.compose.foundation.text.TextAutoSize
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.Immutable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.graphics.Brush
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.TextUnit
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import kotlin.math.ceil

/** 0xRRGGBB, as in the desktop's style.css. */
fun hex(rgb: Int, alpha: Float = 1f) = Color(rgb or (0xff shl 24)).copy(alpha = alpha)

/** The panel's colours: those of the desktop's style.css. */
object Colors {
    val panel = hex(0x1b1d21)
    val screen = hex(0x04060a)
    val caption = hex(0x77818e)
    val dim = hex(0x8f99a6)
    val text = hex(0xdfe6ee)
    val edge = hex(0x0b0c0f)
}

/** Material's colours, for the RADIO sheet: the panel's greys and the blue of its lit keys. */
val SheetColors = darkColorScheme(
    primary = hex(0x3b8be6), onPrimary = Color.White,
    surface = hex(0x23262b), onSurface = Colors.text, onSurfaceVariant = Colors.dim,
    surfaceVariant = hex(0x3b4049), outline = hex(0x5a626e), error = hex(0xff8a7a),
)

/**
 * A size in the panel's own units, whatever font size the user has chosen
 * for Android: the panel is an instrument, and its lettering is fitted to
 * its keys.
 */
@Composable
fun Dp.asText(): TextUnit = with(LocalDensity.current) { toSp() }

/** Text at `size`, on one line unless `lines` allows more; with `shrink`, made smaller (to 60 %) to fit. */
@Composable
fun Label(
    text: String,
    size: Dp,
    color: Color,
    modifier: Modifier = Modifier,
    weight: FontWeight = FontWeight.Bold,
    mono: Boolean = false,
    spacing: Dp = 0.dp,
    align: TextAlign = TextAlign.Start,
    shrink: Boolean = false,
    lines: Int = 1,
) {
    val style = TextStyle(
        color = color, fontSize = size.asText(), fontWeight = weight, textAlign = align,
        fontFamily = if (mono) FontFamily.Monospace else FontFamily.Default,
        letterSpacing = if (spacing > 0.dp) spacing.asText() else TextUnit.Unspecified,
    )
    BasicText(
        text, modifier, style, maxLines = lines, softWrap = lines > 1, overflow = TextOverflow.Ellipsis,
        autoSize = if (shrink) TextAutoSize.StepBased((size * 0.6f).asText(), size.asText(), 0.5.sp) else null,
    )
}

enum class KeyKind { Normal, Transmit, Tune, Transverter }

/**
 * A front panel key: one line, or a small caption over a value (the FUNC keys).
 *
 * Two keys that look the same are equal, whatever their actions, so that a
 * key is composed again only when it changes on screen (the panel's state
 * changes with every step of the dial). An action must therefore depend on
 * nothing but what its key shows and where it is.
 */
@Immutable
class KeySpec(
    val label: String,
    val cap: String? = null,
    val on: Boolean = false,
    val kind: KeyKind = KeyKind.Normal,
    val enabled: Boolean = true,
    val action: () -> Unit,
) {
    override fun equals(other: Any?) = other is KeySpec && label == other.label && cap == other.cap
        && on == other.on && kind == other.kind && enabled == other.enabled

    override fun hashCode() = ((((label.hashCode() * 31) + cap.hashCode()) * 31 + on.hashCode()) * 31
        + kind.hashCode()) * 31 + enabled.hashCode()
}

@Composable
fun Key(spec: KeySpec, modifier: Modifier = Modifier) {
    val big = spec.kind == KeyKind.Transmit || spec.kind == KeyKind.Tune
    val colors = when {
        !spec.on -> listOf(hex(0x3b4049), hex(0x2a2e35))
        spec.kind == KeyKind.Transmit -> listOf(hex(0xf04040), hex(0xb01818))
        spec.kind == KeyKind.Tune -> listOf(hex(0xf0a020), hex(0xb87008))
        else -> listOf(hex(0x3b8be6), hex(0x1d5fb0))
    }
    val shape = RoundedCornerShape(5.dp)
    Column(
        modifier
            .alpha(if (spec.enabled) 1f else 0.4f)
            .defaultMinSize(minHeight = if (big) 48.dp else 40.dp)
            .clip(shape)
            .background(Brush.verticalGradient(colors))
            .border(1.dp, Colors.edge, shape)
            // not for the keyboard's focus (as on the desktop): Enter or Space on
            // a hardware keyboard must never press TRANSMIT because it was last touched
            .focusProperties { canFocus = false }
            .clickable(enabled = spec.enabled, onClick = spec.action)
            .padding(horizontal = 4.dp),
        verticalArrangement = Arrangement.Center,
        horizontalAlignment = Alignment.CenterHorizontally,
    ) {
        if (spec.cap != null) {
            Label(spec.cap, 9.dp, if (spec.on) hex(0xcfe2fa) else hex(0x8d98a6), spacing = 1.dp, shrink = true)
        }
        Label(
            spec.label, if (big) 15.dp else if (spec.cap == null) 14.dp else 13.dp,
            if (spec.on) Color.White else if (spec.kind == KeyKind.Transverter) hex(0xffc36a) else Colors.text,
            shrink = true,
        )
    }
}

@Composable
fun Key(label: String, modifier: Modifier = Modifier, on: Boolean = false, action: () -> Unit) =
    Key(KeySpec(label, on = on, action = action), modifier)

private val CAPTION_W = 46.dp
private val GAP = 4.dp

@Composable
fun RowCaption(text: String) {
    Label(text, 10.dp, Colors.caption, Modifier.width(CAPTION_W), FontWeight.ExtraBold, spacing = 1.dp)
}

/**
 * Keys behind their caption ("BAND", "MODE"...): in one row where they fit
 * at `minWidth` each, else in as few equal rows as it takes (a phone).
 */
@Composable
fun KeyRows(caption: String, keys: List<KeySpec>, minWidth: Dp = 44.dp) {
    if (keys.isEmpty()) return
    BoxWithConstraints(Modifier.fillMaxWidth()) {
        val fit = ((maxWidth - CAPTION_W) / (minWidth + GAP)).toInt().coerceAtLeast(1)
        val rows = ceil(keys.size / fit.toFloat()).toInt()
        val each = ceil(keys.size / rows.toFloat()).toInt()
        Column(verticalArrangement = Arrangement.spacedBy(GAP)) {
            keys.chunked(each).forEachIndexed { i, row ->
                Row(horizontalArrangement = Arrangement.spacedBy(GAP), verticalAlignment = Alignment.CenterVertically) {
                    RowCaption(if (i == 0) caption else "")
                    row.forEach { Key(it, Modifier.weight(1f)) }
                    repeat(each - row.size) { Spacer(Modifier.weight(1f)) }
                }
            }
        }
    }
}

enum class BadgeKind { Plain, Rx, Tx, Mode, Warn, Off }

/** A status badge along the top of the screen. */
@Composable
fun Badge(text: String, kind: BadgeKind = BadgeKind.Plain) {
    val back = when (kind) {
        BadgeKind.Plain -> hex(0x18202b)
        BadgeKind.Rx -> hex(0x0e7a3a)
        BadgeKind.Tx -> hex(0xd21f1f)
        BadgeKind.Mode -> hex(0x1f5fbf)
        BadgeKind.Warn -> hex(0xc27500)
        BadgeKind.Off -> hex(0x10141b)
    }
    val fore = when (kind) {
        BadgeKind.Plain -> hex(0x9fb6d4)
        BadgeKind.Off -> hex(0x3d4756)
        else -> Color.White
    }
    Box(Modifier.clip(RoundedCornerShape(3.dp)).background(back).padding(horizontal = 9.dp, vertical = 2.dp)) {
        Label(text, 12.dp, fore)
    }
}
