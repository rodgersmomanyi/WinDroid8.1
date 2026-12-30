package tech.rtmhd.windroid81.store

import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.net.Uri
import android.os.Bundle
import android.util.TypedValue
import android.view.ViewGroup
import android.widget.HorizontalScrollView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject
import run.w10m.app.InstallActivity
import tech.rtmhd.windroid81.browser.MetroBrowserActivity
import tech.rtmhd.windroid81.games.GamesHubActivity
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File
import java.util.concurrent.Executors

/**
 * Live Store & Offline XAP / APPX App Hub for WinDroid8.1.
 * Tabs: LIVE STORE | PREINSTALLED | SIDELOADED | IMPORT & QUEUE.
 */
class AppHubActivity : Activity() {
    private var tab = 0
    private lateinit var content: LinearLayout
    private val tabBtns = mutableListOf<TextView>()
    private val pool = Executors.newSingleThreadExecutor()

    private var wp81FeedSummary = "Checking Zinc RSS…"
    private var w10mFeedSummary = "Checking Zinc RSS…"
    private var feedsLoaded = false

    companion object {
        private const val REQ_IMPORT = 9101
    }

    private fun autoInstallDir(): File = File(filesDir, "windows/WinDroid81/AutoInstall").apply { mkdirs() }
    private fun queueFile(): File = File(autoInstallDir(), "queue.json")

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@AppHubActivity, 14)
            setPadding(p, Wp81Theme.dp(this@AppHubActivity, 18), p, p)
        }

        val title = TextView(this).apply {
            text = "live store & hub"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        }
        root.addView(title)

        // Pivot tabs (classic WP8.1 horizontal pivot)
        val pivot = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        listOf("live store", "preinstalled", "sideloaded", "import").forEachIndexed { i, label ->
            val tv = TextView(this).apply {
                text = label
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
                typeface = Wp81Theme.lightTypeface()
                setPadding(0, Wp81Theme.dp(this@AppHubActivity, 10), Wp81Theme.dp(this@AppHubActivity, 18), Wp81Theme.dp(this@AppHubActivity, 10))
                setOnClickListener {
                    Wp81Sounds.tileTap(this@AppHubActivity)
                    tab = i
                    render()
                }
            }
            tabBtns += tv
            pivot.addView(tv)
        }
        root.addView(HorizontalScrollView(this).apply {
            isHorizontalScrollBarEnabled = false
            addView(pivot)
        })

        content = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val scroll = ScrollView(this).apply {
            isVerticalScrollBarEnabled = false
            addView(content)
        }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
        render()
        loadLiveStoreFeeds()
    }

    private fun loadLiveStoreFeeds() {
        if (feedsLoaded) return
        feedsLoaded = true
        pool.execute {
            val wp = LiveStoreHelper.fetchZincRssSummary(LiveStoreHelper.ZINC_RSS_WP81)
            val w10 = LiveStoreHelper.fetchZincRssSummary(LiveStoreHelper.ZINC_RSS_W10M)
            wp81FeedSummary = wp.getOrElse { "Offline (${it.message?.take(48)})" }
            w10mFeedSummary = w10.getOrElse { "Offline (${it.message?.take(48)})" }
            runOnUiThread { if (!isDestroyed && tab == 0) render() }
        }
    }

    private fun openInBrowser(url: String) {
        startActivity(Intent(this, MetroBrowserActivity::class.java).apply {
            putExtra(MetroBrowserActivity.EXTRA_URL, url)
        })
    }

    private fun installLiveStorePackage(url: String, fallbackName: String, label: String) {
        Toast.makeText(this, "Fetching $label from store.live.net.co…", Toast.LENGTH_SHORT).show()
        pool.execute {
            val res = LiveStoreHelper.downloadAndQueue(this, url, fallbackName) { msg ->
                runOnUiThread { Toast.makeText(this, msg, Toast.LENGTH_SHORT).show() }
            }
            runOnUiThread {
                res.fold(
                    onSuccess = { file ->
                        Toast.makeText(this, "Ready: ${file.name} — opening installer", Toast.LENGTH_SHORT).show()
                        startActivity(Intent(this, InstallActivity::class.java).apply {
                            putExtra(InstallActivity.EXTRA_LOCAL_FILE, file.absolutePath)
                        })
                    },
                    onFailure = { err ->
                        Toast.makeText(
                            this,
                            "Opening in Chromium Mobile (${err.message?.take(48)}) — tap Download to auto-install",
                            Toast.LENGTH_LONG,
                        ).show()
                        openInBrowser(url)
                    },
                )
            }
        }
    }

    private fun render() {
        val accent = Wp81Theme.accentColor(this)
        val fg = Wp81Theme.fgColor(this)
        tabBtns.forEachIndexed { i, tv -> tv.setTextColor(if (i == tab) accent else Wp81Theme.subColor(this)) }
        content.removeAllViews()

        when (tab) {
            0 -> renderLiveStore(accent, fg)
            1 -> renderPreinstalled(accent, fg)
            2 -> renderSideloaded(accent, fg)
            3 -> renderImportQueue(accent, fg)
        }
    }

    private fun card(title: String, desc: String, color: Int, action: () -> Unit): LinearLayout =
        LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = ColorDrawable(color)
            val p = Wp81Theme.dp(this@AppHubActivity, 14)
            setPadding(p, p, p, p)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = Wp81Theme.dp(this@AppHubActivity, 8)
            }
            addView(TextView(this@AppHubActivity).apply {
                text = title; setTextColor(Color.WHITE); setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f); typeface = Wp81Theme.semiTypeface()
            })
            addView(TextView(this@AppHubActivity).apply {
                text = desc; setTextColor(0xE6FFFFFF.toInt()); setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
            })
            setOnClickListener {
                Wp81Sounds.tileTap(this@AppHubActivity)
                action()
            }
        }

    private fun renderLiveStore(accent: Int, fg: Int) {
        val autoOn = LiveStoreHelper.isAutoPreinstallEnabled(this)
        content.addView(card(
            "One Live — Live Store (Community Store)",
            "800+ apps & games for Windows Phone 8.1 & Windows 10 Mobile.\n" +
                "WP8.1 feed: $wp81FeedSummary\n" +
                "W10M feed: $w10mFeedSummary\n" +
                "Auto-preinstall on first boot: ${if (autoOn) "ON" else "OFF"}",
            0xFF0050EF.toInt(),
        ) {
            openInBrowser(LiveStoreHelper.WEB_PORTAL_URL)
        })

        content.addView(card(
            "Install Live Store for Windows 10 Mobile",
            "Downloads official .appxbundle (app/580, MinVersion 10.0.14393.0) from store.live.net.co and queues it in Developer Mode.",
            0xFF008A00.toInt(),
        ) {
            installLiveStorePackage(LiveStoreHelper.W10M_APP_URL, "LiveStore_W10M.appxbundle", "Live Store W10M")
        })

        content.addView(card(
            "Install Live Store for Windows Phone 8.1",
            "Downloads official .xap (app/145, v1.5.x) from store.live.net.co & stages into AutoInstall for WP8.1 ARM32.",
            0xFFA20025.toInt(),
        ) {
            installLiveStorePackage(LiveStoreHelper.WP81_APP_URL, "LiveStore_WP81.xap", "Live Store WP8.1")
        })

        content.addView(card(
            "Browse Live Store Web Portal",
            "Open store.live.net.co in Chromium Mobile. Any .xap / .appx / .appxbundle download automatically opens WinDroid's installer!",
            0xFF1BA1E2.toInt(),
        ) {
            openInBrowser(LiveStoreHelper.WEB_PORTAL_URL)
        })

        content.addView(card(
            "Live Store Dev Center",
            "Publish or manage your own WP8.1, UWP, and Windows 8.1 packages at store-dev.live.net.co.",
            0xFF6A00FF.toInt(),
        ) {
            openInBrowser(LiveStoreHelper.DEV_CENTER_URL)
        })

        content.addView(card(
            "One Live Network (W10M & WP8.1)",
            "Tap to open One Live Network for Windows 10 Mobile (app/764). WP8.1 version is at store.live.net.co/app/804.",
            0xFF00ABA9.toInt(),
        ) {
            openInBrowser(LiveStoreHelper.W10M_NET_URL)
        })

        content.addView(card(
            "WP8.1 Setup Guide & CMD Injector",
            "One Live Help article #1 (requires CMD Injector on physical/native WP8.1 devices to deploy XAPs). Tap to read guide.",
            0xFF647687.toInt(),
        ) {
            openInBrowser(LiveStoreHelper.HELP_GUIDE_URL)
        })

        content.addView(card(
            "Get CMD Injector (WP8.1 GitHub)",
            "Required companion for Live Store on native Windows Phone 8.1 builds (github.com/fadilfadz01/CMD.Injector_WP8).",
            accent,
        ) {
            openInBrowser(LiveStoreHelper.CMD_INJECTOR_URL)
        })

        content.addView(TextView(this).apply {
            text = "Live Store is developed and operated by One Live & MARMAK (not bundled in git; downloaded live from official CDN). Using Live Store is subject to its Terms of Use at policies.onelive.me/legal/livestore/termsofuse."
            setTextColor(Wp81Theme.subColor(this@AppHubActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            setPadding(0, Wp81Theme.dp(this@AppHubActivity, 6), 0, Wp81Theme.dp(this@AppHubActivity, 14))
            setOnClickListener { openInBrowser(LiveStoreHelper.TERMS_URL) }
        })
    }

    private fun renderPreinstalled(accent: Int, fg: Int) {
        content.addView(card("Browser+ (Chromium + Lite Mode)", "Modern 2026 web engine with Opera Mini-style data saver, ad/tracker blocker, multi-tabs & Live Store auto-sideload.", 0xFF1BA1E2.toInt()) {
            startActivity(Intent(this, MetroBrowserActivity::class.java))
        })
        content.addView(card("Games Hub (8 Playable Native Games)", "Snake, 2048, Block Drop (Tetris), Minesweeper, Solitaire, Chess (AI & 2P), Brick Breaker, Flappy Tile.", 0xFF008A00.toInt()) {
            startActivity(Intent(this, GamesHubActivity::class.java))
        })
        content.addView(card("Legacy Opera Mini .XAP Support", "Note: Official Opera Mini WP8.1 proxy servers are largely retired on modern TLS 1.3 sites. Use Browser+ Lite Mode for real modern browsing, or import your own Opera Mini .xap under 'import'.", 0xFF647687.toInt()) {
            tab = 3; render()
        })
        content.addView(card("WinDroid Package Installer", "Forward any .appx, .appxbundle, .msix, .xap, .cer, or .zip directly to WinDroid's Developer Mode installer.", accent) {
            startActivity(Intent(this, InstallActivity::class.java))
        })
    }

    private fun renderSideloaded(accent: Int, fg: Int) {
        val dir = autoInstallDir()
        val files = dir.listFiles()?.filter { it.isFile && !it.name.endsWith(".json") }.orEmpty()
        if (files.isEmpty()) {
            content.addView(TextView(this).apply {
                text = "No sideloaded .xap or .appx packages imported yet.\n\nUse the 'live store' tab or 'import' tab to add packages."
                setTextColor(Wp81Theme.subColor(this@AppHubActivity))
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
                setPadding(0, Wp81Theme.dp(this@AppHubActivity, 16), 0, 0)
            })
            return
        }
        for (f in files) {
            val info = XapInspector.inspect(f).getOrNull()
            val title = info?.title ?: f.name
            val desc = if (info != null) {
                "${info.kind} · ${info.runtime} · v${info.version} · ${info.architecture}\nPublisher: ${info.publisher}"
            } else {
                "Package file (${f.length() / 1024} KB)"
            }
            content.addView(card(title, desc, accent) {
                startActivity(Intent(this, InstallActivity::class.java).apply {
                    putExtra(InstallActivity.EXTRA_LOCAL_FILE, f.absolutePath)
                })
            })
        }
    }

    private fun renderImportQueue(accent: Int, fg: Int) {
        content.addView(card("+ Import .XAP / .APPX / .MSIX / .ZIP", "Inspects WMAppManifest.xml / AppxManifest.xml locally and stages into C:\\WinDroid81\\AutoInstall\\queue.json.", accent) {
            startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                addCategory(Intent.CATEGORY_OPENABLE)
                type = "*/*"
            }, REQ_IMPORT)
        })
        val qf = queueFile()
        val summary = if (qf.isFile) qf.readText() else "[]"
        content.addView(TextView(this).apply {
            text = "Current Auto-Install Queue (${qf.name}):\n$summary"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            typeface = android.graphics.Typeface.MONOSPACE
            background = ColorDrawable(Wp81Theme.surfaceColor(this@AppHubActivity))
            val p = Wp81Theme.dp(this@AppHubActivity, 12)
            setPadding(p, p, p, p)
        })
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode != REQ_IMPORT || resultCode != RESULT_OK) return
        val uri = data?.data ?: return
        val name = uri.lastPathSegment?.substringAfterLast('/')?.substringAfterLast(':') ?: "pkg_${System.currentTimeMillis()}.xap"
        val dst = File(autoInstallDir(), name)
        runCatching {
            contentResolver.openInputStream(uri)?.use { input ->
                dst.outputStream().use { output -> input.copyTo(output) }
            }
            val info = XapInspector.inspect(dst).getOrNull()
            appendQueue(dst.name, info)
            Toast.makeText(this, "Staged ${info?.title ?: dst.name}", Toast.LENGTH_LONG).show()
            tab = 2
            render()
        }.onFailure {
            Toast.makeText(this, "Import failed: ${it.message}", Toast.LENGTH_LONG).show()
        }
    }

    private fun appendQueue(fileName: String, info: XapInspector.PackageInfo?) {
        val qf = queueFile()
        val arr = runCatching { JSONArray(qf.readText()) }.getOrElse { JSONArray() }
        arr.put(JSONObject().apply {
            put("file", fileName)
            put("title", info?.title ?: fileName)
            put("kind", info?.kind ?: "UNKNOWN")
            put("version", info?.version ?: "")
            put("arch", info?.architecture ?: "")
            put("timestamp", System.currentTimeMillis())
        })
        qf.writeText(arr.toString(2))
    }

    override fun onDestroy() {
        super.onDestroy()
        pool.shutdownNow()
    }
}
