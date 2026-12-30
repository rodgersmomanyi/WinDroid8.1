package tech.rtmhd.windroid81.metro

import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.graphics.drawable.GradientDrawable
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.Editable
import android.text.TextWatcher
import android.util.TypedValue
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.GridLayout
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import run.w10m.app.MainActivity
import tech.rtmhd.windroid81.browser.LiteModeEngine
import tech.rtmhd.windroid81.browser.MetroBrowserActivity
import tech.rtmhd.windroid81.companion.CalculatorActivity
import tech.rtmhd.windroid81.companion.ClipboardActivity
import tech.rtmhd.windroid81.companion.ClipboardBridge
import tech.rtmhd.windroid81.companion.FileManagerPlusActivity
import tech.rtmhd.windroid81.companion.MediaPlayerActivity
import tech.rtmhd.windroid81.companion.NotesActivity
import tech.rtmhd.windroid81.companion.Wp81SettingsActivity
import tech.rtmhd.windroid81.games.GameScores
import tech.rtmhd.windroid81.games.GamesHubActivity
import tech.rtmhd.windroid81.store.AppHubActivity
import tech.rtmhd.windroid81.tools.BingWallpaperHelper
import tech.rtmhd.windroid81.tools.GitHubBrowserActivity
import tech.rtmhd.windroid81.tools.RegistryViewerActivity
import tech.rtmhd.windroid81.tools.SystemMonitorActivity
import tech.rtmhd.windroid81.tools.TerminalActivity
import android.graphics.drawable.BitmapDrawable
import java.io.File
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

/**
 * WinDroid8.1 primary launcher: authentic Windows Phone 8.1 Metro Start Screen with
 * 6-column Live Tile grid, horizontal swipe to alphabetical App List, pull-down Action Center,
 * letter-grid jump list, and classic WP8.1 Back / Start / Search navigation bar.
 */
class MetroHomeActivity : Activity() {
    data class AppEntry(val title: String, val glyph: String, val color: Int, val launch: () -> Unit)

    private lateinit var root: FrameLayout
    private lateinit var pager: HorizontalScrollView
    private lateinit var actionCenter: LinearLayout
    private lateinit var letterOverlay: FrameLayout
    private lateinit var appListContainer: LinearLayout
    private val liveTiles = mutableListOf<LiveTileView>()
    private val handler = Handler(Looper.getMainLooper())
    private var topInset = 0
    private var bottomInset = 0
    private var pullStartY = 0f
    private var showingApps = false

    private var tileBrowser: LiveTileView? = null
    private var tileGames: LiveTileView? = null
    private var tileKernel: LiveTileView? = null
    private var tileNotes: LiveTileView? = null
    private var tileStore: LiveTileView? = null
    private var tileClock: LiveTileView? = null

