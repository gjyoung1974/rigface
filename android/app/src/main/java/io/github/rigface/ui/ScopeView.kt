package io.github.rigface.ui

import android.annotation.SuppressLint
import android.content.Context
import android.graphics.Bitmap
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.DashPathEffect
import android.graphics.LinearGradient
import android.graphics.Paint
import android.graphics.Path
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.Typeface
import android.os.Build
import android.os.SystemClock
import android.view.GestureDetector
import android.view.MotionEvent
import android.view.View
import io.github.rigface.Panel
import org.json.JSONArray
import java.util.Locale
import kotlin.math.abs
import kotlin.math.ceil
import kotlin.math.floor
import kotlin.math.max
import kotlin.math.min
import kotlin.math.round
import kotlin.math.sqrt

private const val BINS = 1024              // scope_model.h
private const val WF_ROWS = 240
private const val POINTS = BINS + 2         // the trace, and the two bottom corners it starts and ends at

// what Panel.scopeInfo() gives, in panel_jni.cpp's order
private const val LIVE = 0
private const val RATE = 1
private const val CENTER = 2
private const val FLOOR = 3
private const val HAS_DB = 4
private const val HAS_PEAK = 5
private const val MARK = 6                 // Hz from the centre of the display to the dial
private const val LO = 7
private const val HI = 8
private const val CW = 9
private const val PITCH = 10
private const val OTHER = 11               // the other VFO, Hz from the centre
private const val OTHER_LO = 12
private const val OTHER_HI = 13
private const val SPLIT = 14
private const val CUR = 15
private const val STEP = 16
private const val PLAN_VERSION = 17
private const val FLAGS_VERSION = 18

// PlanSegment::Kind (plan.h)
private const val BAND = 0
private const val SUB_CW = 1
private const val SUB_DIGI = 2

private enum class Grab { PAN, LO, HI, SHIFT, SPOT }

private class Spot(val freq: Double, val call: String, val pota: Boolean)
private class Flag(val box: RectF, val index: Int)

private fun rgba(r: Double, g: Double, b: Double, a: Double = 1.0) =
    Color.argb((a * 255).toInt(), (r * 255).toInt(), (g * 255).toInt(), (b * 255).toInt())

/**
 * The spectrum scope and waterfall, drawn from the same data the desktop's
 * cairo widget and the iPad's Core Graphics view draw (ScopeModel).
 *
 * Touch: tap to tune (in CW, onto the signal), drag to pan, drag a passband
 * edge to set the filter width or the strip along its top to shift it
 * (double-tap the strip to restore the preset), tap a spot's flag to tune to
 * it, press and hold to put the other VFO (the transmit frequency in split)
 * there.
 *
 * Lengths below are in dp, as the iPad's are in points; `dp` scales them.
 */
@SuppressLint("ViewConstructor")
class ScopeView(context: Context) : View(context) {
    private val dp = resources.displayMetrics.density
    private val handleH = 24 * dp          // the passband's shift strip: a finger's worth
    private val edgeTol = 14 * dp          // how near a passband edge a touch grabs it
    private val scaleH = 20 * dp

    private val info = DoubleArray(19)
    private val db = FloatArray(BINS)
    private val peak = FloatArray(BINS)
    private val waterfall = Bitmap.createBitmap(BINS, WF_ROWS, Bitmap.Config.ARGB_8888)
    private var plan = DoubleArray(0)      // kind, lo, hi for each segment
    private var planVersion = -1
    private var spots = emptyList<Spot>()
    private var spotsVersion = -1
    private val flags = ArrayList<Flag>()  // where the spots were drawn
    private var specH = 0f                 // height of the spectrum at the last draw

