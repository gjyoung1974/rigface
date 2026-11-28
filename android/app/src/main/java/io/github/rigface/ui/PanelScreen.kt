package io.github.rigface.ui

import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.horizontalScroll
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.BoxWithConstraints
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxHeight
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.safeDrawing
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.layout.windowInsetsPadding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Slider
import androidx.compose.material3.SliderDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.derivedStateOf
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.draw.clipToBounds
import androidx.compose.ui.focus.focusProperties
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextAlign
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.min
import androidx.compose.ui.viewinterop.AndroidView
import io.github.rigface.Band
import io.github.rigface.Panel
import io.github.rigface.PanelState
import kotlin.math.roundToInt

/**
 * The whole front panel: the bezel, the screen (badges, frequency, meter,
 * scope) and the keys under it, or beside it where the display is low and
 * wide (a phone on its side).
 *
 * @param radioSheet open the RADIO sheet at once (for screenshots)
 */
@Composable
fun PanelScreen(radioSheet: Boolean) {
    var radio by remember { mutableStateOf(radioSheet) }
    val s = Panel.state
    BoxWithConstraints(
        Modifier.fillMaxSize().background(Colors.panel).windowInsetsPadding(WindowInsets.safeDrawing).padding(10.dp),
    ) {
        val width = maxWidth
        val height = maxHeight
        val wide = width >= 840.dp
        val low = height < 520.dp && width > height
        if (low) {
            Row(horizontalArrangement = Arrangement.spacedBy(10.dp)) {
                Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Bezel { radio = true }
                    SwrBanner()
                    Screen(s, Modifier.weight(1f))
                }
                // the keys scroll; PTT and TUNE stay in reach under them
                Column(
                    Modifier.width(min(380.dp, width * 0.42f)).fillMaxHeight(),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Column(
                        Modifier.weight(1f).verticalScroll(rememberScrollState()),
                        verticalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        BandKeys(s.bands, s.band); ModeKeys(s.modes, s.mode, s.split); FuncKeys(s); ScopeKeys(s)
                        CwKeys(s); Knobs(s)
                    }
                    TransmitKeys(s.txKey)
                }
            }
        } else {
            Column(verticalArrangement = Arrangement.spacedBy(8.dp)) {
                Bezel { radio = true }
                SwrBanner()
                Screen(s, Modifier.weight(1f))
                if (wide) {
                    Row(horizontalArrangement = Arrangement.spacedBy(14.dp)) {
                        Column(Modifier.weight(1f), verticalArrangement = Arrangement.spacedBy(6.dp)) {
                            BandKeys(s.bands, s.band); ModeKeys(s.modes, s.mode, s.split); FuncKeys(s)
                        }
                        Column(
                            Modifier.width(min(430.dp, width * 0.36f)),
                            verticalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            ScopeKeys(s); CwKeys(s); Knobs(s); TransmitKeys(s.txKey)
                        }
                    }
                } else {
                    // a height of its own, so the screen above keeps most of the display
                    Column(
                        Modifier.height(min(430.dp, height * 0.42f)).verticalScroll(rememberScrollState()),
                        verticalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        BandKeys(s.bands, s.band); ModeKeys(s.modes, s.mode, s.split); FuncKeys(s); ScopeKeys(s)
                        CwKeys(s); Knobs(s)
                    }
                    TransmitKeys(s.txKey)
                }
            }
        }
    }
    if (radio) {
        RadioSheet { radio = false }
    }
}

// ---- the screen

@Composable
private fun Screen(s: PanelState, modifier: Modifier) {
    var keypad by remember { mutableStateOf(false) }
    val shape = RoundedCornerShape(8.dp)
    BoxWithConstraints(modifier.clip(shape).background(Colors.screen).border(2.dp, Colors.edge, shape).padding(6.dp)) {
        val roomy = maxWidth >= 700.dp     // the readouts in one row; else the meter under the frequency
        Column(verticalArrangement = Arrangement.spacedBy(4.dp)) {
            Badges(s)
            if (roomy) {
                Row(
                    Modifier.height(76.dp).padding(horizontal = 8.dp),
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    VfoColumn(s, Modifier.width(150.dp)) { keypad = true }
                    FrequencyView(s.readout, s.entry, s.tx, Modifier.weight(1f).fillMaxHeight(), Panel::tuneBy)
                    MeterView(Modifier.width(330.dp).height(72.dp))
                }
            } else {
                Row(
                    Modifier.height(54.dp).padding(horizontal = 4.dp),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    VfoColumn(s, Modifier.width(116.dp)) { keypad = true }
                    FrequencyView(s.readout, s.entry, s.tx, Modifier.weight(1f).fillMaxHeight(), Panel::tuneBy)
                }
                MeterView(Modifier.fillMaxWidth().height(60.dp))
            }
            AndroidView(::ScopeView, Modifier.weight(1f).fillMaxWidth().clip(RoundedCornerShape(3.dp)))
        }
    }
    if (keypad) {
        Keypad(s.entry, { Panel.press(it) }) { keypad = false }
    }
}