    private val clockTick = object : Runnable {
        override fun run() {
            refreshLiveTiles()
            handler.postDelayed(this, 30_000L)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        rebuildUi()
    }

    override fun onResume() {
        super.onResume()
        if (lastAccent != Wp81Theme.accentColor(this) || lastLight != Wp81Theme.isLight(this)) {
            rebuildUi()
        } else {
            refreshLiveTiles()
        }
        handler.removeCallbacks(clockTick)
        handler.post(clockTick)
    }

    override fun onPause() {
        super.onPause()
        handler.removeCallbacks(clockTick)
        liveTiles.forEach { it.cancelFlip() }
    }

    private var lastAccent = 0
    private var lastLight = false

    private fun appEntries(): List<AppEntry> {
        val accent = Wp81Theme.accentColor(this)
        return listOf(
            AppEntry("Live Store & Hub", "⊞", accent) { startActivity(Intent(this, AppHubActivity::class.java)) },
            AppEntry("Chromium Mobile", "🌐", 0xFF1BA1E2.toInt()) { startActivity(Intent(this, MetroBrowserActivity::class.java)) },
            AppEntry("Calculator+", "±", 0xFF647687.toInt()) { startActivity(Intent(this, CalculatorActivity::class.java)) },
            AppEntry("Clipboard Sync", "⎘", 0xFF00ABA9.toInt()) { startActivity(Intent(this, ClipboardActivity::class.java)) },
            AppEntry("Command Prompt", ">_", 0xFF222222.toInt()) { startActivity(Intent(this, TerminalActivity::class.java)) },
            AppEntry("File Manager+", "▤", 0xFFF0A30A.toInt()) { startActivity(Intent(this, FileManagerPlusActivity::class.java)) },
            AppEntry("Games Hub", "🎮", 0xFF008A00.toInt()) { startActivity(Intent(this, GamesHubActivity::class.java)) },
            AppEntry("GitHub & WUT Hub", "★", 0xFF0050EF.toInt()) { startActivity(Intent(this, GitHubBrowserActivity::class.java)) },
            AppEntry("Media Player+", "♪", 0xFFD80073.toInt()) { startActivity(Intent(this, MediaPlayerActivity::class.java)) },
            AppEntry("Notes+", "✎", 0xFF6A00FF.toInt()) { startActivity(Intent(this, NotesActivity::class.java)) },
            AppEntry("Registry Viewer", "◫", 0xFF825A2C.toInt()) { startActivity(Intent(this, RegistryViewerActivity::class.java)) },
            AppEntry("Settings", "⚙", 0xFF555555.toInt()) { startActivity(Intent(this, Wp81SettingsActivity::class.java)) },
            AppEntry("System Monitor", "◈", 0xFF008A00.toInt()) { startActivity(Intent(this, SystemMonitorActivity::class.java)) },
            AppEntry("Web Device Portal", "⇅", 0xFF0050EF.toInt()) { startActivity(Intent(this, run.w10m.app.SettingsActivity::class.java)) },
            AppEntry("Windows Framebuffer", "❖", 0xFF0050EF.toInt()) { startActivity(Intent(this, MainActivity::class.java)) },
            AppEntry("WP8.1 Kernel Console", "⌘", 0xFFA20025.toInt()) { startActivity(Intent(this, KernelConsoleActivity::class.java)) },
        ).sortedBy { it.title.lowercase(Locale.ROOT) }
    }

    private fun rebuildUi() {
        liveTiles.clear()
        val accent = Wp81Theme.accentColor(this)
        val light = Wp81Theme.isLight(this)
        lastAccent = accent
        lastLight = light
        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)

        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        root = FrameLayout(this).apply {
            setBackgroundColor(bg)
            setOnApplyWindowInsetsListener { _, insets ->
                val bars = insets.getInsetsIgnoringVisibility(WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout())
                topInset = bars.top
                bottomInset = bars.bottom
                insets
            }
        }

        val screenW = resources.displayMetrics.widthPixels

        // Horizontal 2-page Metro layout: Start Screen | All Apps
        pager = object : HorizontalScrollView(this) {
            override fun onInterceptTouchEvent(ev: MotionEvent): Boolean {
                if (ev.actionMasked == MotionEvent.ACTION_DOWN) pullStartY = ev.y
                if (ev.actionMasked == MotionEvent.ACTION_MOVE && ev.y - pullStartY > Wp81Theme.dp(context, 48) && pullStartY < Wp81Theme.dp(context, 90)) {
                    showActionCenter(true)
                    return true
                }
                return super.onInterceptTouchEvent(ev)
            }
        }.apply {
            isHorizontalScrollBarEnabled = false
            isFillViewport = true
            overScrollMode = View.OVER_SCROLL_NEVER
        }

        val pages = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        pages.addView(buildStartPage(screenW, accent, fg), LinearLayout.LayoutParams(screenW, ViewGroup.LayoutParams.MATCH_PARENT))
        pages.addView(buildAllAppsPage(screenW, accent, fg), LinearLayout.LayoutParams(screenW, ViewGroup.LayoutParams.MATCH_PARENT))
        pager.addView(pages)

        val mainCol = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        mainCol.addView(pager, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        mainCol.addView(buildNavBar(), LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Wp81Theme.dp(this, 48)))
        root.addView(mainCol, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        // Pull-down WP8.1 Action Center overlay
        actionCenter = buildActionCenter(accent)
        actionCenter.visibility = View.GONE
        root.addView(actionCenter, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        // Letter-grid jump overlay
        letterOverlay = FrameLayout(this).apply {
            setBackgroundColor(0xF0000000.toInt())
            visibility = View.GONE
        }
        root.addView(letterOverlay, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        Wp81Theme.applyInsets(root)
        setContentView(root)
        refreshLiveTiles()
        liveTiles.forEachIndexed { idx, tile -> tile.scheduleFlip(2400L + idx * 900L) }
    }

    private fun buildStartPage(screenW: Int, accent: Int, fg: Int): View {
        val scroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            overScrollMode = View.OVER_SCROLL_NEVER
            val bingBmp = if (Wp81Theme.bingWallpaperEnabled(this@MetroHomeActivity)) BingWallpaperHelper.loadBitmap(this@MetroHomeActivity) else null
            if (bingBmp != null) {
                background = BitmapDrawable(resources, bingBmp).apply { alpha = 140 }
            } else when (Wp81Theme.startWallpaper(this@MetroHomeActivity)) {
                1 -> setBackgroundColor(0xFF0A1628.toInt())
                2 -> setBackgroundColor(0xFF1A0F1F.toInt())
                3 -> setBackgroundColor(0xFF0F1F18.toInt())
                else -> setBackgroundColor(Wp81Theme.bgColor(this@MetroHomeActivity))
            }
        }
        val wrap = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val pad = Wp81Theme.dp(this@MetroHomeActivity, 10)
            setPadding(pad, Wp81Theme.dp(this@MetroHomeActivity, 12), pad, Wp81Theme.dp(this@MetroHomeActivity, 22))
        }

        // Top WP8.1 status header row (tap to pull Action Center)
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
            setOnClickListener { showActionCenter(true) }
        }
        val title = TextView(this).apply {
            text = "WinDroid8.1"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 20f)
            typeface = Wp81Theme.lightTypeface()
        }
        val appsArrow = TextView(this).apply {
            text = "all apps  →"
            setTextColor(accent)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
            typeface = Wp81Theme.semiTypeface()
            val p = Wp81Theme.dp(this@MetroHomeActivity, 8)
            setPadding(p, p / 2, p, p / 2)
            setOnClickListener {
                Wp81Sounds.tileTap(this@MetroHomeActivity)
                showingApps = true
                pager.smoothScrollTo(screenW, 0)
            }
        }
        header.addView(title, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        header.addView(appsArrow)
        wrap.addView(header, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            bottomMargin = Wp81Theme.dp(this@MetroHomeActivity, 10)
        })

