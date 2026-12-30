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
import kotlin.math.abs

/**
 * Chess — complete legal moves including castling, en passant, promotion, check/checkmate/stalemate,
 * plus a responsive minimax alpha-beta AI opponent (or 2-player local mode via top bar toggle).
 */
class ChessGameView(context: Context, private val onStatus: (String) -> Unit) : View(context), MetroGame {
    // Positive = White, Negative = Black: 1=P,2=N,3=B,4=R,5=Q,6=K
    private var board = IntArray(64)
    private var whiteTurn = true
    private var selected = -1
    private var legalFromSel = listOf<Move>()
    private var aiEnabled = true
    private var statusText = "White to move"
    private var gameOver = false
    private var epSquare = -1
    private var castleW = 3 // bit 0=K, bit 1=Q
    private var castleB = 3
    private val handler = Handler(Looper.getMainLooper())
    private val paint = Paint(Paint.ANTI_ALIAS_FLAG)
    private val txt = Paint(Paint.ANTI_ALIAS_FLAG).apply { textAlign = Paint.Align.CENTER }

    data class Move(val from: Int, val to: Int, val epCapture: Int = -1, val promo: Int = 0, val castleRookFrom: Int = -1, val castleRookTo: Int = -1)

    init {
        restart()
    }

    override fun restart() {
        val back = intArrayOf(4, 2, 3, 5, 6, 3, 2, 4)
        board = IntArray(64)
        for (c in 0..7) {
            board[c] = -back[c]
            board[8 + c] = -1
            board[48 + c] = 1
            board[56 + c] = back[c]
        }
        whiteTurn = true
        selected = -1
        legalFromSel = emptyList()
        gameOver = false
        epSquare = -1
        castleW = 3
        castleB = 3
        statusText = "White to move"
        updateHud()
        invalidate()
    }

    private fun updateHud() {
        onStatus("${if (aiEnabled) "vs AI" else "2P"} · $statusText")
    }

    private fun inBounds(r: Int, c: Int) = r in 0..7 && c in 0..7

    private fun isSquareAttacked(b: IntArray, sq: Int, byWhite: Boolean): Boolean {
        val r = sq / 8; val c = sq % 8
        val sign = if (byWhite) 1 else -1
        // Pawns
        val pr = r + if (byWhite) 1 else -1
        if (pr in 0..7) {
            if (c > 0 && b[pr * 8 + c - 1] == sign) return true
            if (c < 7 && b[pr * 8 + c + 1] == sign) return true
        }
        // Knights
        for ((dr, dc) in arrayOf(-2 to -1, -2 to 1, -1 to -2, -1 to 2, 1 to -2, 1 to 2, 2 to -1, 2 to 1)) {
            if (inBounds(r + dr, c + dc) && b[(r + dr) * 8 + (c + dc)] == sign * 2) return true
        }
        // King
        for (dr in -1..1) for (dc in -1..1) if ((dr != 0 || dc != 0) && inBounds(r + dr, c + dc) && b[(r + dr) * 8 + (c + dc)] == sign * 6) return true
        // Sliders
        val dirs = arrayOf(-1 to 0, 1 to 0, 0 to -1, 0 to 1, -1 to -1, -1 to 1, 1 to -1, 1 to 1)
        dirs.forEachIndexed { idx, (dr, dc) ->
            var nr = r + dr; var nc = c + dc
            while (inBounds(nr, nc)) {
                val p = b[nr * 8 + nc]
                if (p != 0) {
                    if (p * sign > 0) {
                        val absP = abs(p)
                        if (absP == 5 || (idx < 4 && absP == 4) || (idx >= 4 && absP == 3)) return true
                    }
                    break
                }
                nr += dr; nc += dc
            }
        }
        return false
    }

    private fun findKing(b: IntArray, white: Boolean): Int {
        val target = if (white) 6 else -6
        return b.indexOfFirst { it == target }
    }

    private fun applyMove(b: IntArray, m: Move): IntArray {
        val nb = b.copyOf()
        val p = nb[m.from]
        nb[m.from] = 0
        if (m.epCapture >= 0) nb[m.epCapture] = 0
        nb[m.to] = if (m.promo != 0) (if (p > 0) m.promo else -m.promo) else p
        if (m.castleRookFrom >= 0) {
            nb[m.castleRookTo] = nb[m.castleRookFrom]
            nb[m.castleRookFrom] = 0
        }
        return nb
    }

