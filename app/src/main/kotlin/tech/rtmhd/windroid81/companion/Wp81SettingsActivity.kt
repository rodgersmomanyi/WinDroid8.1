package tech.rtmhd.windroid81.companion

import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.util.TypedValue
import android.view.ViewGroup
import android.widget.GridLayout
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import tech.rtmhd.windroid81.metro.KernelConsoleActivity
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import tech.rtmhd.windroid81.tools.BingWallpaperHelper
import tech.rtmhd.windroid81.tools.GitHubBrowserActivity
import tech.rtmhd.windroid81.tools.RegistryViewerActivity
import tech.rtmhd.windroid81.tools.SystemMonitorActivity
import tech.rtmhd.windroid81.tools.TerminalActivity
import android.widget.Toast
import java.util.concurrent.Executors

/** Classic WP8.1 Metro Settings hub: Theme, 20 Accents, Wallpaper, Sounds, Lite Mode, Gamepad, Kernel Console. */
class Wp81SettingsActivity : Activity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        render()
    }

    private fun render() {
        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        val accent = Wp81Theme.accentColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val p = Wp81Theme.dp(this@Wp81SettingsActivity, 16)
            setPadding(p, Wp81Theme.dp(this@Wp81SettingsActivity, 18), p, Wp81Theme.dp(this@Wp81SettingsActivity, 24))
        }
        col.addView(TextView(this).apply {
            text = "settings"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 30f)
            typeface = Wp81Theme.lightTypeface()
        })

        fun row(title: String, sub: String, onClick: () -> Unit) {
            col.addView(LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                val py = Wp81Theme.dp(this@Wp81SettingsActivity, 12)
                setPadding(0, py, 0, py)
                addView(TextView(this@Wp81SettingsActivity).apply {
                    text = title; setTextColor(fg); setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f); typeface = Wp81Theme.lightTypeface()
                })
                addView(TextView(this@Wp81SettingsActivity).apply {
                    text = sub; setTextColor(accent); setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
                })
                setOnClickListener { Wp81Sounds.tileTap(this@Wp81SettingsActivity); onClick() }
            })
        }

        row("background", if (Wp81Theme.isLight(this)) "Light" else "Dark") {
            Wp81Theme.setLight(this, !Wp81Theme.isLight(this))
            render()
        }
        row("start screen backdrop", "Theme #${Wp81Theme.startWallpaper(this) + 1} (tap to cycle)") {
            Wp81Theme.setStartWallpaper(this, (Wp81Theme.startWallpaper(this) + 1) % 4)
            render()
        }
        row("metro UI & game sounds", if (Wp81Theme.soundsEnabled(this)) "On" else "Off") {
            Wp81Theme.setSoundsEnabled(this, !Wp81Theme.soundsEnabled(this))
            render()
        }
        row("browser lite mode (data saver)", if (Wp81Theme.browserLiteMode(this)) "On (blocks ads/trackers/fonts)" else "Off") {
            Wp81Theme.setBrowserLiteMode(this, !Wp81Theme.browserLiteMode(this))
            render()
        }
        row("virtual gamepad overlay", if (Wp81Theme.gamepadEnabled(this)) "Shown by default" else "Hidden by default") {
            Wp81Theme.setGamepadEnabled(this, !Wp81Theme.gamepadEnabled(this))
            render()
        }
        row("virtual trackpad overlay", if (Wp81Theme.trackpadEnabled(this)) "Shown in Windows OS" else "Hidden") {
            Wp81Theme.setTrackpadEnabled(this, !Wp81Theme.trackpadEnabled(this))
            render()
        }
        row("bing daily wallpaper", if (Wp81Theme.bingWallpaperEnabled(this)) "On · ${BingWallpaperHelper.title(this).ifBlank { "tap to fetch" }}" else "Off") {
            val next = !Wp81Theme.bingWallpaperEnabled(this)
            Wp81Theme.setBingWallpaperEnabled(this, next)
            if (next) {
                Toast.makeText(this, "Fetching today's Bing wallpaper…", Toast.LENGTH_SHORT).show()
                Executors.newSingleThreadExecutor().execute {
                    val res = BingWallpaperHelper.fetchToday(this)
                    runOnUiThread {
                        res.fold(
                            onSuccess = { Toast.makeText(this, "Saved: $it", Toast.LENGTH_SHORT).show(); render() },
                            onFailure = { Toast.makeText(this, "Fetch failed: ${it.message}", Toast.LENGTH_SHORT).show() },
                        )
                    }
                }
            }
            render()
        }
        row("command prompt (C:\\>)", "Interactive shell · JS · selftest · ffu") {
            startActivity(Intent(this, TerminalActivity::class.java))
        }
        row("registry hive viewer (regf)", "Browse real Windows hives & WP8.1 preview") {
            startActivity(Intent(this, RegistryViewerActivity::class.java))
        }
        row("system monitor & page size", "Check 4 KB page size, RAM, CPU, async tasks") {
            startActivity(Intent(this, SystemMonitorActivity::class.java))
        }
        row("github & wut hub", "Browse repos, READMEs & download releases") {
            startActivity(Intent(this, GitHubBrowserActivity::class.java))
        }
        row("preinstall Live Store on first boot", if (tech.rtmhd.windroid81.store.LiveStoreHelper.isAutoPreinstallEnabled(this)) "On · auto-queues store.live.net.co" else "Off · install manually in Live Store Hub") {
            val next = !tech.rtmhd.windroid81.store.LiveStoreHelper.isAutoPreinstallEnabled(this)
            tech.rtmhd.windroid81.store.LiveStoreHelper.setAutoPreinstallEnabled(this, next)
            render()
        }
        row("wp8.1 kernel bring-up console", "Run self-test, import .ffu, boot NT 6.3") {
            startActivity(Intent(this, KernelConsoleActivity::class.java))
        }
        row("web device portal & w10m settings", "LAN file transfer, logs, GPU toggle") {
            startActivity(Intent(this, run.w10m.app.SettingsActivity::class.java))
        }

        // 20 classic WP8.1 accent color swatches
        col.addView(TextView(this).apply {
            text = "accent color (${Wp81Theme.ACCENTS[Wp81Theme.accentIndex(this@Wp81SettingsActivity)].name})"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f)
            typeface = Wp81Theme.lightTypeface()
            setPadding(0, Wp81Theme.dp(this@Wp81SettingsActivity, 14), 0, Wp81Theme.dp(this@Wp81SettingsActivity, 8))
        })
        val grid = GridLayout(this).apply { columnCount = 5 }
        val gap = Wp81Theme.dp(this, 6)
        val sz = (resources.displayMetrics.widthPixels - Wp81Theme.dp(this, 32) - gap * 4) / 5
        Wp81Theme.ACCENTS.forEachIndexed { idx, acc ->
            val swatch = TextView(this).apply {
                background = ColorDrawable(acc.color)
                text = if (idx == Wp81Theme.accentIndex(this@Wp81SettingsActivity)) "✓" else ""
                setTextColor(Color.WHITE)
                textSize = 18f
                gravity = android.view.Gravity.CENTER
                setOnClickListener {
                    Wp81Theme.setAccentIndex(this@Wp81SettingsActivity, idx)
                    Wp81Sounds.tileTap(this@Wp81SettingsActivity)
                    render()
                }
            }
            grid.addView(swatch, GridLayout.LayoutParams().apply {
                width = sz; height = sz
                setMargins(0, 0, gap, gap)
            })
        }
        col.addView(grid)

        col.addView(TextView(this).apply {
            text = "\nWinDroid8.1 v0.1.0-wp81\nFork of WindySha/WinDroid (GPLv3)\nTrue WP8.1 ARM32 NT 6.3 bring-up + Metro Shell + Browser+ Lite + 8 Native Games + XAP/APPX Hub"
            setTextColor(Wp81Theme.subColor(this@Wp81SettingsActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
        })

        val scroll = ScrollView(this).apply {
            setBackgroundColor(bg)
            addView(col)
        }
        Wp81Theme.applyInsets(scroll)
        setContentView(scroll)
    }
}
