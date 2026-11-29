package io.github.rigface

import android.content.Context
import android.graphics.Bitmap
import android.os.Handler
import android.os.Looper
import android.os.SystemClock
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.setValue
import org.json.JSONArray
import org.json.JSONObject
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.TimeZone

/** A band key. */
data class Band(val name: String, val usable: Boolean, val transverter: Boolean)

/** What the panel shows: the readouts, badges and keys. Replaced whenever the core says they changed. */
data class PanelState(
    val mode: String = "USB",
    val modes: List<String> = emptyList(),         // those the radio has
    val bands: List<Band> = emptyList(),
    val band: String = "",                         // the lit band key, or ""
    val readout: Long = 0,                         // the big frequency, Hz
    val entry: String? = null,                     // a frequency being typed
    val vfoB: Boolean = false,
    val split: Boolean = false,
    val otherVfo: String = "",                     // "B  14.200.000  USB"
    val tx: Boolean = false,                       // transmitting, whoever keyed it
    val txKey: Int = 0,                            // 0 none, 1 TRANSMIT, 2 TUNE
    val filter: String = "",                       // "FIL2*  2.4k"
    val agc: String = "",
    val nb: Int = 0,
    val nr: Int = 0,
    val anf: Boolean = false,
    val anfLive: Boolean = false,
    val anfUsable: Boolean = true,
    val apf: String = "OFF",                       // "OFF", "40 Hz"
    val apfLive: Boolean = false,
    val cw: Boolean = false,                       // CW mode: APF, PITCH and SPOT apply
    val pitch: Int = 600,
    val spot: String = "",
    val step: String = "",
    val span: String = "",
    val canSpan: Boolean = false,
    val peak: Boolean = true,
    val avg: String = "",
    val floorAuto: Boolean = true,
    val gain: String = "",                         // "RF +20 dB", "ATT 6 dB"
    val transverter: String? = null,
    val hasRfGain: Boolean = false,
    val rfGainLo: Int = 0,
    val rfGainHi: Int = 0,
    val hasDrive: Boolean = false,
    val af: Int = 0,
    val rfGain: Int = 0,
    val power: Int = 0,
    val cwMemories: Boolean = false,               // the CW memory keys apply
    val cwMemoryOn: Int = -1,                      // the one being sent, or -1
    val wpm: Int = 20,
    val cwLabels: List<String> = emptyList(),
)

/** What the meter and the status line show: read from the core on every tick. */
data class MeterState(
    val live: Boolean = false,
    val tx: Boolean = false,
    val dbm: Double = -140.0,
    val sText: String = "S0",
    val sFraction: Double = 0.0,
    val po: Double = 0.0,
    val poText: String = "",
    val driving: Boolean = false,                  // DRV / ALC apply (HPSDR, transmitting)
    val drv: Double = 0.0,
    val drvPeak: Double = 0.0,
    val alcDb: Double = 0.0,
    val swrLocked: Boolean = false,
    val rit: String? = null,
    val overflow: Boolean = false,
    val status: String = "",
    val clock: String = "",
)

/** What the RADIO sheet edits. */
data class RadioSettings(
    val radio: String,                             // the address used last
    val qmxPresent: Boolean,
    val qmxIqSwap: Boolean,
    val qmxTxAudio: Boolean,                       // send this device's microphone to it
    val micGain: Double,
    val spotsPota: Boolean,
    val spotsCluster: String,
    val spotsCall: String,
    val spotsAge: Int,
)

/**
 * The operating logic (C++: PanelCore in src/core.h, behind panel_jni.cpp)
 * as the screens use it. Everything here belongs to the main thread.
 */
object Panel {
    init {
        System.loadLibrary("rigface")
    }

    /** The readouts and keys; changes when the core says so. */
    var state by mutableStateOf(PanelState())
        private set

    /** Changes thirty times a second, so only what shows it should read it. */
    var meters by mutableStateOf(MeterState())
        private set

    /** The scope has something new to draw. */
    var onScope: (() -> Unit)? = null

    private val main = Handler(Looper.getMainLooper())
    private var refreshing = false
    private var running = false
    private val readings = DoubleArray(13)
    private val clock = SimpleDateFormat("HH:mm:ss 'UTC'", Locale.US).apply { timeZone = TimeZone.getTimeZone("UTC") }