/** Beside the frequency: which VFO, the other one, the transverter, and the way to the keypad. */
@Composable
private fun VfoColumn(s: PanelState, modifier: Modifier, keypad: () -> Unit) {
    Column(modifier, verticalArrangement = Arrangement.spacedBy(3.dp)) {
        Label(if (s.vfoB) "VFO B" else "VFO A", 12.dp, hex(0x7fb4ff), weight = FontWeight.ExtraBold)
        Label(s.otherVfo, 12.dp, if (s.split) hex(0xff9a8a) else hex(0x5d6b7d), Modifier.fillMaxWidth(),
              weight = FontWeight.SemiBold, mono = true, shrink = true)
        if (s.transverter != null) {
            Label(s.transverter, 11.dp, hex(0xffc36a), Modifier.fillMaxWidth(), weight = FontWeight.SemiBold,
                  mono = true, shrink = true)
        }
        Label(
            "FREQ ⌨", 11.dp, hex(0x9fb6d4),
            Modifier.clip(RoundedCornerShape(4.dp)).background(hex(0x18202b))
                .focusProperties { canFocus = false }.clickable(onClick = keypad)
                .padding(horizontal = 8.dp, vertical = 4.dp),
        )
    }
}

/** The badges along the top of the screen. */
@Composable
private fun Badges(s: PanelState) {
    // the meters change thirty times a second: follow only what is shown here
    val rit by remember { derivedStateOf { Panel.meters.rit } }
    val overflow by remember { derivedStateOf { Panel.meters.overflow } }
    val clock by remember { derivedStateOf { Panel.meters.clock } }
    Row(Modifier.height(24.dp).padding(horizontal = 4.dp), verticalAlignment = Alignment.CenterVertically) {
        Row(
            Modifier.weight(1f).clipToBounds().horizontalScroll(rememberScrollState()),
            horizontalArrangement = Arrangement.spacedBy(5.dp),
        ) {
            Badge(if (s.tx) "TX" else "RX", if (s.tx) BadgeKind.Tx else BadgeKind.Rx)
            Badge(s.mode, BadgeKind.Mode)
            if (s.transverter != null) Badge("XVTR", BadgeKind.Warn)
            Badge(s.filter)
            Badge("AGC ${s.agc}")
            if (s.gain.isNotEmpty()) Badge(s.gain)
            if (s.split) Badge("SPLIT", BadgeKind.Warn)
            rit?.let { Badge(it, BadgeKind.Warn) }
            Badge(if (s.nb > 0) "NB${s.nb}" else "NB", if (s.nb > 0) BadgeKind.Plain else BadgeKind.Off)
            Badge(if (s.nr > 0) "NR${s.nr}" else "NR", if (s.nr > 0) BadgeKind.Plain else BadgeKind.Off)
            Badge("ANF", if (s.anfLive) BadgeKind.Plain else BadgeKind.Off)
            if (s.cw) Badge("APF", if (s.apfLive) BadgeKind.Plain else BadgeKind.Off)
            if (overflow) Badge("OVF", BadgeKind.Tx)
        }
        Label(clock, 12.dp, hex(0x8fa3bb), Modifier.padding(start = 6.dp), weight = FontWeight.SemiBold, mono = true)
    }
}

/** The strip along the top: the name, what the radio is doing, the RADIO key. */
@Composable
private fun Bezel(radio: () -> Unit) {
    val status by remember { derivedStateOf { Panel.meters.status } }
    Row(horizontalArrangement = Arrangement.spacedBy(12.dp), verticalAlignment = Alignment.CenterVertically) {
        Label("RIGFACE", 15.dp, hex(0xc9d3df), weight = FontWeight.Black, spacing = 3.dp)
        Label(status, 12.dp, Colors.dim, Modifier.weight(1f), weight = FontWeight.Normal, lines = 2)
        Key("RADIO", Modifier.width(96.dp), action = radio)
    }
}

/** The SWR trip: transmit is locked out until it is reset. */
@Composable
private fun SwrBanner() {
    val locked by remember { derivedStateOf { Panel.meters.swrLocked } }
    if (!locked) return
    Row(
        Modifier.clip(RoundedCornerShape(5.dp)).background(hex(0xb01818)).padding(horizontal = 10.dp, vertical = 4.dp),
        verticalAlignment = Alignment.CenterVertically,
    ) {
        Label("HIGH SWR: transmit is locked. Check the antenna, then reset.", 13.dp, Color.White, Modifier.weight(1f),
              shrink = true)
        Key("RESET", Modifier.width(96.dp)) { Panel.resetSwr() }
    }
}

// ---- the keys

@Composable
private fun BandKeys(bands: List<Band>, lit: String) {
    KeyRows("BAND", bands.map { band ->
        KeySpec(band.name, on = band.name == lit, enabled = band.usable,
                kind = if (band.transverter) KeyKind.Transverter else KeyKind.Normal) { Panel.selectBand(band.name) }
    })
}

