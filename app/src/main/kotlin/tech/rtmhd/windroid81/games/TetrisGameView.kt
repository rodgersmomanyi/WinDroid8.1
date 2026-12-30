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

/** Tetris / Block Drop — 7-bag randomizer, wall kicks, ghost piece, hold, scoring & levels. */
class TetrisGameView(context: Context, private val onStatus: (String) -> Unit) : View(context), MetroGame {
    private val cols = 10
    private val rows = 20
    private val board = IntArray(cols * rows)
    private val colors = intArrayOf(
        0,
        0xFF1BA1E2.toInt(), // I
        0xFF0050EF.toInt(), // J
        0xFFFA6800.toInt(), // L
        0xFFE3C800.toInt(), // O
        0xFF60A917.toInt(), // S
        0xFFAA00FF.toInt(), // T
        0xFFE51400.toInt(), // Z
    )
    private val shapes = arrayOf(
        emptyArray(),
        arrayOf(intArrayOf(0, 1), intArrayOf(1, 1), intArrayOf(2, 1), intArrayOf(3, 1)), // I
        arrayOf(intArrayOf(0, 0), intArrayOf(0, 1), intArrayOf(1, 1), intArrayOf(2, 1)), // J
        arrayOf(intArrayOf(2, 0), intArrayOf(0, 1), intArrayOf(1, 1), intArrayOf(2, 1)), // L
        arrayOf(intArrayOf(1, 0), intArrayOf(2, 0), intArrayOf(1, 1), intArrayOf(2, 1)), // O
        arrayOf(intArrayOf(1, 0), intArrayOf(2, 0), intArrayOf(0, 1), intArrayOf(1, 1)), // S
        arrayOf(intArrayOf(1, 0), intArrayOf(0, 1), intArrayOf(1, 1), intArrayOf(2, 1)), // T
        arrayOf(intArrayOf(0, 0), intArrayOf(1, 0), intArrayOf(1, 1), intArrayOf(2, 1)), // Z
    )
    private val bag = ArrayDeque<Int>()
    private var curType = 1
    private var curX = 3
    private var curY = 0
    private var curCells = shapes[1].map { it.copyOf() }.toTypedArray()
    private var holdType = 0
    private var holdUsed = false
    private var score = 0
    private var lines = 0
    private var over = false
    private var sx = 0f
    private var sy = 0f
    private val handler = Handler(Looper.getMainLooper())
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply { color = Color.WHITE; textAlign = Paint.Align.CENTER }

    private val tick = object : Runnable {
        override fun run() {
            if (!over) {
                dropOne()
                invalidate()
                val level = (lines / 10) + 1
                val delay = (600L - (level - 1) * 45L).coerceAtLeast(110L)
                handler.postDelayed(this, delay)
            }
        }
    }

    init {
        restart()
    }

    private fun drawFromBag(): Int {
        if (bag.isEmpty()) {
            val list = (1..7).toMutableList()
            list.shuffle()
            list.forEach { bag.addLast(it) }
        }
        return bag.removeFirst()
    }

    override fun restart() {
        handler.removeCallbacks(tick)
        board.fill(0)
        bag.clear()
        holdType = 0
        holdUsed = false
        score = 0
        lines = 0
        over = false
        spawn()
        updateHud()
        handler.postDelayed(tick, 550L)
        invalidate()
    }

    private fun spawn(forced: Int = 0) {
        curType = if (forced > 0) forced else drawFromBag()
        curCells = shapes[curType].map { it.copyOf() }.toTypedArray()
        curX = 3
        curY = 0
        holdUsed = false
        if (!fits(curCells, curX, curY)) {
            over = true
            Wp81Sounds.gameOver(context)
            GameScores.record(context, "tetris", score)
            updateHud()
        }
    }

    private fun fits(cells: Array<IntArray>, tx: Int, ty: Int): Boolean {
        for (p in cells) {
            val x = tx + p[0]
            val y = ty + p[1]
            if (x !in 0 until cols || y >= rows) return false
            if (y >= 0 && board[y * cols + x] != 0) return false
        }
        return true
    }

    private fun rotate() {
        if (curType == 4 || over) return
        val maxC = if (curType == 1) 3 else 2
        val rot = curCells.map { intArrayOf(maxC - it[1], it[0]) }.toTypedArray()
        for (kick in intArrayOf(0, -1, 1, -2, 2)) {
            if (fits(rot, curX + kick, curY)) {
                curCells = rot
                curX += kick
                return
            }
        }
    }

    private fun hold() {
        if (holdUsed || over) return
        holdUsed = true
        val prev = holdType
        holdType = curType
        spawn(prev)
        invalidate()
    }

    private fun dropOne() {
        if (fits(curCells, curX, curY + 1)) {
            curY++
        } else {
            lock()
        }
    }