        // Classic 6-column WP8.1 Start tile grid
        val gap = Wp81Theme.dp(this, 6)
        val padTotal = Wp81Theme.dp(this, 20)
        val unit = (screenW - padTotal - gap * 5) / 6

        val grid = GridLayout(this).apply {
            columnCount = 6
            rowCount = 12
            useDefaultMargins = false
        }

        fun addTile(tile: LiveTileView, row: Int, col: Int) {
            liveTiles += tile
            val w = unit * tile.spanCols + gap * (tile.spanCols - 1)
            val h = unit * tile.spanRows + gap * (tile.spanRows - 1)
            val lp = GridLayout.LayoutParams().apply {
                width = w
                height = h
                columnSpec = GridLayout.spec(col, tile.spanCols)
                rowSpec = GridLayout.spec(row, tile.spanRows)
                setMargins(0, 0, if (col + tile.spanCols >= 6) 0 else gap, gap)
            }
            grid.addView(tile, lp)
        }

        // Row 0-1: Wide WP8.1 Kernel Boot + Medium Live Clock
        tileKernel = LiveTileView(
            this, "WP8.1 Kernel", "⌘", 0xFFA20025.toInt(), 4, 2,
            backTitle = "NT 6.3 ARM32 Bring-Up", backBody = "Import Lumia .ffu · Run self-test · Boot",
        ) { startActivity(Intent(this, KernelConsoleActivity::class.java)) }.also { addTile(it, 0, 0) }