    private val fill = Paint()
    private val stroke = Paint(Paint.ANTI_ALIAS_FLAG).apply { style = Paint.Style.STROKE }
    private val hair = Paint().apply { style = Paint.Style.STROKE }     // on pixels: no smoothing
    private val text = Paint(Paint.ANTI_ALIAS_FLAG)
    private val image = Paint(Paint.FILTER_BITMAP_FLAG)
    private val regular = Typeface.MONOSPACE
    private val bold = Typeface.create(Typeface.MONOSPACE, Typeface.BOLD)
    private val trace = Path()
    // The trace as the graphics processor takes it, in two draws: the area
    // under it a strip of triangles, the line a ribbon of them (drawRibbon).
    // As a Path it is filled on the CPU, a thousand points of it on every
    // frame; as separate segments each is a draw of its own.
    private val strip = FloatArray(POINTS * 4)
    private val lineX = FloatArray(POINTS)
    private val lineY = FloatArray(POINTS)
    private val ribbon = FloatArray(POINTS * 8)
    private val ribbonIndex = ShortArray((POINTS - 1) * 18).also {
        var k = 0
        for (j in 0 until POINTS - 1) {    // three quads between each pair of points
            for (q in 0..2) {
                val a = j * 4 + q
                val b = a + 4
                it[k++] = a.toShort(); it[k++] = (a + 1).toShort(); it[k++] = b.toShort()
                it[k++] = (a + 1).toShort(); it[k++] = (b + 1).toShort(); it[k++] = b.toShort()
            }
        }
    }
    private val traceColors = ribbonColors(rgba(0.85, 0.93, 1.0))
    private val peakColors = ribbonColors(rgba(1.0, 0.78, 0.3, 0.55))
    private val dashes = DashPathEffect(floatArrayOf(4 * dp, 3 * dp), 0f)
    private val cwDashes = DashPathEffect(floatArrayOf(3 * dp, 3 * dp), 0f)
    private val box = RectF()
    private var gradient: LinearGradient? = null
    private var gradientH = 0f

    // a drag under way
    private var grab = Grab.PAN
    private var dragCenter = 0.0
    private var dragLo = 0.0
    private var dragHi = 0.0
    private var stripTap = 0L              // the last tap on the shift strip

    init {
        Panel.onScope = { invalidate() }
    }

    override fun onDetachedFromWindow() {
        super.onDetachedFromWindow()
        Panel.onScope = null
    }

    override fun onAttachedToWindow() {
        super.onAttachedToWindow()
        Panel.onScope = { invalidate() }
    }

    // ---- geometry: what the core's state means on screen

    private val w get() = max(1, width).toFloat()

    private fun hzPerPixel() = info[RATE] / w

    /** The frequency under x, Hz. */
    private fun frequencyAt(x: Float) = info[CENTER] + (x / w - 0.5) * info[RATE]

    private fun spotAt(x: Float, y: Float): Int? {
        val slack = 6 * dp
        return flags.lastOrNull {
            x >= it.box.left - slack && x <= it.box.right + slack && y >= it.box.top - slack && y <= it.box.bottom + slack
        }?.index
    }

    /**
     * What a touch at (x, y) would grab: a spot's flag, a passband edge, the
     * shift strip along the top of the passband, or else the whole display.
     */
    private fun grabAt(x: Float, y: Float): Grab {
        if (spotAt(x, y) != null) return Grab.SPOT
        if (y < 0 || y >= specH) return Grab.PAN
        val x0 = ((info[MARK] + info[LO]) / info[RATE] + 0.5) * w
        val x1 = ((info[MARK] + info[HI]) / info[RATE] + 0.5) * w
        if (y < handleH && x > x0 + 2 * dp && x < x1 - 2 * dp && x1 - x0 > 3 * edgeTol) return Grab.SHIFT
        val d0 = abs(x - x0)
        val d1 = abs(x - x1)
        if (min(d0, d1) <= edgeTol) {
            return if (d0 < d1 || (d0 == d1 && x < x0)) Grab.LO else Grab.HI
        }
        if (y < handleH && x > x0 && x < x1) return Grab.SHIFT     // too narrow for a separate strip
        return Grab.PAN
    }

