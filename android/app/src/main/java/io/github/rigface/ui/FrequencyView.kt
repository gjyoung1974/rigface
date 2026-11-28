package io.github.rigface.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.gestures.detectTapGestures
import androidx.compose.foundation.gestures.detectVerticalDragGestures
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.runtime.Composable
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.pointer.pointerInput
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.min
import androidx.compose.ui.window.Dialog

/**
 * The big frequency readout. Tap the top or bottom half of a digit to step
 * it up or down; drag up or down on a digit to spin it.
 *
 * @param entry a frequency being typed
 * @param tune by so many Hz
 */
@Composable
fun FrequencyView(hz: Long, entry: String?, tx: Boolean, modifier: Modifier = Modifier, tune: (Long) -> Unit) {
    BoxWithConstraints(modifier, contentAlignment = Alignment.CenterEnd) {
        // at least 8 digits (10 MHz), more above 99.999.999 Hz (transverters)
        val digits = hz.coerceIn(0, 99_999_999_999).toString().padStart(8, '0')
        val nd = digits.length
        val ndots = (nd - 1) / 3
        val size = min(maxHeight * 0.9f, (maxWidth - 8.dp) / (0.64f * nd + 0.30f * ndots + 0.08f))
        val lead = digits.indexOfFirst { it != '0' }.let { if (it < 0) nd - 1 else it }
        val colour = if (tx) Color(1.0f, 0.45f, 0.4f) else Color(0.96f, 0.98f, 1.0f)
        if (entry != null) {
            Label("${entry}_", size, Color(1.0f, 0.75f, 0.1f), mono = true, shrink = true)
            return@BoxWithConstraints
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            var place = 1L
            repeat(nd - 1) { place *= 10 }
            for (i in 0 until nd) {
                // the last three digits are a little dimmer, as on a rig
                Digit(
                    if (i >= lead || i == nd - 1) digits[i] else ' ', size,
                    colour.copy(alpha = if (i < nd - 3) 1f else 0.72f), place, tune,
                )
                if (i < nd - 1 && (nd - 1 - i) % 3 == 0) {
                    // the point between the groups: drawn, as a "." is as wide as a digit
                    Box(Modifier.width(size * 0.30f).height(size * 1.2f), Alignment.BottomCenter) {
                        if (i >= lead) {
                            Box(
                                Modifier.padding(bottom = size * 0.24f).size(size * 0.13f)
                                    .background(colour.copy(alpha = 0.9f), RoundedCornerShape(50)),
                            )
                        }
                    }
                }
                place /= 10
            }
        }
    }
}

@Composable
private fun Digit(char: Char, size: Dp, colour: Color, place: Long, tune: (Long) -> Unit) {
    Box(
        Modifier
            .width(size * 0.64f)
            .height(size * 1.2f)
            .pointerInput(place) {
                detectTapGestures { at -> tune(if (at.y < this.size.height * 0.5f) place else -place) }
            }
            .pointerInput(place) {
                var moved = 0f
                var spun = 0               // steps already taken in this drag
                detectVerticalDragGestures(
                    onDragStart = {
                        moved = 0f
                        spun = 0
                    },
                ) { _, dy ->
                    // a step for every 16 dp, upwards for up
                    moved += dy
                    val steps = (-moved / 16.dp.toPx()).toInt()
                    if (steps != spun) {
                        tune((steps - spun) * place)
                        spun = steps
                    }
                }
            },
        contentAlignment = Alignment.Center,
    ) {
        Label(char.toString(), size, colour, mono = true)
    }
}

/**
 * A number pad for typing a frequency: 7.1 or 14074 (MHz or kHz), then ENTER.
 *
 * @param entry what has been typed so far
 */
@Composable
fun Keypad(entry: String?, press: (String) -> Unit, done: () -> Unit) {
    val rows = listOf(listOf("7", "8", "9"), listOf("4", "5", "6"), listOf("1", "2", "3"), listOf(".", "0", "BackSpace"))
    Dialog(onDismissRequest = {
        press("Escape")
        done()
    }) {
        Column(
            Modifier.clip(RoundedCornerShape(8.dp)).background(hex(0x23262b)).padding(12.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
            horizontalAlignment = Alignment.CenterHorizontally,
        ) {
            Label("${entry ?: ""}_", 24.dp, Color(1.0f, 0.75f, 0.1f), mono = true)
            Label("7.1 or 14074: MHz or kHz", 11.dp, Colors.dim, weight = FontWeight.Normal)
            for (row in rows) {
                Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                    for (key in row) {
                        Key(if (key == "BackSpace") "⌫" else key, Modifier.width(64.dp)) { press(key) }
                    }
                }
            }
            Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
                Key("CANCEL", Modifier.width(99.dp)) {
                    press("Escape")
                    done()
                }
                Key("ENTER", Modifier.width(99.dp), on = true) {
                    press("Return")
                    done()
                }
            }
        }
    }
}
