package io.github.rigface.ui

import android.graphics.Paint
import android.graphics.Typeface
import androidx.compose.foundation.Canvas
import androidx.compose.runtime.Composable
import androidx.compose.runtime.remember
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.geometry.Size
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.drawscope.DrawScope
import androidx.compose.ui.graphics.nativeCanvas
import androidx.compose.ui.graphics.toArgb
import io.github.rigface.MeterState
import io.github.rigface.Panel
import kotlin.math.max
import kotlin.math.min
import kotlin.math.roundToInt

private const val SEGMENTS = 48
private val cyan = Color(0.45f, 0.85f, 1.0f)
private val red = Color(1.0f, 0.25f, 0.2f)
private val amber = Color(1.0f, 0.72f, 0.2f)
private val green = Color(0.35f, 0.9f, 0.5f)
private val pale = Color(0.85f, 0.9f, 0.96f)
private val caption = Color(0.95f, 0.4f, 0.35f)
private val reading = Color(0.8f, 0.86f, 0.93f)

/**
 * Segmented S-meter. While transmitting it shows power out, or for a transmit
 * signal made here (HPSDR) the drive and ALC bars.
 */
@Composable
fun MeterView(modifier: Modifier = Modifier) {
    val s = Panel.meters
    val paint = remember {
        Paint(Paint.ANTI_ALIAS_FLAG).apply { typeface = Typeface.create(Typeface.MONOSPACE, Typeface.BOLD) }
    }
    Canvas(modifier) {
        val draw = Meter(this, paint)
        if (s.tx && s.driving) draw.drive(s) else draw.meter(s)
    }
}

/** One drawing of the meter. Lengths are in dp, as the iPad's are in points. */
private class Meter(val scope: DrawScope, val paint: Paint) {
    val dp = scope.density
    val w = scope.size.width / dp
    val h = scope.size.height / dp

    /** Text with its foot at y: starting at x (align LEFT), centred on it, or ending there. */
    fun label(text: String, x: Float, y: Float, colour: Color, size: Float = 10f, align: Paint.Align = Paint.Align.CENTER) {
        paint.color = colour.toArgb()
        paint.textSize = size * dp
        paint.textAlign = align
        scope.drawContext.canvas.nativeCanvas.drawText(text, x * dp, y * dp - paint.fontMetrics.descent, paint)
    }

    fun bar(x0: Float, y: Float, span: Float, height: Float, fraction: Double, colour: (Double) -> Color) {
        val sw = span / SEGMENTS
        for (i in 0 until SEGMENTS) {
            val pos = (i + 0.5) / SEGMENTS
            val c = colour(pos)
            scope.drawRect(
                if (pos <= fraction) c else c.copy(alpha = 0.2f),
                Offset((x0 + i * sw) * dp, y * dp), Size((sw - 1.5f) * dp, height * dp),
            )
        }
    }

    /** The S-meter, or PO while transmitting. */
    fun meter(s: MeterState) {
        val x0 = 26f
        val x1 = w - 8
        val span = x1 - x0
        val barY = h * 0.42f
        val barH = h * 0.22f
        val split: Double
        val fraction: Double
        if (s.tx) {
            fraction = s.po.coerceIn(0.0, 1.0)
            split = 2.0
            label("PO", 2f, barY + barH, caption, align = Paint.Align.LEFT)
            for (pct in listOf(0, 25, 50, 75, 100)) {
                label(
                    if (pct == 100) "100%" else "$pct", x0 + span * pct / 100, barY - 4, caption,
                    align = if (pct == 100) Paint.Align.RIGHT else Paint.Align.CENTER,
                )
            }
        } else {
            fraction = s.sFraction
            split = 0.6
            label("S", 6f, barY + barH, pale, align = Paint.Align.LEFT)
            for (unit in listOf(1, 3, 5, 7, 9)) {
                label("$unit", x0 + span * 0.6f * unit / 9, barY - 4, pale)
            }
            for (over in listOf(20, 40, 60)) {
                label(
                    "+$over", x0 + span * (0.6f + 0.4f * over / 60), barY - 4, red,
                    align = if (over == 60) Paint.Align.RIGHT else Paint.Align.CENTER,
                )
            }
        }
        bar(x0, barY, span, barH, fraction) { pos -> if (pos > split || s.tx) red else cyan }
        // the scale line under the bar
        val lineY = (barY + barH + 3.5f) * dp
        val mid = (x0 + span * min(split, 1.0).toFloat()) * dp
        scope.drawLine(pale, Offset(x0 * dp, lineY), Offset(mid, lineY), 1.5f * dp)
        if (split < 1) {
            scope.drawLine(red, Offset(mid, lineY), Offset(x1 * dp, lineY), 1.5f * dp)
        }
        if (s.tx) {
            label(s.poText, x1, h - 2, reading, 12f, Paint.Align.RIGHT)
        } else {
            label(s.sText, x0, h - 2, reading, 12f, Paint.Align.LEFT)
            label("${s.dbm.roundToInt()} dBm", x1, h - 2, Color(0.5f, 0.56f, 0.63f), 12f, Paint.Align.RIGHT)
        }
    }

    /** DRV above, ALC below: amber from 80 % drive, red from 95 %; ALC red from 6 dB. */
    fun drive(s: MeterState) {
        val x0 = 30f
        val x1 = w - 8
        val span = x1 - x0
        val barH = max(8f, h * 0.15f)
        val y1 = h * 0.06f
        val y2 = h * 0.44f
        bar(x0, y1, span, barH, s.drv.coerceIn(0.0, 1.0)) { pos -> if (pos > 0.95) red else if (pos > 0.8) amber else cyan }
        if (s.drvPeak > 0.005) {           // the held peak: a bright tick
            scope.drawRect(
                Color.White, Offset((x0 + span * min(1.0, s.drvPeak).toFloat() - 1) * dp, (y1 - 1) * dp),
                Size(2 * dp, (barH + 2) * dp),
            )
        }
        bar(x0, y2, span, barH, (s.alcDb / 20).coerceIn(0.0, 1.0)) { pos -> if (pos > 0.3) red else if (pos > 0.15) amber else green }
        label("DRV", 1f, y1 + barH, caption, align = Paint.Align.LEFT)
        label("ALC", 1f, y2 + barH, caption, align = Paint.Align.LEFT)
        val heavy = s.alcDb > 6
        val hot = s.drvPeak > 0.95
        val text = "DRV ${(s.drvPeak * 100).roundToInt()}%  ALC ${s.alcDb.roundToInt()} dB" +
            if (heavy) "  MIC HOT" else if (hot) "  FULL DRIVE" else ""
        label(text, 1f, h - 1, if (heavy || hot) Color(1.0f, 0.45f, 0.35f) else reading, 11f, Paint.Align.LEFT)
    }
}