    // ---- touch

    private val gestures = GestureDetector(context, object : GestureDetector.SimpleOnGestureListener() {
        override fun onDown(e: MotionEvent): Boolean {
            Panel.scopeInfo(info)
            grab = grabAt(e.x, e.y)
            dragCenter = info[CENTER]
            dragLo = info[LO]
            dragHi = info[HI]
            parent?.requestDisallowInterceptTouchEvent(true)
            return true
        }

        override fun onScroll(down: MotionEvent?, now: MotionEvent, dx: Float, dy: Float): Boolean {
            Panel.scopeInfo(info)
            val dhz = (now.x - (down?.x ?: now.x)) * hzPerPixel()
            when (grab) {
                Grab.PAN, Grab.SPOT -> Panel.scopeTune(dragCenter - dhz + info[MARK], false, hzPerPixel() * dp)
                Grab.LO -> Panel.setPassband(dragLo + dhz, dragHi, false)
                Grab.HI -> Panel.setPassband(dragLo, dragHi + dhz, false)
                Grab.SHIFT -> Panel.setPassband(dragLo + dhz, dragHi + dhz, true)
            }
            return true
        }

        override fun onSingleTapUp(e: MotionEvent): Boolean {
            Panel.scopeInfo(info)
            when (grabAt(e.x, e.y)) {
                Grab.SPOT -> spotAt(e.x, e.y)?.let(Panel::tuneSpot)
                Grab.SHIFT -> {            // the strip does not tune; double-tap it to reset
                    val now = SystemClock.uptimeMillis()
                    if (now - stripTap < 400) {
                        stripTap = 0
                        Panel.resetPassband()
                    } else {
                        stripTap = now
                    }
                }
                else -> Panel.scopeTune(frequencyAt(e.x), true, hzPerPixel() * dp)
            }
            return true
        }

        override fun onLongPress(e: MotionEvent) {
            Panel.scopeInfo(info)
            val grid = max(info[STEP], 100.0)
            Panel.setOtherFreq(round(frequencyAt(e.x) / grid) * grid)
        }
    })

    @SuppressLint("ClickableViewAccessibility")
    override fun onTouchEvent(event: MotionEvent) = gestures.onTouchEvent(event)

    // ---- drawing

    /** Text with its baseline at y; align LEFT starts at x, CENTER centres on it, RIGHT ends there. */
    private fun text(c: Canvas, s: String, x: Float, y: Float, size: Float, strong: Boolean, color: Int,
                     align: Paint.Align = Paint.Align.LEFT) {
        text.typeface = if (strong) bold else regular
        text.textSize = size * dp
        text.color = color
        text.textAlign = align
        c.drawText(s, x, y, text)
    }

    private fun advance(s: String, size: Float): Float {
        text.typeface = bold
        text.textSize = size * dp
        return text.measureText(s)
    }

    /** A ribbon's colours: four across at each point, the outer two clear, so its edges are soft. */
    private fun ribbonColors(color: Int) = IntArray(POINTS * 4) { if (it % 4 == 0 || it % 4 == 3) color and 0xffffff else color }