    private fun generateMoves(b: IntArray, white: Boolean, ep: Int, cw: Int, cb: Int): List<Move> {
        val moves = mutableListOf<Move>()
        val sign = if (white) 1 else -1
        for (sq in 0 until 64) {
            val p = b[sq]
            if (p * sign <= 0) continue
            val r = sq / 8; val c = sq % 8
            when (abs(p)) {
                1 -> {
                    val dr = if (white) -1 else 1
                    val startR = if (white) 6 else 1
                    val promoR = if (white) 0 else 7
                    if (inBounds(r + dr, c) && b[(r + dr) * 8 + c] == 0) {
                        val to = (r + dr) * 8 + c
                        moves.add(Move(sq, to, promo = if (r + dr == promoR) 5 else 0))
                        if (r == startR && b[(r + 2 * dr) * 8 + c] == 0) moves.add(Move(sq, (r + 2 * dr) * 8 + c))
                    }
                    for (dc in intArrayOf(-1, 1)) {
                        val nr = r + dr; val nc = c + dc
                        if (!inBounds(nr, nc)) continue
                        val to = nr * 8 + nc
                        if (b[to] * sign < 0) moves.add(Move(sq, to, promo = if (nr == promoR) 5 else 0))
                        else if (to == ep) moves.add(Move(sq, to, epCapture = r * 8 + nc))
                    }
                }
                2 -> {
                    for ((dr, dc) in arrayOf(-2 to -1, -2 to 1, -1 to -2, -1 to 2, 1 to -2, 1 to 2, 2 to -1, 2 to 1)) {
                        if (inBounds(r + dr, c + dc) && b[(r + dr) * 8 + c + dc] * sign <= 0) moves.add(Move(sq, (r + dr) * 8 + c + dc))
                    }
                }
                3, 4, 5 -> {
                    val startIdx = if (abs(p) == 3) 4 else 0
                    val endIdx = if (abs(p) == 4) 4 else 8
                    val dirs = arrayOf(-1 to 0, 1 to 0, 0 to -1, 0 to 1, -1 to -1, -1 to 1, 1 to -1, 1 to 1)
                    for (di in startIdx until endIdx) {
                        val (dr, dc) = dirs[di]
                        var nr = r + dr; var nc = c + dc
                        while (inBounds(nr, nc)) {
                            val to = nr * 8 + nc
                            if (b[to] == 0) moves.add(Move(sq, to))
                            else {
                                if (b[to] * sign < 0) moves.add(Move(sq, to))
                                break
                            }
                            nr += dr; nc += dc
                        }
                    }
                }
                6 -> {
                    for (dr in -1..1) for (dc in -1..1) {
                        if ((dr != 0 || dc != 0) && inBounds(r + dr, c + dc) && b[(r + dr) * 8 + c + dc] * sign <= 0)
                            moves.add(Move(sq, (r + dr) * 8 + c + dc))
                    }
                    val rights = if (white) cw else cb
                    val kr = if (white) 7 else 0
                    if (r == kr && c == 4 && !isSquareAttacked(b, sq, !white)) {
                        if ((rights and 1) != 0 && b[kr * 8 + 5] == 0 && b[kr * 8 + 6] == 0 &&
                            !isSquareAttacked(b, kr * 8 + 5, !white) && !isSquareAttacked(b, kr * 8 + 6, !white))
                            moves.add(Move(sq, kr * 8 + 6, castleRookFrom = kr * 8 + 7, castleRookTo = kr * 8 + 5))
                        if ((rights and 2) != 0 && b[kr * 8 + 1] == 0 && b[kr * 8 + 2] == 0 && b[kr * 8 + 3] == 0 &&
                            !isSquareAttacked(b, kr * 8 + 3, !white) && !isSquareAttacked(b, kr * 8 + 2, !white))
                            moves.add(Move(sq, kr * 8 + 2, castleRookFrom = kr * 8 + 0, castleRookTo = kr * 8 + 3))
                    }
                }
            }
        }
        return moves.filter { m ->
            val nb = applyMove(b, m)
            val k = findKing(nb, white)
            k >= 0 && !isSquareAttacked(nb, k, !white)
        }
    }

    private fun commitMove(m: Move) {
        val moving = board[m.from]
        board = applyMove(board, m)
        epSquare = if (abs(moving) == 1 && abs(m.to - m.from) == 16) (m.from + m.to) / 2 else -1
        if (m.from == 60 || m.to == 60) castleW = 0
        if (m.from == 4 || m.to == 4) castleB = 0
        if (m.from == 63 || m.to == 63) castleW = castleW and 2
        if (m.from == 56 || m.to == 56) castleW = castleW and 1
        if (m.from == 7 || m.to == 7) castleB = castleB and 2
        if (m.from == 0 || m.to == 0) castleB = castleB and 1

        whiteTurn = !whiteTurn
        selected = -1
        legalFromSel = emptyList()
        Wp81Sounds.tileTap(context)

        val nextMoves = generateMoves(board, whiteTurn, epSquare, castleW, castleB)
        val inCheck = findKing(board, whiteTurn).let { it >= 0 && isSquareAttacked(board, it, !whiteTurn) }
        if (nextMoves.isEmpty()) {
            gameOver = true
            statusText = if (inCheck) "Checkmate! ${if (!whiteTurn) "White" else "Black"} wins" else "Stalemate"
            if (inCheck && !whiteTurn) GameScores.record(context, "chess", GameScores.best(context, "chess") + 1)
            Wp81Sounds.gameOver(context)
        } else {
            statusText = (if (whiteTurn) "White" else "Black") + (if (inCheck) " (Check!)" else " to move")
        }
        updateHud()
        invalidate()

        if (!gameOver && aiEnabled && !whiteTurn) {
            handler.postDelayed({ runAiMove() }, 180L)
        }
    }

