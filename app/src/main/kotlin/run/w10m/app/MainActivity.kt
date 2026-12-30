package run.w10m.app

import android.Manifest
import android.app.Activity
import android.app.Dialog
import android.content.ActivityNotFoundException
import android.content.Intent
import android.content.pm.PackageManager
import android.content.res.ColorStateList
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.SystemClock
import android.provider.Settings
import android.view.Display
import android.view.Gravity
import android.view.KeyEvent
import android.view.Surface
import android.view.View
import android.view.ViewGroup.LayoutParams.MATCH_PARENT
import android.view.ViewGroup.LayoutParams.WRAP_CONTENT
import android.view.WindowInsets
import android.view.WindowInsetsController
import android.view.WindowManager
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.TextView
import android.widget.Toast
import android.window.OnBackInvokedDispatcher

/** The screen of Windows; before it is there, how far it is; and the Menu button over both. */
class MainActivity : Activity() {
    private lateinit var session: Session
    private lateinit var updater: AppUpdater
    private lateinit var screen: Screen
    private lateinit var root: FrameLayout
    private lateinit var panel: Panel

    /** The same in black: Windows starts in black whatever its colours are, and nothing is to flash before that. */
    private lateinit var black: Panel
    private lateinit var dark: Look
    private lateinit var guide: Guide
    private lateinit var menu: ImageView
    private lateinit var browserQuickBtn: TextView
    private lateinit var toolboxQuickBtn: TextView
    private lateinit var fpsBadge: TextView
    private lateinit var look: Look
    @Volatile private var hudFrames = 0
    @Volatile private var hudSinceNs = 0L

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        session = Session.get(this)
        updater = AppUpdater.get(this)
        updater.onAppStart()