        tileClock = LiveTileView(
            this, "Clock", "◷", accent, 2, 2,
            backTitle = "Windows Phone 8.1", backBody = "Ready",
        ) { startActivity(Intent(this, Wp81SettingsActivity::class.java)) }.also { addTile(it, 0, 4) }

        // Row 2-3: Wide Chromium Mobile + Medium Games Hub
        tileBrowser = LiveTileView(
            this, "Chromium Mobile", "🌐", 0xFF1BA1E2.toInt(), 4, 2,
            backTitle = "Chromium + Lite Mode", backBody = "Incognito · Dark Mode · Data saver",
        ) { startActivity(Intent(this, MetroBrowserActivity::class.java)) }.also { addTile(it, 2, 0) }

        tileGames = LiveTileView(
            this, "Games Hub", "🎮", 0xFF008A00.toInt(), 2, 2,
            backTitle = "8 Native Games", backBody = "Snake · 2048 · Tetris · Chess",
        ) { startActivity(Intent(this, GamesHubActivity::class.java)) }.also { addTile(it, 2, 4) }

        // Row 4-5: Medium App & XAP Hub + Medium Windows Framebuffer + 4 Small quick tiles
        tileStore = LiveTileView(
            this, "App & XAP Hub", "⊞", accent, 2, 2,
            backTitle = "Offline Store", backBody = "Import .xap / .appx / .msix",
        ) { startActivity(Intent(this, AppHubActivity::class.java)) }.also { addTile(it, 4, 0) }

        addTile(LiveTileView(this, "Windows OS", "❖", Wp81Theme.darken(accent, 0.85f), 2, 2) {
            startActivity(Intent(this, MainActivity::class.java))
        }, 4, 2)

        addTile(LiveTileView(this, "Files", "▤", 0xFFF0A30A.toInt(), 1, 1) {
            startActivity(Intent(this, FileManagerPlusActivity::class.java))
        }, 4, 4)
        addTile(LiveTileView(this, "Media", "♪", 0xFFD80073.toInt(), 1, 1) {
            startActivity(Intent(this, MediaPlayerActivity::class.java))
        }, 4, 5)
        addTile(LiveTileView(this, "Calc", "±", 0xFF647687.toInt(), 1, 1) {
            startActivity(Intent(this, CalculatorActivity::class.java))
        }, 5, 4)
        addTile(LiveTileView(this, "Clip", "⎘", 0xFF00ABA9.toInt(), 1, 1) {
            startActivity(Intent(this, ClipboardActivity::class.java))
        }, 5, 5)

        // Row 6-7: Medium Notes+ + Medium File Manager+ + Medium Media Player+
        tileNotes = LiveTileView(
            this, "Notes+", "✎", 0xFF6A00FF.toInt(), 2, 2,
            backTitle = "Quick Notes", backBody = "Synced to drive C:",
        ) { startActivity(Intent(this, NotesActivity::class.java)) }.also { addTile(it, 6, 0) }

        addTile(LiveTileView(this, "File Manager+", "▤", 0xFFFA6800.toInt(), 2, 2) {
            startActivity(Intent(this, FileManagerPlusActivity::class.java))
        }, 6, 2)

        addTile(LiveTileView(this, "Media Player+", "♪", 0xFFD80073.toInt(), 2, 2) {
            startActivity(Intent(this, MediaPlayerActivity::class.java))
        }, 6, 4)

        // Row 8-9: Wide Web Portal + Medium Settings
        addTile(LiveTileView(
            this, "Web Portal & Transfer", "⇅", 0xFF00ABA9.toInt(), 4, 2,
            backTitle = "LAN Device Portal", backBody = "Upload files & apps over Wi-Fi",
        ) { startActivity(Intent(this, run.w10m.app.SettingsActivity::class.java)) }, 8, 0)