    private fun evalBoard(b: IntArray): Int {
        var s = 0
        for (p in b) s += when (p) {
            1 -> 100; 2 -> 320; 3 -> 330; 4 -> 500; 5 -> 900; 6 -> 20000
            -1 -> -100; -2 -> -320; -3 -> -330; -4 -> -500; -5 -> -900; -6 -> -20000
            else -> 0
        }
        return s
    }

    private fun minimax(b: IntArray, depth: Int, white: Boolean, alpha0: Int, beta0: Int): Int {
        if (depth == 0) return evalBoard(b)
        val moves = generateMoves(b, white, -1, 0, 0)
        if (moves.isEmpty()) return if (white) -15000 else 15000
        var alpha = alpha0
        var beta = beta0
        if (white) {
            var best = -99999
            for (m in moves) {
                val v = minimax(applyMove(b, m), depth - 1, false, alpha, beta)
                if (v > best) best = v
                if (best > alpha) alpha = best
                if (beta <= alpha) break
            }
            return best
        } else {
            var best = 99999
            for (m in moves) {
                val v = minimax(applyMove(b, m), depth - 1, true, alpha, beta)
                if (v < best) best = v
                if (best < beta) beta = best
                if (beta <= alpha) break
            }
            return best
        }
    }

    private fun runAiMove() {
        val moves = generateMoves(board, false, epSquare, castleW, castleB)
        if (moves.isEmpty()) return
        var bestMove = moves.first()
        var bestScore = 99999
        for (m in moves) {
            val sc = minimax(applyMove(board, m), 1, true, -99999, 99999)
            if (sc < bestScore) {
                bestScore = sc
                bestMove = m
            }
        }
        commitMove(bestMove)
    }

    override fun onTouchEvent(ev: MotionEvent): Boolean {
        if (ev.actionMasked != MotionEvent.ACTION_UP) return true
        if (ev.y < 82f) {
            aiEnabled = !aiEnabled
            updateHud(); invalidate()
            return true
        }
        if (gameOver) { restart(); return true }
        val size = minOf(width.toFloat(), height - 90f)
        val sqSz = size / 8f
        val ox = (width - size) / 2f
        val oy = 90f + ((height - 90f) - size) / 2f
        val col = ((ev.x - ox) / sqSz).toInt()
        val row = ((ev.y - oy) / sqSz).toInt()
        if (!inBounds(row, col)) return true
        val sq = row * 8 + col
        legalFromSel.firstOrNull { it.to == sq }?.let {
            commitMove(it)
            return true
        }
        val p = board[sq]
        val sign = if (whiteTurn) 1 else -1
        if (p * sign > 0) {
            selected = sq
            legalFromSel = generateMoves(board, whiteTurn, epSquare, castleW, castleB).filter { it.from == sq }
            invalidate()
        }
        return true
    }

    private fun glyph(p: Int): String = when (p) {
        1 -> "♙"; 2 -> "♘"; 3 -> "♗"; 4 -> "♖"; 5 -> "♕"; 6 -> "♔"
        -1 -> "♟"; -2 -> "♞"; -3 -> "♝"; -4 -> "♜"; -5 -> "♛"; -6 -> "♚"
        else -> ""
    }

    override fun onDraw(c: Canvas) {
        c.drawColor(Color.BLACK)
        paint.color = if (aiEnabled) 0xFF0050EF.toInt() else 0xFF008A00.toInt()
        c.drawRect(24f, 16f, width - 24f, 76f, paint)
        txt.color = Color.WHITE; txt.textSize = 30f
        c.drawText(if (aiEnabled) "Mode: vs AI (tap for 2-Player)" else "Mode: 2-Player Local (tap for AI)", width / 2f, 56f, txt)

        val size = minOf(width.toFloat(), height - 90f)
        val sqSz = size / 8f
        val ox = (width - size) / 2f
        val oy = 90f + ((height - 90f) - size) / 2f
        val targets = legalFromSel.map { it.to }.toSet()

        for (r in 0..7) for (col in 0..7) {
            val sq = r * 8 + col
            val l = ox + col * sqSz
            val t = oy + r * sqSz
            paint.color = when {
                sq == selected -> 0xFF1BA1E2.toInt()
                (r + col) % 2 == 0 -> 0xFFD9C7AE.toInt()
                else -> 0xFF7B5B3E.toInt()
            }
            c.drawRect(l, t, l + sqSz, t + sqSz, paint)
            if (sq in targets) {
                paint.color = 0x8860A917.toInt()
                c.drawCircle(l + sqSz / 2f, t + sqSz / 2f, sqSz * 0.2f, paint)
            }
            val p = board[sq]
            if (p != 0) {
                txt.color = if (p > 0) Color.WHITE else Color.BLACK
                txt.textSize = sqSz * 0.72f
                c.drawText(glyph(p), l + sqSz / 2f, t + sqSz * 0.76f, txt)
            }
        }
    }
}