@Composable
private fun ModeKeys(modes: List<String>, lit: String, split: Boolean) {
    KeyRows("MODE", modes.map { mode -> KeySpec(mode, on = mode == lit) { Panel.selectMode(mode) } } + listOf(
        KeySpec("A/B") { Panel.swapVfo() },
        KeySpec("A=B") { Panel.copyVfo() },
        KeySpec("SPLIT", on = split) { Panel.toggleSplit() },
    ), minWidth = 50.dp)
}

@Composable
private fun FuncKeys(s: PanelState) {
    KeyRows("FUNC", listOf(
        KeySpec(s.filter, "FILTER") { Panel.cycleFilter() },
        KeySpec(s.agc, "AGC") { Panel.cycleAgc() },
        KeySpec(if (s.nb > 0) "NB${s.nb}" else "OFF", "NB", on = s.nb > 0) { Panel.cycleNb() },
        KeySpec(if (s.nr > 0) "NR${s.nr}" else "OFF", "NR", on = s.nr > 0) { Panel.cycleNr() },
        KeySpec(if (s.anf) "ON" else "OFF", "ANF", on = s.anfLive, enabled = s.anfUsable) { Panel.toggleAnf() },
        KeySpec(s.apf, "APF", on = s.apfLive, enabled = s.cw) { Panel.cycleApf() },
        KeySpec(s.step, "STEP") { Panel.cycleStep() },
        KeySpec(s.span, "SPAN", enabled = s.canSpan) { Panel.cycleSpan() },
    ), minWidth = 64.dp)
}

@Composable
private fun ScopeKeys(s: PanelState) {
    KeyRows("SCOPE", listOf(
        KeySpec(if (s.peak) "HOLD" else "OFF", "PEAK", on = s.peak) { Panel.togglePeak() },
        KeySpec(s.avg, "AVG") { Panel.cycleAvg() },
        KeySpec(if (s.floorAuto) "AUTO" else "FIXED", "FLOOR", on = s.floorAuto) { Panel.toggleFloor() },
        KeySpec("${s.pitch} Hz", "PITCH", enabled = s.cw) { Panel.cyclePitch() },
        KeySpec(s.spot, "SPOT", enabled = s.cw) { Panel.zeroBeat() },
    ), minWidth = 56.dp)
}

/** The QMX's CW memories (F1..F8), its keyer speed and STOP. */
@Composable
private fun CwKeys(s: PanelState) {
    if (!s.cwMemories) return
    KeyRows("CW", s.cwLabels.mapIndexed { n, label ->
        KeySpec(label, "F${n + 1}", on = s.cwMemoryOn == n) { Panel.sendCwMemory(n) }
    }, minWidth = 80.dp)
    KeyRows("", listOf(
        KeySpec("${s.wpm} WPM", "SPEED") { Panel.cycleWpm() },
        KeySpec("STOP", enabled = s.cwMemoryOn >= 0) { Panel.stopCw() },
    ))
}

@Composable
private fun Knobs(s: PanelState) {
    Column(verticalArrangement = Arrangement.spacedBy(2.dp)) {
        Knob("AF", s.af, 0..100) { Panel.setKnob("af", it) }
        if (s.hasRfGain && s.rfGainHi > s.rfGainLo) {
            Knob("RF", s.rfGain, s.rfGainLo..s.rfGainHi) { Panel.setKnob("rf_gain", it) }
        }
        if (s.hasDrive) {
            Knob("PWR", s.power, 0..100) { Panel.setKnob("power", it) }
        }
    }
}

/** AF / RF / PWR. */
@Composable
private fun Knob(caption: String, value: Int, range: IntRange, set: (Int) -> Unit) {
    Row(Modifier.height(36.dp), verticalAlignment = Alignment.CenterVertically) {
        RowCaption(caption)
        Slider(
            value.toFloat(), { set(it.roundToInt()) }, Modifier.weight(1f).padding(horizontal = 6.dp),
            valueRange = range.first.toFloat()..range.last.toFloat(),
            colors = SliderDefaults.colors(thumbColor = hex(0x3b8be6), activeTrackColor = hex(0x3b8be6),
                                           inactiveTrackColor = hex(0x2a2e35)),
        )
        Label("$value", 13.dp, Colors.text, Modifier.width(34.dp), mono = true, align = TextAlign.End)
    }
}

@Composable
private fun TransmitKeys(txKey: Int) {
    Row(horizontalArrangement = Arrangement.spacedBy(6.dp)) {
        Key(KeySpec("TUNE", on = txKey == 2, kind = KeyKind.Tune) { Panel.setTransmit(txKey != 2, true) },
            Modifier.weight(1f))
        Key(KeySpec("TRANSMIT", on = txKey == 1, kind = KeyKind.Transmit) { Panel.setTransmit(txKey != 1, false) },
            Modifier.weight(1f))
    }
}
