package tech.rtmhd.windroid81.games

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.os.Handler
import android.os.Looper
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import kotlin.random.Random

/** Flappy Tile Arcade — 60 FPS gravity & pipes, medal tiers, instant tap/button restart. */
class FlappyGameView(context: Context, private val onStatus: (String) -> Unit) : View(context), MetroGame {
    data class Pipe(var x: Float, val gapY: Float, var scored: Boolean = false)

    private var tileY = 0.45f
    private var vy = 0f
    private val pipes = mutableListOf<Pipe>()
    private var score = 0
    private var started = false
    private var over = false
    private var spawnCounter = 0
    private val handler = Handler(Looper.getMainLooper())
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE; textAlign = Paint.Align.CENTER; isFakeBoldText = true }

    private val loop = object : Runnable {
        override fun run() {
            if (started && !over) step()
            invalidate()
            handler.postDelayed(this, 16L)
        }
    }

    init {
        restart()
        handler.post(loop)
    }

    override fun restart() {
        tileY = 0.45f
        vy = 0f
        pipes.clear()
        score = 0
        started = false
        over = false
        spawnCounter = 0
        updateHud()
    }

    private fun flap() {
        if (over) {
            restart()
            return
        }
        started = true
        vy = -0.0155f
        Wp81Sounds.tileTap(context)
    }

    private fun medal(s: Int): String = when {
        s >= 40 -> "PLATINUM"
        s >= 20 -> "GOLD"
        s >= 10 -> "SILVER"
        s >= 5 -> "BRONZE"
        else -> ""
    }

    private fun updateHud() {
        onStatus("Score $score · Best ${GameScores.best(context, "flappy")}")
    }

    private fun step() {
        vy += 0.00085f
        tileY += vy
        spawnCounter++
        if (spawnCounter >= 95) {
            spawnCounter = 0
            pipes.add(Pipe(1.1f, 0.24f + Random.nextFloat() * 0.45f))
        }
        val tileX = 0.28f
        val gapH = 0.25f
        val rm = mutableListOf<Pipe>()
        for (p in pipes) {
            p.x -= 0.0072f
            if (!p.scored && p.x + 0.06f < tileX) {
                p.scored = true
                score++
                Wp81Sounds.gameScore(context)
                GameScores.record(context, "flappy", score)
                updateHud()
            }
            if (p.x < tileX + 0.045f && p.x + 0.12f > tileX - 0.045f) {
                if (tileY < p.gapY - gapH / 2f || tileY + 0.05f > p.gapY + gapH / 2f) {
                    over = true
                    Wp81Sounds.gameOver(context)
                }
            }
            if (p.x < -0.2f) rm.add(p)
        }
        pipes.removeAll(rm)
        if (tileY < 0f || tileY > 0.96f) {
            over = true
            Wp81Sounds.gameOver(context)
        }
    }

    override fun onPadKey(keyCode: Int, down: Boolean): Boolean {
        if (!down) return false
        if (keyCode == KeyEvent.KEYCODE_BUTTON_A || keyCode == KeyEvent.KEYCODE_DPAD_UP || keyCode == KeyEvent.KEYCODE_SPACE) {
            flap()
            return true
        }
        return false
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked == MotionEvent.ACTION_DOWN) flap()
        return true
    }

    override fun onDraw(c: Canvas) {
        c.drawColor(0xFF0A1424.toInt())
        val gapH = 0.25f
        paint.color = 0xFF008A00.toInt()
        for (p in pipes) {
            val l = p.x * width
            val r = (p.x + 0.12f) * width
            c.drawRect(l, 0f, r, (p.gapY - gapH / 2f) * height, paint)
            c.drawRect(l, (p.gapY + gapH / 2f) * height, r, height.toFloat(), paint)
        }
        // Metro square tile bird
        val accent = Wp81Theme.accentColor(context)
        val ts = width * 0.09f
        val tx = width * 0.28f - ts / 2f
        val ty = tileY * height
        paint.color = accent
        c.drawRect(tx, ty, tx + ts, ty + ts, paint)
        paint.color = Color.WHITE
        c.drawCircle(tx + ts * 0.72f, ty + ts * 0.32f, ts * 0.12f, paint)

        txt.textSize = 72f
        txt.color = Color.WHITE
        c.drawText(score.toString(), width / 2f, 120f, txt)
        if (!started) {
            txt.textSize = 42f
            c.drawText("TAP TO FLAP", width / 2f, height * 0.65f, txt)
        } else if (over) {
            paint.color = 0xB8000000.toInt()
            c.drawRect(0f, 0f, width.toFloat(), height.toFloat(), paint)
            txt.textSize = 56f
            c.drawText("GAME OVER", width / 2f, height * 0.45f, txt)
            val m = medal(score)
            txt.textSize = 36f
            c.drawText("Score $score ${if (m.isNotEmpty()) "· $m" else ""} · Tap to retry", width / 2f, height * 0.54f, txt)
        }
    }

    override fun onPauseGame() = handler.removeCallbacks(loop)
    override fun onResumeGame() {
        handler.removeCallbacks(loop)
        handler.post(loop)
    }
    override fun onDetachedFromWindow() {
        super.onDetachedFromWindow()
        handler.removeCallbacks(loop)
    }
}
