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
import kotlin.math.abs

/** Brick Breaker — 5 Metro brick levels, paddle physics, multi-ball & wide-paddle power-ups. */
class BrickBreakerGameView(context: Context, private val onStatus: (String) -> Unit) : View(context), MetroGame {
    data class Ball(var x: Float, var y: Float, var vx: Float, var vy: Float)
    data class Brick(val r: Int, val c: Int, var alive: Boolean, val color: Int)
    data class PowerUp(var x: Float, var y: Float, val kind: Int) // 0=multi, 1=wide, 2=life

    private val bricks = mutableListOf<Brick>()
    private val balls = mutableListOf<Ball>()
    private val powers = mutableListOf<PowerUp>()
    private var paddleX = 0.5f
    private var paddleW = 0.24f
    private var score = 0
    private var lives = 3
    private var level = 1
    private var over = false
    private val handler = Handler(Looper.getMainLooper())
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE; textAlign = Paint.Align.CENTER }

    private val loop = object : Runnable {
        override fun run() {
            if (!over && width > 0 && height > 0) {
                step()
                invalidate()
            }
            handler.postDelayed(this, 16L)
        }
    }

    init {
        restart()
        handler.post(loop)
    }

    override fun restart() {
        score = 0
        lives = 3
        level = 1
        over = false
        paddleW = 0.24f
        loadLevel(1)
        resetBall()
        updateHud()
    }

    private fun loadLevel(lvl: Int) {
        bricks.clear()
        powers.clear()
        val palette = intArrayOf(0xFFE51400.toInt(), 0xFFFA6800.toInt(), 0xFFF0A30A.toInt(), 0xFF60A917.toInt(), 0xFF1BA1E2.toInt())
        val rows = (4 + lvl).coerceAtMost(8)
        for (r in 0 until rows) for (c in 0 until 8) {
            if (lvl % 2 == 0 && (r + c) % 3 == 0) continue
            bricks.add(Brick(r, c, true, palette[r % palette.size]))
        }
    }

    private fun resetBall() {
        balls.clear()
        balls.add(Ball(0.5f, 0.72f, 0.008f, -0.011f))
    }

    private fun updateHud() {
        onStatus("L$level · Score $score · ♥$lives")
    }

    private fun step() {
        val py = 0.88f
        val bh = 0.036f
        val bw = 1f / 8f
        val removeBalls = mutableListOf<Ball>()
        for (b in balls) {
            b.x += b.vx
            b.y += b.vy
            if (b.x < 0.02f || b.x > 0.98f) b.vx = -b.vx
            if (b.y < 0.02f) b.vy = abs(b.vy)
            if (b.vy > 0 && b.y >= py - 0.02f && b.y <= py + 0.03f && abs(b.x - paddleX) <= paddleW / 2f + 0.02f) {
                b.vy = -abs(b.vy)
                b.vx = ((b.x - paddleX) / (paddleW / 2f)) * 0.013f
            }
            for (br in bricks) {
                if (!br.alive) continue
                val bl = br.c * bw
                val bt = 0.09f + br.r * bh
                if (b.x in bl..(bl + bw) && b.y in bt..(bt + bh)) {
                    br.alive = false
                    b.vy = -b.vy
                    score += 10
                    Wp81Sounds.gameScore(context)
                    GameScores.record(context, "brick", score)
                    if (score % 70 == 0) powers.add(PowerUp(bl + bw / 2f, bt + bh, (score / 70) % 3))
                    updateHud()
                    break
                }
            }
            if (b.y > 1.02f) removeBalls.add(b)
        }
        balls.removeAll(removeBalls)
        if (balls.isEmpty()) {
            lives--
            if (lives <= 0) {
                over = true
                Wp81Sounds.gameOver(context)
            } else {
                resetBall()
            }
            updateHud()
        }
        val rmPow = mutableListOf<PowerUp>()
        for (p in powers) {
            p.y += 0.007f
            if (p.y in (py - 0.02f)..(py + 0.04f) && abs(p.x - paddleX) <= paddleW / 2f + 0.03f) {
                when (p.kind) {
                    0 -> if (balls.size < 4) balls.add(Ball(paddleX, py - 0.04f, -0.009f, -0.011f))
                    1 -> paddleW = (paddleW + 0.07f).coerceAtMost(0.45f)
                    2 -> lives++
                }
                rmPow.add(p)
                updateHud()
            } else if (p.y > 1.05f) rmPow.add(p)
        }
        powers.removeAll(rmPow)

        if (bricks.none { it.alive }) {
            level = (level % 5) + 1
            loadLevel(level)
            resetBall()
            updateHud()
        }
    }

    override fun onPadKey(keyCode: Int, down: Boolean): Boolean {
        if (!down) return false
        when (keyCode) {
            KeyEvent.KEYCODE_DPAD_LEFT -> paddleX = (paddleX - 0.08f).coerceIn(paddleW / 2f, 1f - paddleW / 2f)
            KeyEvent.KEYCODE_DPAD_RIGHT -> paddleX = (paddleX + 0.08f).coerceIn(paddleW / 2f, 1f - paddleW / 2f)
            KeyEvent.KEYCODE_BUTTON_A -> if (over) restart()
            else -> return false
        }
        return true
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (over && ev.actionMasked == MotionEvent.ACTION_UP) {
            restart()
            return true
        }
        paddleX = (ev.x / width.coerceAtLeast(1)).coerceIn(paddleW / 2f, 1f - paddleW / 2f)
        return true
    }

    override fun onDraw(c: Canvas) {
        c.drawColor(Color.BLACK)
        val bw = width / 8f
        val bh = height * 0.036f
        for (br in bricks) {
            if (!br.alive) continue
            paint.color = br.color
            c.drawRect(br.c * bw + 3f, height * 0.09f + br.r * bh + 3f, (br.c + 1) * bw - 3f, height * 0.09f + (br.r + 1) * bh - 3f, paint)
        }
        // Power-ups
        for (p in powers) {
            paint.color = when (p.kind) { 0 -> 0xFF1BA1E2.toInt(); 1 -> 0xFFF0A30A.toInt(); else -> 0xFFD80073.toInt() }
            c.drawCircle(p.x * width, p.y * height, 14f, paint)
        }
        // Paddle
        paint.color = Color.WHITE
        val pl = (paddleX - paddleW / 2f) * width
        val pr = (paddleX + paddleW / 2f) * width
        val py = height * 0.88f
        c.drawRect(pl, py, pr, py + 20f, paint)
        // Balls
        paint.color = 0xFF1BA1E2.toInt()
        for (b in balls) c.drawCircle(b.x * width, b.y * height, 14f, paint)
        if (over) {
            paint.color = 0xB8000000.toInt()
            c.drawRect(0f, 0f, width.toFloat(), height.toFloat(), paint)
            txt.textSize = 54f
            c.drawText("GAME OVER · Tap to retry", width / 2f, height / 2f, txt)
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
