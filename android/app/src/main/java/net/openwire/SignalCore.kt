package net.openwire

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.graphics.RadialGradient
import android.graphics.RectF
import android.graphics.Shader
import android.graphics.SweepGradient
import android.view.View
import kotlin.math.abs
import kotlin.math.cos
import kotlin.math.min
import kotlin.math.sin

/**
 * The hero readout: a precision ring driven by the real output level.
 *
 * Track ring, 72 graduations, a 270-degree value arc with a mint-to-cyan sweep,
 * and two pulse rings while live. Everything is drawn, nothing is a bitmap, so
 * it stays sharp at any density.
 */
class SignalCore(context: Context) : View(context) {

    private val d = resources.displayMetrics.density
    private fun dp(v: Float) = v * d

    private var level = 0f
    private var target = 0f
    private var live = false
    private var scanning = false
    private var phase = 0f

    private val accent = 0xFF6EE7B7.toInt()
    private val accent2 = 0xFF38BDF8.toInt()
    private val stroke = 0xFF1B242E.toInt()

    private val track = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(1.6f)
        color = stroke
    }

    private val tick = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        strokeWidth = dp(1.8f)
        strokeCap = Paint.Cap.ROUND
        color = stroke
    }

    private val arc = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(3.5f)
        strokeCap = Paint.Cap.ROUND
    }

    private val pulse = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        style = Paint.Style.STROKE
        strokeWidth = dp(1.2f)
    }

    private val glow = Paint(Paint.ANTI_ALIAS_FLAG)

    private val oval = RectF()

    fun setLevel(value: Float) {
        target = value.coerceIn(0f, 1f)
        if (!live) level += (target - level) * 0.35f
    }

    fun setLive(value: Boolean) {
        if (live != value) {
            live = value
            phase = 0f
            invalidate()
        }
    }

    fun setScanning(value: Boolean) {
        if (scanning != value) {
            scanning = value
            invalidate()
        }
    }

    override fun onDraw(canvas: Canvas) {
        val w = width.toFloat()
        val h = height.toFloat()
        if (w <= 0f || h <= 0f) return

        val cx = w / 2f
        val cy = h / 2f
        val radius = min(w, h) / 2f * 0.72f

        // Level eases toward the measured RMS; a hard value flickers.
        level += (target - level) * 0.22f
        if (abs(target - level) < 0.004f) level = target

        // Soft core glow while audio is flowing.
        if (live) {
            glow.shader = RadialGradient(
                cx, cy, radius * 1.25f,
                intArrayOf(
                    Color.argb((26 * level).toInt() + 8, 0x6E, 0xE7, 0xB7),
                    Color.TRANSPARENT
                ),
                null, Shader.TileMode.CLAMP
            )
            canvas.drawCircle(cx, cy, radius * 1.25f, glow)
        }

        // Track.
        oval.set(cx - radius, cy - radius, cx + radius, cy + radius)
        canvas.drawCircle(cx, cy, radius, track)

        // Graduations, 72 of them, just outside the track.
        val ticks = 72
        for (i in 0 until ticks) {
            val angle = Math.toRadians((i * 360.0 / ticks) - 90.0)
            val active = i < (level * ticks).toInt()
            tick.color = if (active) blend(accent, accent2, i / ticks.toFloat()) else stroke
            tick.alpha = if (active) 235 else 90
            val r0 = radius + dp(5f)
            val r1 = radius + dp(if (active) 11f else 8f)
            canvas.drawLine(
                cx + (cos(angle) * r0).toFloat(), cy + (sin(angle) * r0).toFloat(),
                cx + (cos(angle) * r1).toFloat(), cy + (sin(angle) * r1).toFloat(),
                tick
            )
        }

        // Value arc: 270 degrees, starting bottom-left. At zero level a round
        // cap still paints a dot at the arc origin, which read as a stray pixel.
        val startAngle = 135f
        if (level > 0.004f) {
            arc.shader = SweepGradient(
                cx, cy,
                intArrayOf(accent, accent2, accent),
                floatArrayOf(0f, 0.55f, 1f)
            )
            arc.alpha = 255
            val inner = radius - dp(7f)
            oval.set(cx - inner, cy - inner, cx + inner, cy + inner)
            canvas.drawArc(oval, startAngle, 270f * level, false, arc)
        }

        // Pulse rings: two, half a cycle apart, fading as they expand.
        if (live) {
            for (i in 0 until 2) {
                val t = ((phase + i * 0.5f) % 1f)
                val r = radius * (0.30f + 0.62f * t)
                pulse.color = accent
                pulse.alpha = ((1f - t) * 70f).toInt()
                canvas.drawCircle(cx, cy, r, pulse)
            }
        }

        // Scanning: a short bright arc chasing the ring.
        if (scanning && !live) {
            arc.shader = null
            arc.color = accent2
            arc.alpha = 200
            val sweep = 46f
            val inner2 = radius - dp(7f)
            oval.set(cx - inner2, cy - inner2, cx + inner2, cy + inner2)
            canvas.drawArc(oval, phase * 360f, sweep, false, arc)
        }

        if (live || scanning) {
            phase = (phase + if (scanning && !live) 0.022f else 0.011f) % 1f
            postInvalidateOnAnimation()
        }
    }

    private fun blend(a: Int, b: Int, t: Float): Int {
        val ar = (a shr 16) and 0xFF
        val ag = (a shr 8) and 0xFF
        val ab = a and 0xFF
        val br = (b shr 16) and 0xFF
        val bg = (b shr 8) and 0xFF
        val bb = b and 0xFF
        val r = (ar + (br - ar) * t).toInt()
        val g = (ag + (bg - ag) * t).toInt()
        val bl = (ab + (bb - ab) * t).toInt()
        return Color.rgb(r, g, bl)
    }
}
