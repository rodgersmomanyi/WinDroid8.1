package tech.rtmhd.windroid81.games

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import tech.rtmhd.windroid81.metro.Wp81Sounds
import kotlin.math.abs
import kotlin.random.Random

/** 2048 Metro — classic 4x4 sliding tile puzzle with undo, swipe/D-pad, and WP8.1 palette. */
class Game2048View(context: Context, private val onStatus: (String) -> Unit) : View(context), MetroGame {
    private var board = IntArray(16)
    private var prevBoard: IntArray? = null
    private var prevScore = 0
    private var score = 0
    private var over = false
    private var sx = 0f
    private var sy = 0f
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply {
        textAlign = Paint.Align.CENTER
        isFakeBoldText = true
    }

    init {
        restart()
    }

    override fun restart() {
        board = IntArray(16)
        prevBoard = null
        score = 0
        over = false
        spawn()
        spawn()
        updateHud()
        invalidate()
    }

    private fun undo() {
        val pb = prevBoard ?: return
        board = pb.copyOf()
        score = prevScore
        over = false
        prevBoard = null
        updateHud()
        invalidate()
    }

    private fun updateHud() {
        onStatus("Score $score · Best ${GameScores.best(context, "2048")}")
    }

    private fun spawn() {
        val empties = (0 until 16).filter { board[it] == 0 }
        if (empties.isEmpty()) return
        val i = empties[Random.nextInt(empties.size)]
        board[i] = if (Random.nextFloat() < 0.9f) 2 else 4
    }

    private fun slideLine(line: IntArray): Pair<IntArray, Int> {
        val nz = line.filter { it != 0 }.toMutableList()
        val out = mutableListOf<Int>()
        var gain = 0
        var i = 0
        while (i < nz.size) {
            if (i + 1 < nz.size && nz[i] == nz[i + 1]) {
                val merged = nz[i] * 2
                out.add(merged)
                gain += merged
                i += 2
            } else {
                out.add(nz[i])
                i++
            }
        }
        while (out.size < 4) out.add(0)
        return out.toIntArray() to gain
    }

    private fun move(dir: Int) { // 0=left,1=right,2=up,3=down
        if (over) return
        val snapshot = board.copyOf()
        val oldScore = score
        var moved = false
        var gain = 0
        for (i in 0 until 4) {
            val line = IntArray(4) { k ->
                when (dir) {
                    0 -> board[i * 4 + k]
                    1 -> board[i * 4 + (3 - k)]
                    2 -> board[k * 4 + i]
                    else -> board[(3 - k) * 4 + i]
                }
            }
            val (res, g) = slideLine(line)
            gain += g
            for (k in 0 until 4) {
                val idx = when (dir) {
                    0 -> i * 4 + k
                    1 -> i * 4 + (3 - k)
                    2 -> k * 4 + i
                    else -> (3 - k) * 4 + i
                }
                if (board[idx] != res[k]) moved = true
                board[idx] = res[k]
            }
        }
        if (moved) {
            prevBoard = snapshot
            prevScore = oldScore
            score += gain
            if (gain > 0) Wp81Sounds.gameScore(context)
            GameScores.record(context, "2048", score)
            spawn()
            if (!canMove()) {
                over = true
                Wp81Sounds.gameOver(context)
            }
            updateHud()
            invalidate()
        }
    }

    private fun canMove(): Boolean {
        if (board.any { it == 0 }) return true
        for (r in 0 until 4) for (c in 0 until 4) {
            val v = board[r * 4 + c]
            if (c < 3 && board[r * 4 + c + 1] == v) return true
            if (r < 3 && board[(r + 1) * 4 + c] == v) return true
        }
        return false
    }

    private fun tileColor(v: Int): Int = when (v) {
        0 -> 0xFF222222.toInt()
        2 -> 0xFF1BA1E2.toInt()
        4 -> 0xFF00ABA9.toInt()
        8 -> 0xFF008A00.toInt()
        16 -> 0xFF60A917.toInt()
        32 -> 0xFFA4C400.toInt()
        64 -> 0xFFF0A30A.toInt()
        128 -> 0xFFFA6800.toInt()
        256 -> 0xFFE51400.toInt()
        512 -> 0xFFA20025.toInt()
        1024 -> 0xFFD80073.toInt()
        else -> 0xFF6A00FF.toInt()
    }

    override fun onPadKey(keyCode: Int, down: Boolean): Boolean {
        if (!down) return false
        return when (keyCode) {
            KeyEvent.KEYCODE_DPAD_LEFT -> { move(0); true }
            KeyEvent.KEYCODE_DPAD_RIGHT -> { move(1); true }
            KeyEvent.KEYCODE_DPAD_UP -> { move(2); true }
            KeyEvent.KEYCODE_DPAD_DOWN -> { move(3); true }
            KeyEvent.KEYCODE_BUTTON_B, KeyEvent.KEYCODE_U -> { undo(); true }
            KeyEvent.KEYCODE_BUTTON_A -> { if (over) restart(); true }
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
                if (abs(dx) > 40f || abs(dy) > 40f) {
                    if (abs(dx) > abs(dy)) move(if (dx > 0) 1 else 0) else move(if (dy > 0) 3 else 2)
                }
            }
        }
        return true
    }

    override fun onDraw(c: Canvas) {
        c.drawColor(Color.BLACK)
        val size = minOf(width, height).toFloat() * 0.92f
        val ox = (width - size) / 2f
        val oy = (height - size) / 2f
        val gap = size * 0.028f
        val cell = (size - gap * 5) / 4f
        paint.color = 0xFF141414.toInt()
        c.drawRect(ox, oy, ox + size, oy + size, paint)

        for (r in 0 until 4) {
            for (col in 0 until 4) {
                val v = board[r * 4 + col]
                val l = ox + gap + col * (cell + gap)
                val t = oy + gap + r * (cell + gap)
                paint.color = tileColor(v)
                c.drawRect(l, t, l + cell, t + cell, paint)
                if (v > 0) {
                    txt.color = Color.WHITE
                    txt.textSize = when {
                        v < 100 -> cell * 0.42f
                        v < 1000 -> cell * 0.34f
                        else -> cell * 0.28f
                    }
                    c.drawText(v.toString(), l + cell / 2f, t + cell / 2f + txt.textSize * 0.35f, txt)
                }
            }
        }
        if (over) {
            paint.color = 0xB8000000.toInt()
            c.drawRect(ox, oy, ox + size, oy + size, paint)
            txt.color = Color.WHITE
            txt.textSize = size * 0.085f
            c.drawText("NO MOVES · Tap", width / 2f, height / 2f, txt)
        }
    }
}
