package tech.rtmhd.windroid81.games

import android.content.Context
import android.graphics.Canvas
import android.graphics.Color
import android.graphics.Paint
import android.view.MotionEvent
import android.view.View
import tech.rtmhd.windroid81.metro.Wp81Sounds

/** Klondike Solitaire — 52-card deck, 7 tableau piles, stock/waste, 4 foundations, tap-to-move. */
class SolitaireGameView(context: Context, private val onStatus: (String) -> Unit) : View(context), MetroGame {
    data class Card(val suit: Int, val rank: Int, var faceUp: Boolean = false) {
        val red: Boolean get() = suit == 1 || suit == 2
        fun label(): String {
            val r = when (rank) { 1 -> "A"; 11 -> "J"; 12 -> "Q"; 13 -> "K"; else -> rank.toString() }
            val s = arrayOf("♣", "♦", "♥", "♠")[suit]
            return "$r$s"
        }
    }

    private val stock = mutableListOf<Card>()
    private val waste = mutableListOf<Card>()
    private val found = Array(4) { mutableListOf<Card>() }
    private val tab = Array(7) { mutableListOf<Card>() }
    private var moves = 0
    private var won = false
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER; isFakeBoldText = true }

    init {
        restart()
    }

    override fun restart() {
        stock.clear(); waste.clear()
        found.forEach { it.clear() }
        tab.forEach { it.clear() }
        moves = 0
        won = false
        val deck = MutableList(52) { i -> Card(i / 13, (i % 13) + 1, false) }.apply { shuffle() }
        var idx = 0
        for (p in 0 until 7) {
            for (k in 0..p) {
                val c = deck[idx++]
                c.faceUp = (k == p)
                tab[p].add(c)
            }
        }
        while (idx < 52) stock.add(deck[idx++])
        updateHud()
        invalidate()
    }

    private fun updateHud() {
        val done = found.sumOf { it.size }
        onStatus("Cards $done/52 · Moves $moves")
    }

    private fun canPlaceFoundation(c: Card, fIdx: Int): Boolean {
        val pile = found[fIdx]
        return if (pile.isEmpty()) c.rank == 1 else pile.last().suit == c.suit && pile.last().rank + 1 == c.rank
    }

    private fun canPlaceTableau(c: Card, tIdx: Int): Boolean {
        val pile = tab[tIdx]
        return if (pile.isEmpty()) c.rank == 13 else pile.last().faceUp && pile.last().red != c.red && pile.last().rank == c.rank + 1
    }

    private fun tryAutoMoveFrom(list: MutableList<Card>, startIdx: Int): Boolean {
        val moving = list.subList(startIdx, list.size).toList()
        if (moving.size == 1) {
            val c = moving[0]
            for (f in 0 until 4) {
                if (canPlaceFoundation(c, f)) {
                    found[f].add(c)
                    list.removeAt(startIdx)
                    if (list.isNotEmpty()) list.last().faceUp = true
                    moves++
                    Wp81Sounds.gameScore(context)
                    checkWin()
                    return true
                }
            }
        }
        for (t in 0 until 7) {
            if (tab[t] === list) continue
            if (canPlaceTableau(moving.first(), t)) {
                tab[t].addAll(moving)
                repeat(moving.size) { list.removeAt(list.lastIndex) }
                if (list.isNotEmpty()) list.last().faceUp = true
                moves++
                Wp81Sounds.tileTap(context)
                return true
            }
        }
        return false
    }

    private fun checkWin() {
        if (found.sumOf { it.size } == 52) {
            won = true
            GameScores.recordLowerBest(context, "solitaire", moves.coerceAtLeast(1))
        }
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked != MotionEvent.ACTION_UP) return true
        if (won) { restart(); return true }
        val cw = width / 7f
        val ch = cw * 1.38f
        val topY = 20f
        if (ev.y < topY + ch + 12f) {
            val col = (ev.x / cw).toInt().coerceIn(0, 6)
            if (col == 0) {
                if (stock.isNotEmpty()) {
                    val c = stock.removeAt(stock.lastIndex).apply { faceUp = true }
                    waste.add(c)
                } else {
                    while (waste.isNotEmpty()) stock.add(waste.removeAt(waste.lastIndex).apply { faceUp = false })
                }
                moves++
                Wp81Sounds.tileTap(context)
            } else if (col == 1 && waste.isNotEmpty()) {
                tryAutoMoveFrom(waste, waste.lastIndex)
            }
            updateHud(); invalidate()
            return true
        }
        val col = (ev.x / cw).toInt().coerceIn(0, 6)
        val pile = tab[col]
        if (pile.isNotEmpty()) {
            val baseY = topY + ch + 28f
            val step = (height - baseY - ch).coerceAtLeast(120f) / 14f
            val hit = ((ev.y - baseY) / step).toInt().coerceIn(0, pile.lastIndex)
            val idx = if (pile[hit].faceUp) hit else pile.indexOfFirst { it.faceUp }.takeIf { it >= 0 } ?: return true
            if (pile[idx].faceUp) {
                tryAutoMoveFrom(pile, idx)
                updateHud(); invalidate()
            }
        }
        return true
    }

    private fun drawCard(c: Canvas, x: Float, y: Float, w: Float, h: Float, card: Card) {
        paint.color = if (card.faceUp) Color.WHITE else 0xFF0050EF.toInt()
        c.drawRect(x + 2f, y + 2f, x + w - 2f, y + h - 2f, paint)
        paint.color = 0xFF333333.toInt()
        paint.style = Paint.Style.STROKE
        paint.strokeWidth = 2f
        c.drawRect(x + 2f, y + 2f, x + w - 2f, y + h - 2f, paint)
        paint.style = Paint.Style.FILL
        if (card.faceUp) {
            txt.color = if (card.red) 0xFFE51400.toInt() else 0xFF111111.toInt()
            txt.textSize = w * 0.27f
            c.drawText(card.label(), x + w / 2f, y + h * 0.3f, txt)
            txt.textSize = w * 0.34f
            c.drawText(card.label(), x + w / 2f, y + h * 0.65f, txt)
        }
    }

    override fun onDraw(c: Canvas) {
        c.drawColor(0xFF0B4F2B.toInt())
        val cw = width / 7f
        val ch = cw * 1.38f
        val topY = 20f
        // Stock
        paint.color = 0x44FFFFFF
        c.drawRect(4f, topY + 2f, cw - 4f, topY + ch - 2f, paint)
        if (stock.isNotEmpty()) drawCard(c, 2f, topY, cw - 2f, ch, Card(0, 1, false))
        else { txt.color = Color.WHITE; txt.textSize = cw * 0.35f; c.drawText("↻", cw / 2f, topY + ch / 2f + 10f, txt) }
        // Waste
        if (waste.isNotEmpty()) drawCard(c, cw, topY, cw - 2f, ch, waste.last())
        // Foundations
        for (f in 0 until 4) {
            val fx = (f + 3) * cw
            paint.color = 0x33FFFFFF
            c.drawRect(fx + 2f, topY + 2f, fx + cw - 2f, topY + ch - 2f, paint)
            if (found[f].isNotEmpty()) drawCard(c, fx, topY, cw - 2f, ch, found[f].last())
        }
        // Tableau
        val baseY = topY + ch + 28f
        val step = ((height - baseY - ch) / 14f).coerceIn(24f, 44f)
        for (p in 0 until 7) {
            val px = p * cw
            paint.color = 0x22FFFFFF
            c.drawRect(px + 2f, baseY + 2f, px + cw - 2f, baseY + ch - 2f, paint)
            tab[p].forEachIndexed { i, card ->
                drawCard(c, px, baseY + i * step, cw - 2f, ch, card)
            }
        }
        if (won) {
            paint.color = 0xB8000000.toInt()
            c.drawRect(0f, 0f, width.toFloat(), height.toFloat(), paint)
            txt.color = Color.WHITE; txt.textSize = width * 0.08f
            c.drawText("YOU WIN! Tap to replay", width / 2f, height / 2f, txt)
        }
    }
}