    private const val TICK_MS = 33L
    private val ticker = object : Runnable {
        override fun run() {
            if (!running) return
            val due = SystemClock.uptimeMillis() + TICK_MS
            tick()
            main.postAtTime(this, due)
        }
    }

    /** Bring the panel up (once). demo: start with the simulated band rather than the radio used last. */
    fun start(context: Context, demo: Boolean) {
        open(context.filesDir.path, demo)
        refresh()
        if (!running) {
            running = true
            main.post(ticker)
        }
    }

    /** Transmit off, the radio closed, the settings saved. */
    fun stop() {
        running = false
        main.removeCallbacks(ticker)
        close()
    }

    /** The app is leaving the screen: never keep transmitting unseen, and keep the settings. */
    fun enteredBackground() {
        setTransmit(false, false)
        stopCw()
        saveSettings()
    }

    /** Try again for a radio: the one used last, or a search. */
    fun retry() {
        val last = radioSettings().radio
        if (last.isEmpty()) search() else connect(last)
    }

    fun radioSettings(): RadioSettings {
        val o = JSONObject(settings())
        return RadioSettings(
            radio = o.optString("radio"),
            qmxPresent = o.optBoolean("qmxPresent"),
            qmxIqSwap = o.optBoolean("qmxIqSwap"),
            qmxTxAudio = o.optBoolean("qmxTxAudio", true),
            micGain = o.optDouble("micGain", 4.0),
            spotsPota = o.optBoolean("spotsPota"),
            spotsCluster = o.optString("spotsCluster"),
            spotsCall = o.optString("spotsCall"),
            spotsAge = o.optInt("spotsAge", 15),
        )
    }

    // ---- called from the native code

    /** The readouts, badges or keys changed. */
    @Suppress("unused")
    private fun changed() {
        if (refreshing) return
        refreshing = true                  // many changes in one turn of the loop: one refresh
        main.post {
            refreshing = false
            refresh()
        }
    }

    @Suppress("unused")
    private fun scopeChanged() {
        onScope?.invoke()
    }

    // ----

    private fun strings(a: JSONArray?) = List(a?.length() ?: 0) { a!!.optString(it) }

    private fun refresh() {
        val o = JSONObject(snapshot())
        if (o.length() == 0) return        // the panel is closed
        val bands = o.optJSONArray("bands")
        // the lists as they were, where they are unchanged: what shows them is then left alone
        fun <T> kept(now: List<T>, before: List<T>) = if (now == before) before else now
        state = PanelState(
            mode = o.optString("mode"),
            modes = kept(strings(o.optJSONArray("modes")), state.modes),
            bands = kept(List(bands?.length() ?: 0) {
                val b = bands!!.getJSONObject(it)
                Band(b.optString("name"), b.optBoolean("usable"), b.optBoolean("xvtr"))
            }, state.bands),
            band = o.optString("band"),
            readout = o.optLong("readout"),
            entry = if (o.has("entry")) o.optString("entry") else null,
            vfoB = o.optBoolean("vfoB"),
            split = o.optBoolean("split"),
            otherVfo = o.optString("otherVfo"),
            tx = o.optBoolean("tx"),
            txKey = o.optInt("txKey"),
            filter = o.optString("filter"),
            agc = o.optString("agc"),
            nb = o.optInt("nb"),
            nr = o.optInt("nr"),
            anf = o.optBoolean("anf"),
            anfLive = o.optBoolean("anfLive"),
            anfUsable = o.optBoolean("anfUsable"),
            apf = o.optString("apf"),
            apfLive = o.optBoolean("apfLive"),
            cw = o.optBoolean("cw"),
            pitch = o.optInt("pitch"),
            spot = o.optString("spot"),
            step = o.optString("step"),
            span = o.optString("span"),
            canSpan = o.optBoolean("canSpan"),
            peak = o.optBoolean("peak"),
            avg = o.optString("avg"),
            floorAuto = o.optBoolean("floorAuto"),
            gain = o.optString("gain"),
            transverter = if (o.has("xvtr")) o.optString("xvtr") else null,
            hasRfGain = o.optBoolean("hasRfGain"),
            rfGainLo = o.optInt("rfGainLo"),
            rfGainHi = o.optInt("rfGainHi"),
            hasDrive = o.optBoolean("hasDrive"),
            af = o.optInt("af"),
            rfGain = o.optInt("rfGain"),
            power = o.optInt("power"),
            cwMemories = o.optBoolean("cwMemories"),
            cwMemoryOn = o.optInt("cwMemoryOn", -1),
            wpm = o.optInt("wpm", 20),
            cwLabels = kept(strings(o.optJSONArray("cwLabels")), state.cwLabels),
        )
    }