        addTile(LiveTileView(this, "Settings", "⚙", 0xFF555555.toInt(), 2, 2) {
            startActivity(Intent(this, Wp81SettingsActivity::class.java))
        }, 8, 4)

        // Row 10-11: Clean-room ImMobile-inspired Power Tools row
        addTile(LiveTileView(this, "Terminal", ">_", 0xFF222222.toInt(), 2, 2, backTitle = "C:\\> Shell", backBody = "JS · selftest · ffu") {
            startActivity(Intent(this, TerminalActivity::class.java))
        }, 10, 0)
        addTile(LiveTileView(this, "Registry", "◫", 0xFF825A2C.toInt(), 2, 2, backTitle = "regf Viewer", backBody = "HKLM Hives") {
            startActivity(Intent(this, RegistryViewerActivity::class.java))
        }, 10, 2)
        addTile(LiveTileView(this, "SysMon", "◈", 0xFF008A00.toInt(), 1, 1) {
            startActivity(Intent(this, SystemMonitorActivity::class.java))
        }, 10, 4)
        addTile(LiveTileView(this, "GitHub", "★", 0xFF0050EF.toInt(), 1, 1) {
            startActivity(Intent(this, GitHubBrowserActivity::class.java))
        }, 10, 5)

        wrap.addView(grid)