    /**
     * The line through the first n of (lineX, lineY), as wide as `stroke`,
     * in one draw: at each point four corners across the line, mitred with
     * its neighbours (a spike's tip is cut short), the outer ones clear.
     */
    private fun drawRibbon(c: Canvas, n: Int, colors: IntArray) {
        val inner = max(0f, stroke.strokeWidth / 2 - 0.5f)
        val outer = inner + 1f
        for (j in 0 until n) {
            // the unit normals of the segment before and the one after
            var ax = 0f
            var ay = 1f
            if (j > 0) {
                val dx = lineX[j] - lineX[j - 1]
                val dy = lineY[j] - lineY[j - 1]
                val l = max(1e-6f, sqrt(dx * dx + dy * dy))
                ax = -dy / l
                ay = dx / l
            }
            var bx = ax
            var by = ay
            if (j < n - 1) {
                val dx = lineX[j + 1] - lineX[j]
                val dy = lineY[j + 1] - lineY[j]
                val l = max(1e-6f, sqrt(dx * dx + dy * dy))
                bx = -dy / l
                by = dx / l
                if (j == 0) {
                    ax = bx
                    ay = by
                }
            }
            var mx = ax + bx
            var my = ay + by
            val ml = sqrt(mx * mx + my * my)
            if (ml < 1e-6f) {
                mx = ax
                my = ay
            } else {
                mx /= ml
                my /= ml
            }
            val reach = min(3f, 1f / max(1e-3f, mx * ax + my * ay))
            mx *= reach
            my *= reach
            val x = lineX[j]
            val y = lineY[j]
            val k = j * 8
            ribbon[k] = x - mx * outer; ribbon[k + 1] = y - my * outer
            ribbon[k + 2] = x - mx * inner; ribbon[k + 3] = y - my * inner
            ribbon[k + 4] = x + mx * inner; ribbon[k + 5] = y + my * inner
            ribbon[k + 6] = x + mx * outer; ribbon[k + 7] = y + my * outer
        }
        fill.color = Color.WHITE
        c.drawVertices(Canvas.VertexMode.TRIANGLES, n * 8, ribbon, 0, null, 0, colors, 0, ribbonIndex, 0, (n - 1) * 18, fill)
    }

    /** Onto a pixel's centre. */
    private fun px(x: Float) = round(x) + 0.5f