    private fun tick() {
        val slow = tick(readings)
        val r = readings                   // in the order panel_jni.cpp's tick() gives them
        var m = meters.copy(
            live = r[0] != 0.0,
            tx = r[1] != 0.0,
            swrLocked = r[9] != 0.0,
            rit = if (r[11] != 0.0) String.format(Locale.US, "RIT %+d", r[12].toInt()) else null,
        )
        if (m.live) {
            m = m.copy(
                dbm = r[2], sText = sText(), sFraction = r[3], po = r[4], poText = if (m.tx) poText() else m.poText,
                driving = r[5] != 0.0, drv = r[6], drvPeak = r[7], alcDb = r[8],
            )
        }
        if (slow || m.clock.isEmpty()) {
            m = m.copy(overflow = r[10] != 0.0, status = statusLine(), clock = clock.format(Date()))
        }
        if (m != meters) {
            meters = m
        }
    }

    // ---- the native side (panel_jni.cpp)

    private external fun open(dir: String, demo: Boolean)
    private external fun close()
    private external fun tick(out: DoubleArray): Boolean
    private external fun snapshot(): String
    private external fun settings(): String
    private external fun sText(): String
    private external fun poText(): String
    private external fun statusLine(): String
    private external fun saveSettings()

    // operating controls
    external fun setFrequency(hz: Double)
    external fun tuneBy(hz: Long)
    external fun tuneSteps(steps: Int)
    external fun selectBand(name: String)
    external fun selectMode(name: String)
    external fun cycleFilter()
    external fun cycleAgc()
    external fun cycleNb()
    external fun cycleNr()
    external fun toggleAnf()
    external fun cycleApf()
    external fun cycleStep()
    external fun cycleSpan()
    external fun togglePeak()
    external fun cycleAvg()
    external fun toggleFloor()
    external fun cyclePitch()
    external fun zeroBeat()
    external fun swapVfo()
    external fun copyVfo()
    external fun toggleSplit()

    /** "af", "rf_gain" or "power". */
    external fun setKnob(name: String, value: Int)
    external fun setTransmit(on: Boolean, tune: Boolean)

    /** A key by name: a digit, ".", "BackSpace", "Return", "Escape", "Left".."Down", "F1".."F8". */
    external fun press(key: String): Boolean
    external fun sendCwMemory(n: Int)
    external fun stopCw()
    external fun logQmxMenu()
    external fun cycleWpm()
    external fun resetSwr()

    // connection
    external fun connect(address: String)
    external fun search()
    external fun startDemo()
    external fun disconnect()

    /** Keep these, and connect to the QMX if asked (else a QMX in use takes them up). */
    external fun setQmx(iqSwap: Boolean, txAudio: Boolean, micGain: Double, connect: Boolean)

    /** Null if taken, else what is wrong with it. */
    external fun setSpots(pota: Boolean, cluster: String, call: String, minutes: Int): String?

    // the scope (ScopeView.kt)
    external fun scopeInfo(out: DoubleArray)
    external fun scopeTraces(db: FloatArray, peak: FloatArray)
    external fun scopeWaterfall(bitmap: Bitmap)
    external fun scopeMessage(): String
    external fun bandPlan(): DoubleArray
    external fun spotFlags(): String
    external fun scopeTune(hz: Double, snap: Boolean, hzPerPoint: Double)
    external fun setPassband(lo: Double, hi: Double, shift: Boolean)
    external fun resetPassband()
    external fun tuneSpot(n: Int)
    external fun setOtherFreq(hz: Double)
}
