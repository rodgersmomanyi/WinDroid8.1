package tech.rtmhd.windroid81.games

import android.app.Activity
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import tech.rtmhd.windroid81.metro.GamepadOverlay
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme

/** Hosts any of the 8 preinstalled games with a Metro header bar and toggleable GamepadOverlay. */
class GameHostActivity : Activity() {
    companion object {
        const val EXTRA_GAME_ID = "game_id"
    }

    private var game: MetroGame? = null
    private lateinit var pad: GamepadOverlay
    private lateinit var hud: TextView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val id = intent?.getStringExtra(EXTRA_GAME_ID) ?: "snake"
        val def = GamesHubActivity.GAMES.firstOrNull { it.id == id } ?: GamesHubActivity.GAMES.first()
        window.statusBarColor = Color.BLACK
        window.navigationBarColor = Color.BLACK

        val root = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }
        val col = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }

        // Top bar
        val bar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(0xFF141414.toInt())
            gravity = Gravity.CENTER_VERTICAL
            val px = Wp81Theme.dp(this@GameHostActivity, 10)
            setPadding(px, Wp81Theme.dp(this@GameHostActivity, 8), px, Wp81Theme.dp(this@GameHostActivity, 8))
        }
        val backBtn = topBtn("←") { finish() }
        val title = TextView(this).apply {
            text = def.title
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f)
            typeface = Wp81Theme.semiTypeface()
            setPadding(Wp81Theme.dp(this@GameHostActivity, 8), 0, 0, 0)
        }
        hud = TextView(this).apply {
            text = ""
            setTextColor(Wp81Theme.accentColor(this@GameHostActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            typeface = Wp81Theme.semiTypeface()
            gravity = Gravity.END
            setPadding(0, 0, Wp81Theme.dp(this@GameHostActivity, 8), 0)
        }
        val padBtn = topBtn("🎮") {
            val next = pad.visibility != View.VISIBLE
            pad.visibility = if (next) View.VISIBLE else View.GONE
            Wp81Theme.setGamepadEnabled(this, next)
        }
        val restartBtn = topBtn("↻") {
            Wp81Sounds.tileTap(this)
            game?.restart()
        }
        bar.addView(backBtn)
        bar.addView(title)
        bar.addView(hud, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        bar.addView(padBtn)
        bar.addView(restartBtn)
        col.addView(bar)

        val onStatus: (String) -> Unit = { txt -> runOnUiThread { hud.text = txt } }
        val view: View = when (id) {
            "snake" -> SnakeGameView(this, onStatus)
            "2048" -> Game2048View(this, onStatus)
            "tetris" -> TetrisGameView(this, onStatus)
            "mines" -> MinesweeperGameView(this, onStatus)
            "solitaire" -> SolitaireGameView(this, onStatus)
            "chess" -> ChessGameView(this, onStatus)
            "brick" -> BrickBreakerGameView(this, onStatus)
            "flappy" -> FlappyGameView(this, onStatus)
            else -> SnakeGameView(this, onStatus)
        }
        game = view as? MetroGame
        col.addView(view, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        root.addView(col, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        pad = GamepadOverlay(this) { code, down ->
            game?.onPadKey(code, down)
        }.apply {
            visibility = if (Wp81Theme.gamepadEnabled(this@GameHostActivity)) View.VISIBLE else View.GONE
        }
        root.addView(pad, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        Wp81Theme.applyInsets(root)
        setContentView(root)
    }

    private fun topBtn(label: String, onClick: () -> Unit): TextView = TextView(this).apply {
        text = label
        setTextColor(Color.WHITE)
        setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f)
        gravity = Gravity.CENTER
        val sz = Wp81Theme.dp(this@GameHostActivity, 36)
        layoutParams = LinearLayout.LayoutParams(sz, sz).apply {
            setMargins(Wp81Theme.dp(this@GameHostActivity, 2), 0, 0, 0)
        }
        background = ColorDrawable(0xFF262626.toInt())
        setOnClickListener { onClick() }
    }

    override fun onKeyDown(keyCode: Int, event: KeyEvent?): Boolean {
        if (game?.onPadKey(keyCode, true) == true) return true
        return super.onKeyDown(keyCode, event)
    }

    override fun onKeyUp(keyCode: Int, event: KeyEvent?): Boolean {
        if (game?.onPadKey(keyCode, false) == true) return true
        return super.onKeyUp(keyCode, event)
    }

    override fun onPause() {
        super.onPause()
        game?.onPauseGame()
    }

    override fun onResume() {
        super.onResume()
        game?.onResumeGame()
    }
}