    private fun hardDrop() {
        if (over) return
        while (fits(curCells, curX, curY + 1)) {
            curY++
            score += 2
        }
        lock()
        invalidate()
    }

    private fun lock() {
        for (p in curCells) {
            val x = curX + p[0]
            val y = curY + p[1]
            if (y in 0 until rows && x in 0 until cols) board[y * cols + x] = curType
        }
        var cleared = 0
        var r = rows - 1
        while (r >= 0) {
            var full = true
            for (c in 0 until cols) if (board[r * cols + c] == 0) full = false
            if (full) {
                cleared++
                for (yy in r downTo 1) for (c in 0 until cols) board[yy * cols + c] = board[(yy - 1) * cols + c]
                for (c in 0 until cols) board[c] = 0
            } else {
                r--
            }
        }
        if (cleared > 0) {
            lines += cleared
            score += intArrayOf(0, 100, 300, 500, 800)[cleared] * ((lines / 10) + 1)
            Wp81Sounds.gameScore(context)
            GameScores.record(context, "tetris", score)
        }
        updateHud()
        spawn()
    }

    private fun ghostY(): Int {
        var gy = curY
        while (fits(curCells, curX, gy + 1)) gy++
        return gy
    }

    private fun updateHud() {
        onStatus("Score $score · L${lines / 10 + 1} · Lines $lines")
    }

    override fun onPadKey(keyCode: Int, down: Boolean): Boolean {
        if (!down) return false
        when (keyCode) {
            KeyEvent.KEYCODE_DPAD_LEFT -> if (fits(curCells, curX - 1, curY)) curX--
            KeyEvent.KEYCODE_DPAD_RIGHT -> if (fits(curCells, curX + 1, curY)) curX++
            KeyEvent.KEYCODE_DPAD_DOWN -> dropOne()
            KeyEvent.KEYCODE_DPAD_UP, KeyEvent.KEYCODE_BUTTON_A -> rotate()
            KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_SPACE -> hardDrop()
            KeyEvent.KEYCODE_BUTTON_Y, KeyEvent.KEYCODE_BUTTON_L1 -> hold()
            else -> return false
        }
        invalidate()
        return true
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
                if (abs(dx) < 25f && abs(dy) < 25f) {
                    rotate()
                } else if (abs(dx) > abs(dy)) {
                    val step = if (dx > 0) 1 else -1
                    if (fits(curCells, curX + step, curY)) curX += step
                } else if (dy > 60f) {
                    hardDrop()
                } else {
                    hold()
                }
                invalidate()
            }
        }
        return true
    }

    override fun onDraw(c: Canvas) {
        c.drawColor(Color.BLACK)
        val cell = minOf(width.toFloat() / cols, height.toFloat() / rows)
        val ox = (width - cell * cols) / 2f
        val oy = (height - cell * rows) / 2f
        paint.color = 0xFF11131A.toInt()
        c.drawRect(ox, oy, ox + cols * cell, oy + rows * cell, paint)
        // Board cells
        for (r in 0 until rows) for (col in 0 until cols) {
            val t = board[r * cols + col]
            if (t != 0) {
                paint.color = colors[t]
                c.drawRect(ox + col * cell + 2f, oy + r * cell + 2f, ox + (col + 1) * cell - 2f, oy + (r + 1) * cell - 2f, paint)
            }
        }
        // Ghost
        val gy = ghostY()
        paint.color = 0x44FFFFFF
        for (p in curCells) {
            c.drawRect(ox + (curX + p[0]) * cell + 2f, oy + (gy + p[1]) * cell + 2f, ox + (curX + p[0] + 1) * cell - 2f, oy + (gy + p[1] + 1) * cell - 2f, paint)
        }
        // Active piece
        paint.color = colors[curType]
        for (p in curCells) {
            c.drawRect(ox + (curX + p[0]) * cell + 2f, oy + (curY + p[1]) * cell + 2f, ox + (curX + p[0] + 1) * cell - 2f, oy + (curY + p[1] + 1) * cell - 2f, paint)
        }
        if (over) {
            paint.color = 0xB8000000.toInt()
            c.drawRect(ox, oy, ox + cols * cell, oy + rows * cell, paint)
            txt.textSize = cell * 1.4f
            c.drawText("GAME OVER · Tap", width / 2f, height / 2f, txt)
        }
    }

    override fun onPauseGame() = handler.removeCallbacks(tick)
    override fun onResumeGame() {
        if (!over) {
            handler.removeCallbacks(tick)
            handler.postDelayed(tick, 550L)
        }
    }
    override fun onDetachedFromWindow() {
        super.onDetachedFromWindow()
        handler.removeCallbacks(tick)
    }
}