    override fun onDraw(c: Canvas) {
        Panel.scopeInfo(info)
        if (info[PLAN_VERSION].toInt() != planVersion) {
            planVersion = info[PLAN_VERSION].toInt()
            plan = Panel.bandPlan()
        }
        if (info[FLAGS_VERSION].toInt() != spotsVersion) {
            spotsVersion = info[FLAGS_VERSION].toInt()
            val a = JSONArray(Panel.spotFlags())
            spots = List(a.length()) {
                val o = a.getJSONObject(it)
                Spot(o.optDouble("freq"), o.optString("call"), o.optBoolean("pota"))
            }
        }
        val live = info[LIVE] != 0.0
        val w = width.toFloat()
        val h = height.toFloat()
        val specH = max(40 * dp, floor((h - scaleH) * 0.42f))
        val wfY = specH + scaleH
        this.specH = specH
        val rate = info[RATE]
        val center = info[CENTER]
        val mark = info[MARK]
        hair.strokeWidth = max(1f, round(dp / 2))
        stroke.strokeWidth = dp
        stroke.pathEffect = null
        hair.pathEffect = null

        fill.color = rgba(0.012, 0.03, 0.07)
        c.drawRect(0f, 0f, w, specH, fill)

        fun fx(off: Double) = ((off / rate + 0.5) * w).toFloat()
        fun fabsx(f: Double) = fx(f - center)          // absolute Hz to x
        val hzLo = center - rate / 2
        val hzHi = center + rate / 2

        // outside the amateur bands: a faint red wash over the spectrum
        if (plan.isNotEmpty()) {
            val inside = ArrayList<Pair<Float, Float>>()    // band spans on screen
            for (i in plan.indices step 3) {
                if (plan[i].toInt() == BAND) {
                    inside.add(max(0f, fabsx(plan[i + 1])) to min(w, fabsx(plan[i + 2])))
                }
            }
            inside.sortBy { it.first }
            fill.color = rgba(0.6, 0.08, 0.08, 0.16)
            var x = 0f
            for ((a, b) in inside) {
                if (a > x) c.drawRect(x, 0f, a, specH, fill)
                x = max(x, b)
            }
            if (x < w) c.drawRect(x, 0f, w, specH, fill)
        }

        // frequency grid and labels
        var step = 2e5
        for (s in doubleArrayOf(1e3, 2e3, 5e3, 1e4, 2e4, 5e4, 1e5, 2e5)) {
            if (rate / s <= max(4.0, w / dp / 110.0)) {
                step = s
                break
            }
        }
        fill.color = rgba(0.05, 0.06, 0.08)
        c.drawRect(0f, specH, w, specH + scaleH, fill)
        var f = ceil(hzLo / step) * step
        while (f < hzHi) {
            val x = px(fabsx(f))
            hair.color = rgba(0.5, 0.65, 0.9, 0.16)
            c.drawLine(x, 0f, x, specH, hair)
            if (28 * dp < x && x < w - 28 * dp) {
                text(c, String.format(Locale.US, "%.3f", f / 1e6), x, specH + 14 * dp, 10f, false,
                     rgba(0.62, 0.69, 0.78), Paint.Align.CENTER)
            }
            f += step
        }

        // band plan: sub-band bars along the bottom of the scale, band edges in red
        for (pass in 0..1) {
            for (i in plan.indices step 3) {
                val kind = plan[i].toInt()
                val lo = plan[i + 1]
                val hi = plan[i + 2]
                if ((kind == BAND) != (pass == 0) || hi < hzLo || lo > hzHi) continue
                fill.color = when (kind) {
                    BAND -> rgba(0.6, 0.65, 0.72, 0.45)
                    SUB_CW -> rgba(1.0, 0.72, 0.25, 0.8)
                    SUB_DIGI -> rgba(0.3, 0.88, 0.55, 0.8)
                    else -> rgba(0.82, 0.45, 1.0, 0.8)     // phone
                }
                val a = max(0f, fabsx(lo))
                val b = min(w, fabsx(hi))
                c.drawRect(a, specH + scaleH - 3 * dp, max(a + dp, b), specH + scaleH, fill)
            }
        }
        hair.color = rgba(1.0, 0.25, 0.2, 0.7)
        for (i in plan.indices step 3) {
            if (plan[i].toInt() != BAND) continue
            for (e in doubleArrayOf(plan[i + 1], plan[i + 2])) {
                if (e in hzLo..hzHi) c.drawLine(px(fabsx(e)), 0f, px(fabsx(e)), specH + scaleH, hair)
            }
        }

        // dB grid
        val top = info[FLOOR] + 62
        val bottom = info[FLOOR] - 8
        fun fy(level: Float) = (specH * (top - level) / (top - bottom)).toFloat().coerceIn(0f, specH)
        var g = ceil(bottom / 10) * 10
        while (g < top) {
            val y = px((specH * (top - g) / (top - bottom)).toFloat())
            hair.color = rgba(0.5, 0.65, 0.9, 0.13)
            c.drawLine(0f, y, w, y, hair)
            text(c, g.toInt().toString(), 3 * dp, y - 2 * dp, 10f, false, rgba(0.6, 0.68, 0.78, 0.7))
            g += 10
        }

        // receiver passband, its shift strip and its draggable edges
        val x0 = fx(mark + info[LO])
        val x1 = fx(mark + info[HI])
        val right = max(x0 + 2 * dp, x1)
        fill.color = rgba(0.35, 0.6, 1.0, 0.22)
        c.drawRect(x0, 0f, right, specH, fill)
        fill.color = rgba(0.45, 0.7, 1.0, 0.35)
        c.drawRect(x0, 0f, right, handleH, fill)
        hair.color = rgba(0.6, 0.8, 1.0, 0.55)
        c.drawLine(px(x0), 0f, px(x0), specH, hair)
        c.drawLine(px(x1), 0f, px(x1), specH, hair)

        if (live) {
            Panel.scopeTraces(db, peak)
        }

        // spectrum trace
        val binW = w / BINS
        val yScale = (specH / (top - bottom)).toFloat()
        val yTop = top.toFloat()
        if (live && info[HAS_DB] != 0.0) {
            if (gradient == null || gradientH != specH) {
                gradientH = specH
                gradient = LinearGradient(0f, 0f, 0f, specH, rgba(0.45, 0.75, 1.0, 0.85), rgba(0.05, 0.25, 0.7, 0.35),
                                          Shader.TileMode.CLAMP)
            }
            stroke.color = rgba(0.85, 0.93, 1.0)
            if (Build.VERSION.SDK_INT >= 29) {
                // from the bottom left corner, along the trace, to the bottom right
                var k = 0
                for (j in 0 until POINTS) {
                    val i = j - 1
                    val x = if (i < 0) 0f else if (i < BINS) (i + 0.5f) * binW else w
                    val y = if (i < 0 || i >= BINS) specH else ((yTop - db[i]) * yScale).coerceIn(0f, specH)
                    strip[k++] = x; strip[k++] = y; strip[k++] = x; strip[k++] = specH
                    lineX[j] = x
                    lineY[j] = y
                }
                fill.shader = gradient
                // the shader is laid out by the same coordinates as the corners
                c.drawVertices(Canvas.VertexMode.TRIANGLE_STRIP, k, strip, 0, strip, 0, null, 0, null, 0, 0, fill)
                fill.shader = null
                drawRibbon(c, POINTS, traceColors)
                c.drawLine(0f, specH, w, specH, stroke)
            } else {                       // Android 9 draws no triangles on a view's canvas
                trace.rewind()
                trace.moveTo(0f, specH)
                for (i in 0 until BINS) {
                    trace.lineTo((i + 0.5f) * binW, fy(db[i]))
                }
                trace.lineTo(w, specH)
                trace.close()
                fill.shader = gradient
                fill.isAntiAlias = true
                c.drawPath(trace, fill)
                fill.shader = null
                fill.isAntiAlias = false
                c.drawPath(trace, stroke)
            }
        }

        // peak hold: a thin line above the trace
        if (live && info[HAS_PEAK] != 0.0) {
            if (Build.VERSION.SDK_INT >= 29) {
                for (i in 0 until BINS) {
                    lineX[i] = (i + 0.5f) * binW
                    lineY[i] = ((yTop - peak[i]) * yScale).coerceIn(0f, specH)
                }
                drawRibbon(c, BINS, peakColors)
            } else {
                trace.rewind()
                for (i in 0 until BINS) {
                    val x = (i + 0.5f) * binW
                    if (i == 0) trace.moveTo(x, fy(peak[i])) else trace.lineTo(x, fy(peak[i]))
                }
                stroke.color = rgba(1.0, 0.78, 0.3, 0.55)
                c.drawPath(trace, stroke)
            }
        }

        // waterfall: the model's pixels, newest row first, stretched to fit
        if (h - wfY > 4 * dp) {
            Panel.scopeWaterfall(waterfall)
            box.set(0f, wfY, w, h)
            c.drawBitmap(waterfall, null, box, image)
        }

        // the other VFO: a dashed passband and marker, red when it is the transmit frequency
        val other = info[OTHER]
        val split = info[SPLIT] != 0.0
        if (abs(other) < rate / 2) {
            val r = if (split) 1.0 else 0.55
            val gr = if (split) 0.45 else 0.75
            val b = if (split) 0.3 else 1.0
            val o0 = fx(other + info[OTHER_LO])
            val o1 = fx(other + info[OTHER_HI])
            val oRight = max(o0 + 2 * dp, o1)
            fill.color = rgba(r, gr, b, if (split) 0.12 else 0.06)
            c.drawRect(o0, 0f, oRight, specH, fill)
            hair.pathEffect = dashes
            hair.color = rgba(r, gr, b, 0.75)
            c.drawRect(px(o0), 0.5f, px(oRight), specH - 0.5f, hair)
            val ox = px(fx(other))
            hair.color = rgba(r, gr, b, 0.5)
            c.drawLine(ox, wfY, ox, h, hair)
            hair.pathEffect = null
            text(c, (if (split) "TX " else "") + (if (info[CUR] != 0.0) "A" else "B"), ox, specH - 4 * dp, 10f, true,
                 rgba(r, gr, b, 0.95), Paint.Align.CENTER)
        }

        // tuned frequency marker
        val cx = px(fx(mark))
        hair.color = rgba(1.0, 0.3, 0.25, 0.95)
        c.drawLine(cx, 0f, cx, specH, hair)
        hair.color = rgba(1.0, 0.3, 0.25, 0.35)
        c.drawLine(cx, wfY, cx, h, hair)

        // CW: the zero-beat marker, dashed, with the pitch a signal there makes
        if (info[CW] != 0.0) {
            hair.pathEffect = cwDashes
            hair.color = rgba(1.0, 0.82, 0.35, 0.9)
            c.drawLine(cx, handleH, cx, specH, hair)
            c.drawLine(cx, wfY, cx, h, hair)
            hair.pathEffect = null
            val pitch = "${info[PITCH].toInt()} Hz"
            val pw = advance(pitch, 10f)
            val beside = max(x1, cx) + 4 * dp          // beside the passband, else its left
            val tx = if (beside + pw < w - 2 * dp) beside else min(x0, cx) - 4 * dp - pw
            fill.color = rgba(0.0, 0.0, 0.0, 0.55)
            c.drawRect(tx - 2 * dp, handleH + 2 * dp, tx + pw + 2 * dp, handleH + 16 * dp, fill)
            text(c, pitch, tx, handleH + 13 * dp, 10f, true, rgba(1.0, 0.82, 0.35, 0.95))
        }

        drawSpots(c, w, specH, center, rate)

        if (!live) {
            text(c, Panel.scopeMessage(), w / 2, specH / 2, 15f, true, rgba(0.7, 0.76, 0.84, 0.8), Paint.Align.CENTER)
        }
    }

