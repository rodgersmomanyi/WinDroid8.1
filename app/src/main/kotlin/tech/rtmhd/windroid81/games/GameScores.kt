package tech.rtmhd.windroid81.games

import android.content.Context
import tech.rtmhd.windroid81.metro.Wp81Theme

/** Persistent high scores & stats for all 8 preinstalled games (powers Games Hub & Live Tile). */
object GameScores {
    fun best(context: Context, id: String): Int =
        Wp81Theme.prefs(context).getInt("game_best_$id", 0)

    fun record(context: Context, id: String, score: Int): Boolean {
        val prev = best(context, id)
        if (score > prev) {
            Wp81Theme.prefs(context).edit().putInt("game_best_$id", score).apply()
            return true
        }
        return false
    }

    fun recordLowerBest(context: Context, id: String, seconds: Int): Boolean {
        val prev = best(context, id)
        if (prev == 0 || seconds < prev) {
            Wp81Theme.prefs(context).edit().putInt("game_best_$id", seconds).apply()
            return true
        }
        return false
    }
}

interface MetroGame {
    fun restart()
    fun onPadKey(keyCode: Int, down: Boolean): Boolean = false
    fun onPauseGame() {}
    fun onResumeGame() {}
}
