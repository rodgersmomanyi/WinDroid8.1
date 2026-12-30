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
import kotlin.math.abs
import kotlin.random.Random

/** Snake Classic — grid movement, speed levels, optional wall wrap, swipe & D-pad support. */
class SnakeGameView(context: Context, private val onStatus: (String) -> Unit) : View(context), MetroGame {
    private val cols = 18
    private val rows = 24
    private val snake = ArrayDeque<Pair<Int, Int>>()
    private var dir = 1 // 0=up,1=right,2=down,3=left
    private var nextDir = 1
    private var food = 10 to 10
    private var score = 0
    private var over = false
    private var wrap = false
    private var sx = 0f
    private var sy = 0f
    private val handler = Handler(Looper.getMainLooper())
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val textPaint = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        color = Color.WHITE
        textAlign = Paint.Align.CENTER
        textSize = 48f
    }

    private val tick = object : Runnable {
        override fun run() {
            if (!over) {
                step()
                invalidate()
                val delay = (180L - (score / 40) * 14L).coerceAtLeast(65L)
                handler.postDelayed(this, delay)
            }
        }
    }

    init {
        restart()
    }

    override fun restart() {
        handler.removeCallbacks(tick)
        snake.clear()
        snake.addLast(9 to 12)
        snake.addLast(8 to 12)
        snake.addLast(7 to 12)
        dir = 1
        nextDir = 1
        score = 0
        over = false
        spawnFood()
        updateHud()
        handler.postDelayed(tick, 180L)
        invalidate()
    }

    private fun spawnFood() {
        while (true) {
            val p = Random.nextInt(cols) to Random.nextInt(rows)
            if (p !in snake) {
                food = p
                return
            }
        }
    }

    private fun updateHud() {
        onStatus("Score $score · Best ${GameScores.best(context, "snake")}")
    }

    private fun step() {
        dir = nextDir
        val h = snake.first()
        var nx = h.first + when (dir) { 1 -> 1; 3 -> -1; else -> 0 }
        var ny = h.second + when (dir) { 2 -> 1; 0 -> -1; else -> 0 }
        if (wrap) {
            nx = (nx + cols) % cols
            ny = (ny + rows) % rows
        } else if (nx !in 0 until cols || ny !in 0 until rows) {
            gameOver(); return
        }
        val np = nx to ny
        if (np in snake) {
            gameOver(); return
        }
        snake.addFirst(np)
        if (np == food) {
            score += 10
            Wp81Sounds.gameScore(context)
            GameScores.record(context, "snake", score)
            spawnFood()
            updateHud()
        } else {
            snake.removeLast()
        }
    }

    private fun gameOver() {
        over = true
        Wp81Sounds.gameOver(context)
        GameScores.record(context, "snake", score)
        updateHud()
    }

    private fun setDir(d: Int) {
        if ((dir + 2) % 4 != d) nextDir = d
    }

    override fun onPadKey(keyCode: Int, down: Boolean): Boolean {
        if (!down) return false
        return when (keyCode) {
            KeyEvent.KEYCODE_DPAD_UP -> { setDir(0); true }
            KeyEvent.KEYCODE_DPAD_RIGHT -> { setDir(1); true }
            KeyEvent.KEYCODE_DPAD_DOWN -> { setDir(2); true }
            KeyEvent.KEYCODE_DPAD_LEFT -> { setDir(3); true }
            KeyEvent.KEYCODE_BUTTON_A, KeyEvent.KEYCODE_ENTER -> { if (over) restart(); true }
            KeyEvent.KEYCODE_BUTTON_Y -> { wrap = !wrap; true }
            else -> false
        }
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        when (ev.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                sx = ev.x; sy = ev.y
                if (over) restart()
            }
            MotionEvent.ACTION_UP -> {
                val dx = ev.x - sx
                val dy = ev.y - sy
                if (abs(dx) > 30f || abs(dy) > 30f) {
                    if (abs(dx) > abs(dy)) setDir(if (dx > 0) 1 else 3) else setDir(if (dy > 0) 2 else 0)
                }
            }
        }
        return true
    }

    override fun onDraw(c: Canvas) {
        c.drawColor(Color.BLACK)
        val cell = minOf(width.toFloat() / cols, height.toFloat() / rows)
        val ox = (width - cell * cols) / 2f
        val oy = (height - cell * rows) / 2f
        paint.color = 0xFF141A14.toInt()
        c.drawRect(ox, oy, ox + cell * cols, oy + cell * rows, paint)
        paint.color = 0xFF222E22.toInt()
        for (x in 0..cols) c.drawLine(ox + x * cell, oy, ox + x * cell, oy + rows * cell, paint)
        for (y in 0..rows) c.drawLine(ox, oy + y * cell, ox + cols * cell, oy + y * cell, paint)
        // Food
        paint.color = 0xFFE51400.toInt()
        c.drawRect(ox + food.first * cell + 3f, oy + food.second * cell + 3f, ox + (food.first + 1) * cell - 3f, oy + (food.second + 1) * cell - 3f, paint)
        // Snake
        val accent = Wp81Theme.accentColor(context)
        snake.forEachIndexed { idx, p ->
            paint.color = if (idx == 0) accent else 0xFF60A917.toInt()
            c.drawRect(ox + p.first * cell + 2f, oy + p.second * cell + 2f, ox + (p.first + 1) * cell - 2f, oy + (p.second + 1) * cell - 2f, paint)
        }
        if (over) {
            paint.color = 0xB0000000.toInt()
            c.drawRect(ox, oy, ox + cols * cell, oy + rows * cell, paint)
            textPaint.textSize = cell * 1.4f
            c.drawText("GAME OVER", width / 2f, height / 2f - 10f, textPaint)
            textPaint.textSize = cell * 0.8f
            c.drawText("Score $score · Tap to retry", width / 2f, height / 2f + cell * 1.4f, textPaint)
        }
    }

    override fun onPauseGame() = handler.removeCallbacks(tick)
    override fun onResumeGame() {
        if (!over) {
            handler.removeCallbacks(tick)
            handler.postDelayed(tick, 180L)
        }
    }
    override fun onDetachedFromWindow() {
        super.onDetachedFromWindow()
        handler.removeCallbacks(tick)
    }
}