    /**
     * Spots: a flag with the callsign along the top of the spectrum, in up to
     * three rows so neighbours do not cover each other, on a faint pole down
     * to the frequency. Spots that do not fit get the pole only.
     */
    private fun drawSpots(c: Canvas, w: Float, specH: Float, center: Double, rate: Double) {
        flags.clear()
        if (spots.isEmpty()) return
        val lo = center - rate / 2
        val hi = center + rate / 2
        val order = spots.indices.filter { spots[it].freq in lo..hi }.sortedBy { spots[it].freq }
        val rows = 3
        val flagH = 16 * dp
        val rowEnd = FloatArray(rows) { -1e9f }
        for (i in order) {
            val sp = spots[i]
            val x = round(((sp.freq - center) / rate * w + w / 2.0).toFloat()) + 0.5f
            val tw = advance(sp.call, 10f) + 8 * dp
            val r = if (sp.pota) 0.3 else 1.0
            val g = if (sp.pota) 0.88 else 0.68
            val b = if (sp.pota) 0.5 else 0.25
            val row = (0 until rows).firstOrNull { x > rowEnd[it] + 2 * dp && x + tw < w } ?: -1
            val y0 = handleH + 3 * dp + max(row, 0) * (flagH + 2 * dp)
            hair.color = rgba(r, g, b, 0.35)
            c.drawLine(x, if (row < 0) handleH + 3 * dp else y0 + flagH, x, specH, hair)
            if (row < 0) continue
            rowEnd[row] = x + tw
            val box = RectF(x, y0, x + tw, y0 + flagH)
            fill.color = rgba(r * 0.25, g * 0.25, b * 0.25, 0.9)
            c.drawRect(box, fill)
            hair.color = rgba(r, g, b, 0.85)
            c.drawRect(box, hair)
            text(c, sp.call, x + 4 * dp, y0 + flagH - 4 * dp, 10f, true, rgba(r, g, b))
            flags.add(Flag(box, i))
        }
    }
}