        screen = Screen(this)
        root = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            addView(screen, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.CENTER))
            setOnApplyWindowInsetsListener { _, insets ->
                bars = insets.getInsetsIgnoringVisibility(WindowInsets.Type.statusBars() or WindowInsets.Type.displayCutout()).top
                placeMenu()
                insets
            }
        }
        screen.addOnLayoutChangeListener { _, _, _, _, _, _, _, _, _ -> placeMenu() }
        setContentView(root)
        pages()
        window.insetsController?.systemBarsBehavior = WindowInsetsController.BEHAVIOR_SHOW_TRANSIENT_BARS_BY_SWIPE

        session.page = this
        screen.onSeen = { yes ->
            if (yes) applyDisplayRefreshRate()
            // The page before this one can lose its surface after this one has got its own; Windows would stop drawing.
            if (session.page === this) session.seen(yes)
        }
        screen.onTouch = { ms, fingers -> session.link?.touch(ms, fingers) }
        session.onNewFrame = { f, part ->
            screen.show(f, part)
            if (session.windows.showFps) countHudFrame()
        }
        session.frame?.let { screen.show(it) }
        session.onState = ::show
        session.onNewColors = { show(session.state) }
        volumeControlStream = android.media.AudioManager.STREAM_MUSIC
        session.onSoundHint = { h ->
            val text = when (h) {
                Sound.Hint.ANDROID_IS_SILENT -> R.string.sound_android_is_silent
                Sound.Hint.ANOTHER_APP_PLAYS -> R.string.sound_another_app_plays
                Sound.Hint.NO_STREAM -> R.string.sound_no_stream
            }
            runOnUiThread { Toast.makeText(this, text, Toast.LENGTH_LONG).show() }
        }
        session.camera.onAsk = ::askForCamera
        session.wifi.onAsk = ::askForNames
        applyDisplayRefreshRate()
        updateFpsHud()
        show(session.state)

        // For apps that target 36 Android 16 calls nothing else.
        if (Build.VERSION.SDK_INT >= 33) onBackInvokedDispatcher.registerOnBackInvokedCallback(OnBackInvokedDispatcher.PRIORITY_DEFAULT, ::back)
        if (Build.VERSION.SDK_INT >= 33 && checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }
    }

    /** The app's own pages, in Windows' colours. */
    private fun pages() {
        look = Look(this)
        root.removeViews(1, root.childCount - 1)
        dark = Look(this, look.colors.copy(light = false))
        panel = Panel(this, look, session, ::pick) { settings(SettingsActivity.LOGS) }
        black = Panel(this, dark, session, ::pick) { settings(SettingsActivity.LOGS) }
        guide = Guide(this, look, session.windows.limit, start = { session.start() }, despite = { session.startDespite() })
        menu = look.iconButton(R.drawable.ic_settings, R.string.menu) { settings(null) }
        fpsBadge = TextView(this).apply {
            typeface = Typeface.MONOSPACE
            textSize = 11f
            setTextColor(0xFF4ADE80.toInt())
            setBackgroundColor(0x88000000.toInt())
            val px = look.epx(8)
            val py = look.epx(4)
            setPadding(px, py, px, py)
            visibility = View.GONE
        }
        for (p in listOf(panel, black)) root.addView(p.apply { visibility = View.GONE }, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        root.addView(guide, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        if (tech.rtmhd.windroid81.metro.Wp81Theme.gamepadEnabled(this)) {
            val pad = tech.rtmhd.windroid81.metro.GamepadOverlay(this) { code, down ->
                session.link?.key(code, down)
            }
            root.addView(pad, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
        if (tech.rtmhd.windroid81.metro.Wp81Theme.trackpadEnabled(this)) {
            val trackpad = tech.rtmhd.windroid81.tools.TrackpadOverlay(
                this,
                onMove = { dx, dy ->
                    val fingers = listOf("0 2 ${(dx * 2).toInt().coerceIn(0, Session.WIDTH)} ${(dy * 2).toInt().coerceIn(0, Session.HEIGHT)}")
                    session.link?.touch(SystemClock.uptimeMillis(), fingers)
                },
                onClick = { right ->
                    if (right) session.link?.key(0x02, true) else session.link?.key(0x01, true)
                    if (right) session.link?.key(0x02, false) else session.link?.key(0x01, false)
                },
            )
            root.addView(trackpad, FrameLayout.LayoutParams(MATCH_PARENT, MATCH_PARENT))
        }
        toolboxQuickBtn = TextView(this).apply {
            text = "⊞"
            contentDescription = "WinDroid8.1 Toolbox & Live Store"
            gravity = Gravity.CENTER
            setTextColor(Color.WHITE)
            textSize = 18f
            setBackgroundColor(0x66000000)
            setOnClickListener {
                startActivity(Intent(this@MainActivity, tech.rtmhd.windroid81.metro.MetroHomeActivity::class.java))
            }
        }
        browserQuickBtn = TextView(this).apply {
            text = "🌐"
            contentDescription = "Chromium Mobile Browser"
            gravity = Gravity.CENTER
            textSize = 18f
            setBackgroundColor(0x66000000)
            setOnClickListener {
                startActivity(Intent(this@MainActivity, tech.rtmhd.windroid81.browser.MetroBrowserActivity::class.java))
            }
        }
        root.addView(fpsBadge, FrameLayout.LayoutParams(WRAP_CONTENT, WRAP_CONTENT, Gravity.TOP or Gravity.START))
        root.addView(toolboxQuickBtn, FrameLayout.LayoutParams(look.epx(44), look.epx(44), Gravity.TOP or Gravity.END).apply {
            rightMargin = look.epx(98)
        })
        root.addView(browserQuickBtn, FrameLayout.LayoutParams(look.epx(44), look.epx(44), Gravity.TOP or Gravity.END).apply {
            rightMargin = look.epx(50)
        })
        root.addView(menu, FrameLayout.LayoutParams(look.epx(48), look.epx(48), Gravity.TOP or Gravity.END))
        root.requestApplyInsets()
        Look.bars(this)
        updateFpsHud()
    }

    private fun settings(page: String?) =
        startActivity(Intent(this, SettingsActivity::class.java).putExtra(SettingsActivity.FROM_WINDOWS, true).putExtra(SettingsActivity.PAGE, page))

    /** Android's bar at the top, or what the camera takes of the screen there. */
    private var bars = 0

    /** Beside Windows, where the phone's screen is longer than that of Windows; over it, and hardly to be seen, where it is not. */
    private fun placeMenu() {
        val windows = session.state == Session.State.Running
        val on = if (session.state == Session.State.Starting) dark else look
        val free = (root.height - screen.height) / 2
        val beside = free >= look.epx(40)
        // Below the camera, if that is in the corner's height and there is room.
        val menuY = (if (!windows) bars else if (beside) maxOf((free - look.epx(48)) / 2, minOf(bars, free - look.epx(48))) else 0).toFloat()
        menu.translationY = menuY
        browserQuickBtn.translationY = menuY
        toolboxQuickBtn.translationY = menuY
        fpsBadge.translationY = menuY
        // It is white on black there, whatever Windows' colours are: what is beside Windows' screen is black.
        menu.imageTintList = ColorStateList.valueOf(if (!windows) on.fore else if (beside) 0xBFFFFFFF.toInt() else Color.WHITE)
        menu.background = look.pressed(ColorDrawable(if (windows && !beside) 0x66000000 else 0), if (windows) 0x33FFFFFF else on.part(0.2f))
        menu.alpha = if (windows && !beside) 0.5f else 1f
    }

    private var resumed = false

    override fun onPause() {
        super.onPause()
        resumed = false
        updater.onActivityPaused(this)
    }

    override fun onResume() {
        super.onResume()
        resumed = true
        applyDisplayRefreshRate()
        updateFpsHud()
        guide.look()
        askForCamera()
        askForNames()
        updater.onActivityResumed(this)
    }

    private fun updateFpsHud() {
        if (!::fpsBadge.isInitialized) return
        val show = session.windows.showFps && session.state == Session.State.Running
        if (show) {
            fpsBadge.visibility = View.VISIBLE
            if (fpsBadge.text.isEmpty()) fpsBadge.text = "${session.targetRefreshRate()} Hz"
        } else {
            fpsBadge.visibility = View.GONE
        }
    }

    private fun countHudFrame() {
        val now = System.nanoTime()
        if (hudSinceNs == 0L) {
            hudSinceNs = now
            hudFrames = 1
            return
        }
        val n = ++hudFrames
        val elapsed = now - hudSinceNs
        if (elapsed >= 1_000_000_000L) {
            val fps = n * 1e9 / elapsed
            hudSinceNs = now
            hudFrames = 0
            val text = "%.1f FPS · %dHz".format(java.util.Locale.ROOT, fps, session.targetRefreshRate())
            runOnUiThread { if (!isDestroyed && ::fpsBadge.isInitialized && session.windows.showFps) fpsBadge.text = text }
        }
    }

    /** Detects the display's max refresh rate and requests the matching high-refresh display mode & Surface rate. */
    private fun applyDisplayRefreshRate() {
        val d: Display = display ?: return
        val current = d.mode ?: return
        val sameSize = d.supportedModes.filter {
            it.physicalWidth == current.physicalWidth && it.physicalHeight == current.physicalHeight
        }.ifEmpty { listOf(current) }
        val maxHz = sameSize.maxOf { kotlin.math.round(it.refreshRate).toInt() }.coerceIn(30, 240)
        session.displayMaxRefreshRate = maxHz
        val targetHz = session.targetRefreshRate()
        val chosen = sameSize.minByOrNull { kotlin.math.abs(it.refreshRate - targetHz) } ?: current
        if (window.attributes.preferredDisplayModeId != chosen.modeId) {
            window.attributes = window.attributes.apply { preferredDisplayModeId = chosen.modeId }
        }
        val surface = screen.holder.surface
        if (surface != null && surface.isValid) {
            runCatching {
                surface.setFrameRate(
                    targetHz.toFloat(),
                    Surface.FRAME_RATE_COMPATIBILITY_FIXED_SOURCE,
                    Surface.CHANGE_FRAME_RATE_ONLY_IF_SEAMLESS,
                )
            }
        }
    }

    /** A question for a permission is on the screen: the camera's, or that for the names of Wi-Fi networks. */
    private var asks = false

    /** A Windows program wants the camera for the first time. If nobody sees the app then, the question comes when it is seen again. */
    private var askedAt = 0L
    private var blocked: Dialog? = null

    private fun askForCamera() {
        if (!session.camera.asking || asks || !resumed) return
        asks = true
        askedAt = SystemClock.uptimeMillis()
        requestPermissions(arrayOf(Manifest.permission.CAMERA), CAMERA)
    }

    /** The user looks at the Wi-Fi networks in Windows. Android asks for the location then, so it is said first what for. */
    private fun askForNames() {
        if (!session.wifi.asking || asks || !resumed) return
        asks = true
        Ask(this, getString(R.string.wifi_title), getString(R.string.wifi_why), R.string.wifi_go_on, R.string.wifi_no, refused = { named(false) }) {
            askedAt = SystemClock.uptimeMillis()
            requestPermissions(arrayOf(Manifest.permission.ACCESS_FINE_LOCATION, Manifest.permission.ACCESS_COARSE_LOCATION), NAMES)
        }.show()
    }

    private fun named(yes: Boolean) {
        asks = false
        session.wifi.answered(yes)
        askForCamera()
    }

    override fun onRequestPermissionsResult(code: Int, permissions: Array<String>, results: IntArray) {
        super.onRequestPermissionsResult(code, permissions, results)
        when (code) {
            CAMERA -> {
                asks = false
                // Without a result Android has not shown the question, as another one was there.
                if (results.isEmpty()) return
                val yes = results[0] == PackageManager.PERMISSION_GRANTED
                session.camera.answered(yes)
                if (!yes && unasked(Manifest.permission.CAMERA)) onlySettingsHelp(R.string.camera_blocked, R.string.camera_blocked_how)
                askForNames()
            }
            // The user may allow the rough location only; that gives no names.
            NAMES -> {
                if (results.isEmpty()) {
                    asks = false
                    return
                }
                val yes = results.getOrNull(permissions.indexOf(Manifest.permission.ACCESS_FINE_LOCATION)) == PackageManager.PERMISSION_GRANTED
                named(yes)
                if (!yes && unasked(Manifest.permission.ACCESS_FINE_LOCATION)) onlySettingsHelp(R.string.wifi_blocked, R.string.wifi_blocked_how)
            }
            else -> {
                askForCamera()
                askForNames()
            }
        }
    }

    /** After two refusals Android answers "no" by itself, at once and without a question. Then only its settings help. */
    private fun unasked(permission: String) = SystemClock.uptimeMillis() - askedAt < 400 && !shouldShowRequestPermissionRationale(permission)

    private fun onlySettingsHelp(title: Int, how: Int) {
        if (isFinishing || blocked?.isShowing == true) return
        blocked = Ask(this, getString(title), getString(how), R.string.camera_blocked_open) {
            startActivity(Intent(Settings.ACTION_APPLICATION_DETAILS_SETTINGS, Uri.fromParts("package", packageName, null)))
        }.apply { show() }
    }

    /** Android has no type for a pack, so every file can be chosen. */
    private fun pick() {
        try {
            startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), PACK)
        } catch (e: ActivityNotFoundException) {
            Toast.makeText(this, "$e", Toast.LENGTH_LONG).show()
        }
    }

    override fun onActivityResult(code: Int, result: Int, data: Intent?) {
        super.onActivityResult(code, result, data)
        val pack = (if (code == PACK) data?.data else null) ?: return
        session.check(pack, wrong = { why ->
            if (!isFinishing && !isDestroyed) Ask(this, getString(R.string.pick), why, no = null).show()
        }) { session.take(pack) }
    }

    override fun onDestroy() {
        super.onDestroy()
        updater.onActivityDestroyed(this)
        // Android may end this page only after it has made the next one, as when the app is opened after an update: that one listens then.
        if (session.page === this) {
            session.page = null
            session.onState = {}
            session.onNewColors = {}
            session.onSoundHint = {}
            session.camera.onAsk = {}
            session.wifi.onAsk = {}
            session.onNewFrame = { _, _ -> }
        }
        screen.release()
    }

    private fun show(s: Session.State) {
        val windows = s == Session.State.Running
        if (look.old()) pages()
        guide.show(s == Session.State.Limited)
        for (p in listOf(panel, black)) {
            p.animate().cancel()
            val here = if (s == Session.State.Starting) black else panel
            if (windows && p.visibility == View.VISIBLE) {
                p.animate().alpha(0f).setDuration(300).withEndAction { p.visibility = View.GONE }
            } else {
                p.alpha = 1f
                p.visibility = if (!windows && p === here) View.VISIBLE else View.GONE
                if (p.visibility == View.VISIBLE) p.show(s)
            }
        }
        Look.dress(this, light = look.colors.light && s != Session.State.Starting)
        // Windows has the whole screen; the time and the battery stay to be seen for who waits for a download.
        window.insetsController?.apply { if (windows) hide(WindowInsets.Type.systemBars()) else show(WindowInsets.Type.systemBars()) }
        placeMenu()
        updateFpsHud()
        if (s is Session.State.Unpacking) window.addFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON) else window.clearFlags(WindowManager.LayoutParams.FLAG_KEEP_SCREEN_ON)
    }

    /** Keys of a keyboard. */
    override fun dispatchKeyEvent(e: KeyEvent): Boolean {
        val volume = when (e.keyCode) {
            KeyEvent.KEYCODE_VOLUME_UP -> 0xAF
            KeyEvent.KEYCODE_VOLUME_DOWN -> 0xAE
            KeyEvent.KEYCODE_VOLUME_MUTE -> 0xAD
            else -> 0
        }
        if (volume != 0) {
            val windows = session.state == Session.State.Running
            return windows && session.volume(volume, e.action == KeyEvent.ACTION_DOWN) || super.dispatchKeyEvent(e)
        }
        val code = when (e.keyCode) {
            KeyEvent.KEYCODE_ENTER -> 0x0D
            KeyEvent.KEYCODE_DEL -> 0x08
            KeyEvent.KEYCODE_TAB -> 0x09
            KeyEvent.KEYCODE_SPACE -> 0x20
            KeyEvent.KEYCODE_ESCAPE -> 0x1B
            KeyEvent.KEYCODE_META_LEFT -> 0x5B
            KeyEvent.KEYCODE_DPAD_LEFT -> 0x25
            KeyEvent.KEYCODE_DPAD_UP -> 0x26
            KeyEvent.KEYCODE_DPAD_RIGHT -> 0x27
            KeyEvent.KEYCODE_DPAD_DOWN -> 0x28
            KeyEvent.KEYCODE_NUMPAD_ENTER -> 0x0D
            KeyEvent.KEYCODE_FORWARD_DEL -> 0x2E
            KeyEvent.KEYCODE_MOVE_HOME -> 0x24
            KeyEvent.KEYCODE_MOVE_END -> 0x23
            KeyEvent.KEYCODE_PAGE_UP -> 0x21
            KeyEvent.KEYCODE_PAGE_DOWN -> 0x22
            KeyEvent.KEYCODE_CAPS_LOCK -> 0x14
            KeyEvent.KEYCODE_SHIFT_LEFT -> 0xA0
            KeyEvent.KEYCODE_SHIFT_RIGHT -> 0xA1
            KeyEvent.KEYCODE_CTRL_LEFT -> 0xA2
            KeyEvent.KEYCODE_CTRL_RIGHT -> 0xA3
            KeyEvent.KEYCODE_ALT_LEFT -> 0xA4
            KeyEvent.KEYCODE_ALT_RIGHT -> 0xA5
            KeyEvent.KEYCODE_SEMICOLON -> 0xBA
            KeyEvent.KEYCODE_EQUALS -> 0xBB
            KeyEvent.KEYCODE_COMMA -> 0xBC
            KeyEvent.KEYCODE_MINUS -> 0xBD
            KeyEvent.KEYCODE_PERIOD -> 0xBE
            KeyEvent.KEYCODE_SLASH -> 0xBF
            KeyEvent.KEYCODE_GRAVE -> 0xC0
            KeyEvent.KEYCODE_LEFT_BRACKET -> 0xDB
            KeyEvent.KEYCODE_BACKSLASH -> 0xDC
            KeyEvent.KEYCODE_RIGHT_BRACKET -> 0xDD
            KeyEvent.KEYCODE_APOSTROPHE -> 0xDE
            in KeyEvent.KEYCODE_0..KeyEvent.KEYCODE_9 -> 0x30 + e.keyCode - KeyEvent.KEYCODE_0
            in KeyEvent.KEYCODE_A..KeyEvent.KEYCODE_Z -> 0x41 + e.keyCode - KeyEvent.KEYCODE_A
            else -> return super.dispatchKeyEvent(e)
        }
        val link = session.link
        if (link == null || session.state != Session.State.Running) return super.dispatchKeyEvent(e)
        if (e.action == KeyEvent.ACTION_DOWN || e.action == KeyEvent.ACTION_UP) link.key(code, e.action == KeyEvent.ACTION_DOWN)
        return true
    }

    /** Android's Back is Windows' Back button too. */
    private fun back() {
        val link = session.link
        if (link != null && session.state == Session.State.Running) {
            link.key(0xA6, true) // VK_BROWSER_BACK
            link.key(0xA6, false)
        } else {
            moveTaskToBack(true)
        }
    }

    @Deprecated("Only called before Android 13")
    override fun onBackPressed() = back()

    private companion object {
        /** The number of the question for the camera; 1 is the one for notifications. */
        const val CAMERA = 2

        /** The one for the names of Wi-Fi networks. */
        const val NAMES = 3

        /** The one for a file. */
        const val PACK = 4
    }
}
