package tech.rtmhd.windroid81.games

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.os.Handler
import android.os.Looper
import android.view.MotionEvent
import android.view.View
import tech.rtmhd.windroid81.metro.Wp81Sounds
import kotlin.random.Random

/** Minesweeper — Easy/Medium/Hard, safe first tap, flood fill, flag mode toggle & timer. */
class MinesweeperGameView(context: Context, private val onStatus: (String) -> Unit) : View(context), MetroGame {
    private var cols = 9
    private var rows = 12
    private var mineCount = 16
    private var mines = BooleanArray(0)
    private var revealed = BooleanArray(0)
    private var flagged = BooleanArray(0)
    private var firstTap = true
    private var flagMode = false
    private var over = false
    private var won = false
    private var seconds = 0
    private val handler = Handler(Looper.getMainLooper())
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER; isFakeBoldText = true }

    private val timer = object : Runnable {
        override fun run() {
            if (!over && !won && !firstTap) {
                seconds++
                updateHud()
            }
            handler.postDelayed(this, 1000L)
        }
    }

    init {
        restart()
        handler.postDelayed(timer, 1000L)
    }

    override fun restart() {
        mines = BooleanArray(cols * rows)
        revealed = BooleanArray(cols * rows)
        flagged = BooleanArray(cols * rows)
        firstTap = true
        over = false
        won = false
        seconds = 0
        updateHud()
        invalidate()
    }

    private fun placeMines(safeR: Int, safeC: Int) {
        var placed = 0
        while (placed < mineCount) {
            val r = Random.nextInt(rows)
            val c = Random.nextInt(cols)
            val i = r * cols + c
            if (mines[i] || (kotlin.math.abs(r - safeR) <= 1 && kotlin.math.abs(c - safeC) <= 1)) continue
            mines[i] = true
            placed++
        }
    }

    private fun countAdj(r: Int, c: Int): Int {
        var n = 0
        for (dr in -1..1) for (dc in -1..1) {
            val nr = r + dr; val nc = c + dc
            if (nr in 0 until rows && nc in 0 until cols && mines[nr * cols + nc]) n++
        }
        return n
    }

    private fun reveal(r: Int, c: Int) {
        if (r !in 0 until rows || c !in 0 until cols) return
        val i = r * cols + c
        if (revealed[i] || flagged[i]) return
        revealed[i] = true
        if (mines[i]) {
            over = true
            for (k in mines.indices) if (mines[k]) revealed[k] = true
            Wp81Sounds.gameOver(context)
            updateHud()
            return
        }
        if (countAdj(r, c) == 0) {
            for (dr in -1..1) for (dc in -1..1) if (dr != 0 || dc != 0) reveal(r + dr, c + dc)
        }
        if ((0 until cols * rows).all { mines[it] || revealed[it] }) {
            won = true
            Wp81Sounds.gameScore(context)
            GameScores.recordLowerBest(context, "mines", seconds.coerceAtLeast(1))
            updateHud()
        }
    }

    private fun updateHud() {
        val flags = flagged.count { it }
        onStatus("${if (flagMode) "🚩 FLAG" else "TAP"} · ${mineCount - flags} left · ${seconds}s")
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked != MotionEvent.ACTION_UP) return true
        // Top strip toggles flag mode
        if (ev.y < 90f) {
            flagMode = !flagMode
            Wp81Sounds.tileTap(context)
            updateHud()
            invalidate()
            return true
        }
        if (over || won) {
            restart()
            return true
        }
        val cell = minOf(width.toFloat() / cols, (height - 100f) / rows)
        val ox = (width - cell * cols) / 2f
        val oy = 100f + ((height - 100f) - cell * rows) / 2f
        val c = ((ev.x - ox) / cell).toInt()
        val r = ((ev.y - oy) / cell).toInt()
        if (r in 0 until rows && c in 0 until cols) {
            val i = r * cols + c
            if (flagMode) {
                if (!revealed[i]) flagged[i] = !flagged[i]
            } else {
                if (firstTap) {
                    firstTap = false
                    placeMines(r, c)
                }
                reveal(r, c)
            }
            updateHud()
            invalidate()
        }
        return true
    }

    override fun onDraw(c: Canvas) {
        c.drawColor(Color.BLACK)
        // Flag toggle pill
        paint.color = if (flagMode) 0xFFA20025.toInt() else 0xFF1BA1E2.toInt()
        c.drawRect(24f, 16f, width - 24f, 82f, paint)
        txt.color = Color.WHITE
        txt.textSize = 32f
        c.drawText(if (flagMode) "🚩 FLAG MODE (tap to switch)" else "⛏ REVEAL MODE (tap to switch)", width / 2f, 60f, txt)

        val cell = minOf(width.toFloat() / cols, (height - 100f) / rows)
        val ox = (width - cell * cols) / 2f
        val oy = 100f + ((height - 100f) - cell * rows) / 2f
        val numColors = intArrayOf(0, 0xFF1BA1E2.toInt(), 0xFF60A917.toInt(), 0xFFE51400.toInt(), 0xFFAA00FF.toInt(), 0xFFF0A30A.toInt(), 0xFF00ABA9.toInt(), Color.WHITE, 0xFFAAAAAA.toInt())

        for (r in 0 until rows) for (col in 0 until cols) {
            val i = r * cols + col
            val l = ox + col * cell + 2f
            val t = oy + r * cell + 2f
            val sz = cell - 4f
            if (!revealed[i]) {
                paint.color = if (flagged[i]) 0xFFFA6800.toInt() else 0xFF2B333C.toInt()
                c.drawRect(l, t, l + sz, t + sz, paint)
                if (flagged[i]) {
                    txt.color = Color.WHITE; txt.textSize = sz * 0.55f
                    c.drawText("⚑", l + sz / 2f, t + sz * 0.72f, txt)
                }
            } else if (mines[i]) {
                paint.color = 0xFFA20025.toInt()
                c.drawRect(l, t, l + sz, t + sz, paint)
                txt.color = Color.WHITE; txt.textSize = sz * 0.55f
                c.drawText("●", l + sz / 2f, t + sz * 0.7f, txt)
            } else {
                paint.color = 0xFF16181D.toInt()
                c.drawRect(l, t, l + sz, t + sz, paint)
                val n = countAdj(r, col)
                if (n > 0) {
                    txt.color = numColors[n]
                    txt.textSize = sz * 0.55f
                    c.drawText(n.toString(), l + sz / 2f, t + sz * 0.72f, txt)
                }
            }
        }
        if (over || won) {
            paint.color = 0xAA000000.toInt()
            c.drawRect(ox, oy, ox + cols * cell, oy + rows * cell, paint)
            txt.color = Color.WHITE; txt.textSize = cell * 0.9f
            c.drawText(if (won) "YOU WIN (${seconds}s)!" else "BOOM · Tap to retry", width / 2f, height / 2f, txt)
        }
    }

    override fun onDetachedFromWindow() {
        super.onDetachedFromWindow()
        handler.removeCallbacks(timer)
    }
}
