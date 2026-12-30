package tech.rtmhd.windroid81.games

import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.ViewGroup
import android.widget.GridLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import tech.rtmhd.windroid81.store.AppHubActivity

/**
 * Classic Windows Phone 8.1 Xbox Games Hub showing all 8 preinstalled playable native games
 * plus direct entry to sideloaded WP8.1 XAP / APPX games.
 */
class GamesHubActivity : Activity() {
    data class GameDef(val id: String, val title: String, val desc: String, val glyph: String, val color: Int, val unit: String = "pts")

    companion object {
        val GAMES = listOf(
            GameDef("snake", "Snake Classic", "Grid arcade · levels & wrap", "🐍", 0xFF008A00.toInt()),
            GameDef("2048", "2048 Metro", "Swipe/D-pad · undo", "2048", 0xFFF0A30A.toInt()),
            GameDef("tetris", "Block Drop", "7-bag Tetris · ghost & hold", "▦", 0xFF1BA1E2.toInt()),
            GameDef("mines", "Minesweeper", "Easy/Med/Hard · flag mode", "💣", 0xFFA20025.toInt(), "s"),
            GameDef("solitaire", "Solitaire", "Klondike 52-card · undo", "♠", 0xFF0050EF.toInt()),
            GameDef("chess", "Chess", "Legal moves · AI & 2P", "♞", 0xFF647687.toInt()),
            GameDef("brick", "Brick Breaker", "5 Metro levels · power-ups", "🧱", 0xFFFA6800.toInt()),
            GameDef("flappy", "Flappy Tile", "60 FPS arcade · medals", "▲", 0xFFD80073.toInt()),
        )
    }

    private lateinit var grid: GridLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@GamesHubActivity, 14)
            setPadding(p, Wp81Theme.dp(this@GamesHubActivity, 18), p, p)
        }
        val title = TextView(this).apply {
            text = "games hub"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 30f)
            typeface = Wp81Theme.lightTypeface()
        }
        val sub = TextView(this).apply {
            text = "8 preinstalled native games · touch, swipe & gamepad ready"
            setTextColor(Wp81Theme.subColor(this@GamesHubActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
        }
        root.addView(title)
        root.addView(sub)

        grid = GridLayout(this).apply { columnCount = 2 }
        val scroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            addView(grid)
        }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f).apply {
            topMargin = Wp81Theme.dp(this@GamesHubActivity, 12)
        })

        val xapBtn = TextView(this).apply {
            text = "⊞  Import more WP8.1 .XAP / .APPX games →"
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            typeface = Wp81Theme.semiTypeface()
            gravity = Gravity.CENTER
            background = ColorDrawable(0xFF008A00.toInt())
            val p = Wp81Theme.dp(this@GamesHubActivity, 12)
            setPadding(p, p, p, p)
            setOnClickListener {
                Wp81Sounds.tileTap(this@GamesHubActivity)
                startActivity(Intent(this@GamesHubActivity, AppHubActivity::class.java))
            }
        }
        root.addView(xapBtn, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@GamesHubActivity, 8)
        })

        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
    }

    override fun onResume() {
        super.onResume()
        populate()
    }

    private fun populate() {
        grid.removeAllViews()
        val gap = Wp81Theme.dp(this, 8)
        val tileW = (resources.displayMetrics.widthPixels - Wp81Theme.dp(this, 28) - gap) / 2
        val tileH = Wp81Theme.dp(this, 132)
        for (g in GAMES) {
            val best = GameScores.best(this, g.id)
            val card = LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                background = ColorDrawable(g.color)
                val p = Wp81Theme.dp(this@GamesHubActivity, 12)
                setPadding(p, p, p, p)
                setOnClickListener {
                    Wp81Sounds.tileTap(this@GamesHubActivity)
                    startActivity(Intent(this@GamesHubActivity, GameHostActivity::class.java).putExtra(GameHostActivity.EXTRA_GAME_ID, g.id))
                }
            }
            val top = TextView(this).apply {
                text = g.glyph
                setTextColor(Color.WHITE)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, if (g.glyph.length > 2) 22f else 32f)
                typeface = Wp81Theme.lightTypeface()
            }
            val name = TextView(this).apply {
                text = g.title
                setTextColor(Color.WHITE)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 15.5f)
                typeface = Wp81Theme.semiTypeface()
            }
            val meta = TextView(this).apply {
                text = if (best > 0) "${g.desc}\nbest: $best ${g.unit}" else g.desc
                setTextColor(0xE6FFFFFF.toInt())
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            }
            card.addView(top, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
            card.addView(name)
            card.addView(meta)
            grid.addView(card, GridLayout.LayoutParams().apply {
                width = tileW
                height = tileH
                setMargins(0, 0, gap, gap)
            })
        }
    }
}