        // Bottom pill link to All Apps
        val footerBtn = TextView(this).apply {
            text = "→   all apps & tools"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
            typeface = Wp81Theme.lightTypeface()
            val p = Wp81Theme.dp(this@MetroHomeActivity, 12)
            setPadding(0, p, p, p)
            setOnClickListener {
                Wp81Sounds.tileTap(this@MetroHomeActivity)
                showingApps = true
                pager.smoothScrollTo(screenW, 0)
            }
        }
        wrap.addView(footerBtn)
        scroll.addView(wrap)
        return scroll
    }

    private fun buildAllAppsPage(screenW: Int, accent: Int, fg: Int): View {
        val col = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Wp81Theme.bgColor(this@MetroHomeActivity))
            val pad = Wp81Theme.dp(this@MetroHomeActivity, 16)
            setPadding(pad, Wp81Theme.dp(this@MetroHomeActivity, 12), pad, Wp81Theme.dp(this@MetroHomeActivity, 10))
        }
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val backArrow = TextView(this).apply {
            text = "←"
            setTextColor(accent)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 22f)
            setPadding(0, 0, Wp81Theme.dp(this@MetroHomeActivity, 12), 0)
            setOnClickListener {
                showingApps = false
                pager.smoothScrollTo(0, 0)
            }
        }
        val title = TextView(this).apply {
            text = "all apps"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 30f)
            typeface = Wp81Theme.lightTypeface()
        }
        header.addView(backArrow)
        header.addView(title)
        col.addView(header)

        val searchBox = EditText(this).apply {
            hint = "search apps"
            setHintTextColor(Wp81Theme.subColor(this@MetroHomeActivity))
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
            setSingleLine(true)
            background = GradientDrawable().apply {
                setColor(Wp81Theme.surfaceColor(this@MetroHomeActivity))
                setStroke(Wp81Theme.dp(this@MetroHomeActivity, 1), Wp81Theme.dividerColor(this@MetroHomeActivity))
            }
            val p = Wp81Theme.dp(this@MetroHomeActivity, 10)
            setPadding(p, p, p, p)
        }
        col.addView(searchBox, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@MetroHomeActivity, 8)
            bottomMargin = Wp81Theme.dp(this@MetroHomeActivity, 10)
        })

        appListContainer = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val scroll = ScrollView(this).apply { isVerticalScrollBarEnabled = false }
        scroll.addView(appListContainer)
        col.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))

        populateAppList("", accent, fg)
        searchBox.addTextChangedListener(object : TextWatcher {
            override fun beforeTextChanged(s: CharSequence?, start: Int, count: Int, after: Int) {}
            override fun onTextChanged(s: CharSequence?, start: Int, before: Int, count: Int) {
                populateAppList(s?.toString().orEmpty(), accent, fg)
            }
            override fun afterTextChanged(s: Editable?) {}
        })
        return col
    }

    private fun populateAppList(filter: String, accent: Int, fg: Int) {
        appListContainer.removeAllViews()
        val entries = appEntries().filter { filter.isBlank() || it.title.contains(filter, ignoreCase = true) }
        var currentLetter = '\u0000'
        for (app in entries) {
            val ch = app.title.first().uppercaseChar()
            if (ch != currentLetter) {
                currentLetter = ch
                val letterBtn = TextView(this).apply {
                    text = ch.toString()
                    setTextColor(accent)
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 20f)
                    typeface = Wp81Theme.lightTypeface()
                    val sz = Wp81Theme.dp(this@MetroHomeActivity, 38)
                    layoutParams = LinearLayout.LayoutParams(sz, sz).apply {
                        topMargin = Wp81Theme.dp(this@MetroHomeActivity, 8)
                        bottomMargin = Wp81Theme.dp(this@MetroHomeActivity, 4)
                    }
                    gravity = Gravity.CENTER
                    background = GradientDrawable().apply {
                        setStroke(Wp81Theme.dp(this@MetroHomeActivity, 1.5f), accent)
                    }
                    setOnClickListener { showLetterJump(entries.map { it.title.first().uppercaseChar() }.toSet()) }
                }
                appListContainer.addView(letterBtn)
            }
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                val py = Wp81Theme.dp(this@MetroHomeActivity, 7)
                setPadding(0, py, 0, py)
                setOnClickListener {
                    Wp81Sounds.tileTap(this@MetroHomeActivity)
                    app.launch()
                }
            }
            val icon = TextView(this).apply {
                text = app.glyph
                setTextColor(Color.WHITE)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f)
                gravity = Gravity.CENTER
                val sz = Wp81Theme.dp(this@MetroHomeActivity, 42)
                layoutParams = LinearLayout.LayoutParams(sz, sz)
                background = ColorDrawable(app.color)
            }
            val name = TextView(this).apply {
                text = app.title
                setTextColor(fg)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 17f)
                typeface = Wp81Theme.lightTypeface()
                setPadding(Wp81Theme.dp(this@MetroHomeActivity, 14), 0, 0, 0)
            }
            row.addView(icon)
            row.addView(name)
            appListContainer.addView(row)
        }
    }

    private fun showLetterJump(available: Set<Char>) {
        letterOverlay.removeAllViews()
        val accent = Wp81Theme.accentColor(this)
        val grid = GridLayout(this).apply {
            columnCount = 4
            val p = Wp81Theme.dp(this@MetroHomeActivity, 24)
            setPadding(p, p, p, p)
        }
        val letters = ('A'..'Z').toList()
        val sz = Wp81Theme.dp(this, 68)
        for (ch in letters) {
            val active = ch in available
            val cell = TextView(this).apply {
                text = ch.toString()
                setTextColor(if (active) Color.WHITE else 0x44FFFFFF)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 22f)
                typeface = Wp81Theme.lightTypeface()
                gravity = Gravity.CENTER
                background = ColorDrawable(if (active) accent else 0xFF1A1A1A.toInt())
                setOnClickListener {
                    letterOverlay.visibility = View.GONE
                }
            }
            grid.addView(cell, GridLayout.LayoutParams().apply {
                width = sz
                height = sz
                val m = Wp81Theme.dp(this@MetroHomeActivity, 4)
                setMargins(m, m, m, m)
            })
        }
        letterOverlay.addView(grid, FrameLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT, Gravity.CENTER))
        letterOverlay.setOnClickListener { letterOverlay.visibility = View.GONE }
        letterOverlay.visibility = View.VISIBLE
    }

    private fun buildActionCenter(accent: Int): LinearLayout {
        val overlay = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(0xF2101010.toInt())
            val p = Wp81Theme.dp(this@MetroHomeActivity, 16)
            setPadding(p, Wp81Theme.dp(this@MetroHomeActivity, 28), p, p)
            isClickable = true
        }
        val hdr = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        val title = TextView(this).apply {
            text = "action center"
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 26f)
            typeface = Wp81Theme.lightTypeface()
        }
        val close = TextView(this).apply {
            text = "✕"
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 20f)
            setPadding(Wp81Theme.dp(this@MetroHomeActivity, 12), 0, 0, 0)
            setOnClickListener { showActionCenter(false) }
        }
        hdr.addView(title, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        hdr.addView(close)
        overlay.addView(hdr)

        val toggles = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            val m = Wp81Theme.dp(this@MetroHomeActivity, 14)
            setPadding(0, m, 0, m)
        }
        fun toggleTile(label: String, active: Boolean, onClick: () -> Unit): TextView = TextView(this).apply {
            text = label
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            typeface = Wp81Theme.semiTypeface()
            gravity = Gravity.CENTER
            background = ColorDrawable(if (active) accent else 0xFF2B2B2B.toInt())
            val h = Wp81Theme.dp(this@MetroHomeActivity, 58)
            layoutParams = LinearLayout.LayoutParams(0, h, 1f).apply {
                setMargins(Wp81Theme.dp(this@MetroHomeActivity, 3), 0, Wp81Theme.dp(this@MetroHomeActivity, 3), 0)
            }
            setOnClickListener {
                Wp81Sounds.tileTap(this@MetroHomeActivity)
                onClick()
            }
        }
        toggles.addView(toggleTile(if (Wp81Theme.isLight(this)) "Light" else "Dark", true) {
            Wp81Theme.setLight(this, !Wp81Theme.isLight(this))
            rebuildUi()
        })
        toggles.addView(toggleTile("Sounds\n${if (Wp81Theme.soundsEnabled(this)) "ON" else "OFF"}", Wp81Theme.soundsEnabled(this)) {
            Wp81Theme.setSoundsEnabled(this, !Wp81Theme.soundsEnabled(this))
            showActionCenter(false)
            rebuildUi()
        })
        toggles.addView(toggleTile("Lite Web\n${if (Wp81Theme.browserLiteMode(this)) "ON" else "OFF"}", Wp81Theme.browserLiteMode(this)) {
            Wp81Theme.setBrowserLiteMode(this, !Wp81Theme.browserLiteMode(this))
            showActionCenter(false)
            rebuildUi()
        })
        toggles.addView(toggleTile("Gamepad\n${if (Wp81Theme.gamepadEnabled(this)) "ON" else "OFF"}", Wp81Theme.gamepadEnabled(this)) {
            Wp81Theme.setGamepadEnabled(this, !Wp81Theme.gamepadEnabled(this))
            showActionCenter(false)
            rebuildUi()
        })
        overlay.addView(toggles)

        val clip = ClipboardBridge.getAndroidClipboard(this).take(120).ifBlank { "(empty)" }
        val statusCard = TextView(this).apply {
            text = "WinDroid8.1 · ARM32 NT 6.3 Subsystem Ready\n" +
                "Lite Data Saved: ${LiteModeEngine.formatBytes(LiteModeEngine.bytesSaved(this@MetroHomeActivity))}\n" +
                "Clipboard: $clip"
            setTextColor(0xFFDDDDDD.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
            typeface = Wp81Theme.lightTypeface()
            background = ColorDrawable(0xFF1F1F1F.toInt())
            val p = Wp81Theme.dp(this@MetroHomeActivity, 14)
            setPadding(p, p, p, p)
        }
        overlay.addView(statusCard, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT))

        val dismissArea = View(this).apply { setOnClickListener { showActionCenter(false) } }
        overlay.addView(dismissArea, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        return overlay
    }

    private fun showActionCenter(show: Boolean) {
        if (show) {
            Wp81Sounds.notify(this)
            actionCenter.visibility = View.VISIBLE
            actionCenter.translationY = -resources.displayMetrics.heightPixels.toFloat() * 0.2f
            actionCenter.alpha = 0f
            actionCenter.animate().translationY(0f).alpha(1f).setDuration(200L).start()
        } else {
            actionCenter.animate().alpha(0f).setDuration(140L).withEndAction {
                actionCenter.visibility = View.GONE
            }.start()
        }
    }

    private fun buildNavBar(): LinearLayout {
        return LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(Color.BLACK)
            gravity = Gravity.CENTER

            fun navBtn(glyph: String, onClick: () -> Unit): TextView = TextView(this@MetroHomeActivity).apply {
                text = glyph
                setTextColor(Color.WHITE)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 20f)
                gravity = Gravity.CENTER
                layoutParams = LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.MATCH_PARENT, 1f)
                setOnClickListener { onClick() }
            }

            addView(navBtn("←") {
                Wp81Sounds.back(this@MetroHomeActivity)
                when {
                    letterOverlay.visibility == View.VISIBLE -> letterOverlay.visibility = View.GONE
                    actionCenter.visibility == View.VISIBLE -> showActionCenter(false)
                    showingApps -> {
                        showingApps = false
                        pager.smoothScrollTo(0, 0)
                    }
                    else -> moveTaskToBack(true)
                }
            })
            addView(navBtn("⊞") {
                Wp81Sounds.start(this@MetroHomeActivity)
                letterOverlay.visibility = View.GONE
                showActionCenter(false)
                showingApps = false
                pager.smoothScrollTo(0, 0)
            })
            addView(navBtn("🔍") {
                Wp81Sounds.tileTap(this@MetroHomeActivity)
                startActivity(Intent(this@MetroHomeActivity, MetroBrowserActivity::class.java))
            })
        }
    }

    private fun refreshLiveTiles() {
        val now = Date()
        val timeFmt = SimpleDateFormat("HH:mm", Locale.getDefault()).format(now)
        val dateFmt = SimpleDateFormat("EEE, MMM d", Locale.getDefault()).format(now)
        tileClock?.updateLiveContent(dateFmt, timeFmt)

        val saved = LiteModeEngine.formatBytes(LiteModeEngine.bytesSaved(this))
        val liteLabel = if (Wp81Theme.browserLiteMode(this)) "ON" else "OFF"
        tileBrowser?.updateLiveContent("Lite Mode: $liteLabel", "Saved $saved · Chromium Engine")

        val best2048 = GameScores.best(this, "2048")
        val bestSnake = GameScores.best(this, "snake")
        tileGames?.updateLiveContent("8 Playable Games", "2048: $best2048 · Snake: $bestSnake")

        val notesDir = File(filesDir, "windows/Data/Users/Public/Documents/Notes")
        val noteCount = notesDir.listFiles()?.count { it.isFile } ?: 0
        tileNotes?.updateLiveContent("Notes+ Hub", "$noteCount saved note(s)", noteCount)

        val queueFile = File(filesDir, "windows/WinDroid81/AutoInstall/queue.json")
        val hasQueue = queueFile.isFile && queueFile.length() > 4
        tileStore?.updateLiveContent(
            "XAP / APPX Store",
            if (hasQueue) "Packages queued for boot" else "Tap to import .xap/.appx",
        )

        val ntdll = File(filesDir, "windows/Windows/System32/ntdll.dll")
        val status = if (ntdll.isFile) "MainOS detected · Ready" else "Import .ffu or run self-test"
        tileKernel?.updateLiveContent("NT 6.3 ARM32 Bring-Up", status)
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        when {
            letterOverlay.visibility == View.VISIBLE -> letterOverlay.visibility = View.GONE
            actionCenter.visibility == View.VISIBLE -> showActionCenter(false)
            showingApps -> {
                showingApps = false
                pager.smoothScrollTo(0, 0)
            }
            else -> super.onBackPressed()
        }
    }
}
