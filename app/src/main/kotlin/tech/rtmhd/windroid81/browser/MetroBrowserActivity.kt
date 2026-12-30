package tech.rtmhd.windroid81.browser

import android.annotation.SuppressLint
import android.app.Activity
import android.app.AlertDialog
import android.app.DownloadManager
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.KeyEvent
import android.view.View
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.webkit.CookieManager
import android.webkit.ValueCallback
import android.webkit.WebChromeClient
import android.webkit.WebResourceRequest
import android.webkit.WebResourceResponse
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.ProgressBar
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import tech.rtmhd.windroid81.tools.TaskMonitor
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale
import java.util.concurrent.Executors

/**
 * Preinstalled Modern Chromium Mobile browser for WinDroid8.1.
 *
 * Features:
 *  - Modern Android-Chromium engine with Incognito / Private tabs
 *  - HTML5 fullscreen video & web file upload (`ACTION_OPEN_DOCUMENT`)
 *  - Force Dark Mode on web pages (API 33+ algorithmic darkening + safe CSS fallback)
 *  - Persistent Bookmarks Manager, Browsing History, Search Engine selector & Downloads log
 *  - Opera Mini-inspired Extreme Lite / Data-Saver mode & text-only toggle
 *  - Desktop Site toggle, View Page Source, Find in Page, and interactive DevTools JS Console
 *  - Windows guest URL bridge (`EXTRA_URL` from Link.kt / Session.kt)
 */
class MetroBrowserActivity : Activity() {
    private class BrowserTab(
        var title: String,
        var url: String,
        val incognito: Boolean,
        val webView: WebView,
    )

    private val dlPool = Executors.newSingleThreadExecutor()
    private val tabs = mutableListOf<BrowserTab>()
    private var activeIdx = 0
    private var uaMode = 0 // 0=Chromium Mobile 132, 1=Chromium Desktop, 2=WP8.1 IE11
    private var fileChooserCallback: ValueCallback<Array<Uri>>? = null
    private var customView: View? = null
    private var customViewCallback: WebChromeClient.CustomViewCallback? = null

    private lateinit var rootFrame: FrameLayout
    private lateinit var fullscreenContainer: FrameLayout
    private lateinit var webContainer: FrameLayout
    private lateinit var bottomBar: LinearLayout
    private lateinit var urlBar: EditText
    private lateinit var progress: ProgressBar
    private lateinit var liteBadge: TextView
    private lateinit var tabCountBtn: TextView

    companion object {
        const val EXTRA_URL = "browser_open_url"
        private const val REQ_FILE_CHOOSER = 7701
        private const val UA_CHROMIUM_MOBILE =
            "Mozilla/5.0 (Linux; Android 14; K) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/132.0.0.0 Mobile Safari/537.36"
        private const val UA_CHROMIUM_DESKTOP =
            "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/132.0.0.0 Safari/537.36"
        private const val UA_WP81_IE11 =
            "Mozilla/5.0 (Mobile; Windows Phone 8.1; Android 4.0; ARM; Trident/7.0; Touch; rv:11.0; IEMobile/11.0; NOKIA; Lumia 930) like iPhone OS 7_0_3 Mac OS X AppleWebKit/537 (KHTML, like Gecko) Mobile Safari/537"
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val accent = Wp81Theme.accentColor(this)
        window.statusBarColor = Color.BLACK
        window.navigationBarColor = Color.BLACK

        rootFrame = FrameLayout(this).apply { setBackgroundColor(Color.BLACK) }

        val mainCol = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(Color.BLACK)
        }

        // Top compact Chromium + Lite-Mode strip
        val topStrip = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(0xFF101218.toInt())
            gravity = Gravity.CENTER_VERTICAL
            val px = Wp81Theme.dp(this@MetroBrowserActivity, 8)
            setPadding(px, Wp81Theme.dp(this@MetroBrowserActivity, 5), px, Wp81Theme.dp(this@MetroBrowserActivity, 5))
        }
        liteBadge = TextView(this).apply {
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
            typeface = Wp81Theme.semiTypeface()
            val px = Wp81Theme.dp(this@MetroBrowserActivity, 7)
            setPadding(px, Wp81Theme.dp(this@MetroBrowserActivity, 3), px, Wp81Theme.dp(this@MetroBrowserActivity, 3))
            setOnClickListener {
                Wp81Sounds.tileTap(this@MetroBrowserActivity)
                Wp81Theme.setBrowserLiteMode(this@MetroBrowserActivity, !Wp81Theme.browserLiteMode(this@MetroBrowserActivity))
                updateLiteBadge()
                activeTab()?.webView?.reload()
            }
        }
        val imgBtn = stripBtn(if (Wp81Theme.browserNoImages(this)) "text-only" else "images") { v ->
            val next = !Wp81Theme.browserNoImages(this)
            Wp81Theme.setBrowserNoImages(this, next)
            v.text = if (next) "text-only" else "images"
            tabs.forEach { it.webView.settings.loadsImagesAutomatically = !next }
            activeTab()?.webView?.reload()
        }
        val bmBtn = stripBtn("★") { showBookmarksDialog() }
        val histBtn = stripBtn("⏱") { showHistoryDialog() }
        val incogBtn = stripBtn("🕶") { openNewTab(homeUrl(), incognito = true) }

        topStrip.addView(liteBadge)
        topStrip.addView(View(this), LinearLayout.LayoutParams(0, 1, 1f))
        topStrip.addView(imgBtn)
        topStrip.addView(bmBtn)
        topStrip.addView(histBtn)
        topStrip.addView(incogBtn)
        mainCol.addView(topStrip)

        progress = ProgressBar(this, null, android.R.attr.progressBarStyleHorizontal).apply {
            max = 100
            progressDrawable.setTint(accent)
            visibility = View.GONE
        }
        mainCol.addView(progress, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Wp81Theme.dp(this, 3)))

        webContainer = FrameLayout(this)
        mainCol.addView(webContainer, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))

        // Authentic WP8.1 bottom Chromium omnibox
        bottomBar = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            setBackgroundColor(0xFF1A1A1A.toInt())
            gravity = Gravity.CENTER_VERTICAL
            val px = Wp81Theme.dp(this@MetroBrowserActivity, 6)
            setPadding(px, px, px, px)
        }
        val backBtn = iconBtn("←") {
            val wv = activeTab()?.webView
            if (wv != null && wv.canGoBack()) wv.goBack() else finish()
        }
        urlBar = EditText(this).apply {
            hint = "search or type URL"
            setHintTextColor(0xFF888888.toInt())
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
            setSingleLine(true)
            imeOptions = EditorInfo.IME_ACTION_GO
            background = ColorDrawable(0xFF2B2B2B.toInt())
            val p = Wp81Theme.dp(this@MetroBrowserActivity, 9)
            setPadding(p, p / 2, p, p / 2)
            setOnEditorActionListener { _, actionId, ev ->
                if (actionId == EditorInfo.IME_ACTION_GO || (ev != null && ev.keyCode == KeyEvent.KEYCODE_ENTER)) {
                    navigateTo(text.toString())
                    true
                } else false
            }
        }
        val refreshBtn = iconBtn("↻") { activeTab()?.webView?.reload() }
        tabCountBtn = iconBtn("1") { showTabsDialog() }.apply {
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            typeface = Wp81Theme.semiTypeface()
        }
        val moreBtn = iconBtn("⋯") { showMenu() }

        bottomBar.addView(backBtn)
        bottomBar.addView(urlBar, LinearLayout.LayoutParams(0, Wp81Theme.dp(this, 40), 1f).apply {
            setMargins(Wp81Theme.dp(this@MetroBrowserActivity, 4), 0, Wp81Theme.dp(this@MetroBrowserActivity, 4), 0)
        })
        bottomBar.addView(refreshBtn)
        bottomBar.addView(tabCountBtn)
        bottomBar.addView(moreBtn)
        mainCol.addView(bottomBar)

        rootFrame.addView(mainCol, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        fullscreenContainer = FrameLayout(this).apply {
            setBackgroundColor(Color.BLACK)
            visibility = View.GONE
        }
        rootFrame.addView(fullscreenContainer, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))

        Wp81Theme.applyInsets(mainCol)
        setContentView(rootFrame)
        updateLiteBadge()

        val initialUrl = intent?.getStringExtra(EXTRA_URL)
            ?: intent?.dataString
            ?: homeUrl()
        openNewTab(initialUrl, incognito = false)
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        val u = intent?.getStringExtra(EXTRA_URL) ?: intent?.dataString ?: return
        openNewTab(u, incognito = false)
    }

    private fun homeUrl(): String = BrowserStore.searchEngine(this).homeUrl

    private fun stripBtn(label: String, onClick: (TextView) -> Unit): TextView = TextView(this).apply {
        text = label
        setTextColor(0xFFE0E0E0.toInt())
        setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
        setPadding(Wp81Theme.dp(this@MetroBrowserActivity, 8), Wp81Theme.dp(this@MetroBrowserActivity, 2), Wp81Theme.dp(this@MetroBrowserActivity, 8), Wp81Theme.dp(this@MetroBrowserActivity, 2))
        setOnClickListener {
            Wp81Sounds.tileTap(this@MetroBrowserActivity)
            onClick(this)
        }
    }

    private fun iconBtn(glyph: String, onClick: () -> Unit): TextView = TextView(this).apply {
        text = glyph
        setTextColor(Color.WHITE)
        setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f)
        gravity = Gravity.CENTER
        val w = Wp81Theme.dp(this@MetroBrowserActivity, 36)
        layoutParams = LinearLayout.LayoutParams(w, Wp81Theme.dp(this@MetroBrowserActivity, 40))
        setOnClickListener {
            Wp81Sounds.tileTap(this@MetroBrowserActivity)
            onClick()
        }
    }

    private fun activeTab(): BrowserTab? = tabs.getOrNull(activeIdx)

    @SuppressLint("SetJavaScriptEnabled")
    private fun createWebView(incognito: Boolean): WebView = WebView(this).apply {
        settings.javaScriptEnabled = true
        settings.domStorageEnabled = !incognito
        settings.useWideViewPort = true
        settings.loadWithOverviewMode = true
        settings.builtInZoomControls = true
        settings.displayZoomControls = false
        settings.allowFileAccess = true
        settings.mediaPlaybackRequiresUserGesture = false
        settings.mixedContentMode = WebSettings.MIXED_CONTENT_COMPATIBILITY_MODE
        settings.loadsImagesAutomatically = !Wp81Theme.browserNoImages(this@MetroBrowserActivity)
        settings.cacheMode = if (incognito) WebSettings.LOAD_NO_CACHE else WebSettings.LOAD_DEFAULT
        applyForceDark(this)
        CookieManager.getInstance().setAcceptCookie(!incognito)
        applyUserAgent(this)

        webViewClient = object : WebViewClient() {
            override fun shouldInterceptRequest(view: WebView?, request: WebResourceRequest?): WebResourceResponse? {
                val u = request?.url?.toString() ?: return null
                return LiteModeEngine.shouldIntercept(this@MetroBrowserActivity, u)
            }

            override fun onPageFinished(view: WebView?, url: String?) {
                super.onPageFinished(view, url)
                val tab = tabs.firstOrNull { it.webView === view }
                if (tab != null && url != null) {
                    tab.url = url
                    tab.title = view?.title?.takeIf { it.isNotBlank() } ?: url
                    if (!tab.incognito) BrowserStore.recordHistory(this@MetroBrowserActivity, tab.title, url)
                }
                if (view === activeTab()?.webView && url != null) {
                    urlBar.setText(url)
                }
                if (Wp81Theme.browserLiteMode(this@MetroBrowserActivity)) {
                    view?.evaluateJavascript(LiteModeEngine.readerCssInjectionJs(), null)
                }
                if (BrowserStore.forceDark(this@MetroBrowserActivity) && Build.VERSION.SDK_INT < 33) {
                    view?.evaluateJavascript(
                        "(function(){document.documentElement.style.filter='invert(0.92) hue-rotate(180deg)';})();",
                        null,
                    )
                }
                updateLiteBadge()
            }
        }

        webChromeClient = object : WebChromeClient() {
            override fun onProgressChanged(view: WebView?, newProgress: Int) {
                if (view === activeTab()?.webView) {
                    this@MetroBrowserActivity.progress.visibility = if (newProgress in 1..99) View.VISIBLE else View.GONE
                    this@MetroBrowserActivity.progress.progress = newProgress
                }
            }

            override fun onReceivedTitle(view: WebView?, title: String?) {
                tabs.firstOrNull { it.webView === view }?.let {
                    if (!title.isNullOrBlank()) it.title = title
                }
            }

            override fun onShowCustomView(view: View?, callback: CustomViewCallback?) {
                if (view == null) return
                if (customView != null) {
                    callback?.onCustomViewHidden()
                    return
                }
                customView = view
                customViewCallback = callback
                fullscreenContainer.addView(view, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
                fullscreenContainer.visibility = View.VISIBLE
            }

            override fun onHideCustomView() {
                customView?.let { fullscreenContainer.removeView(it) }
                customView = null
                fullscreenContainer.visibility = View.GONE
                customViewCallback?.onCustomViewHidden()
                customViewCallback = null
            }

            override fun onShowFileChooser(
                webView: WebView?,
                filePathCallback: ValueCallback<Array<Uri>>?,
                fileChooserParams: FileChooserParams?,
            ): Boolean {
                fileChooserCallback?.onReceiveValue(null)
                fileChooserCallback = filePathCallback
                return runCatching {
                    val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
                        addCategory(Intent.CATEGORY_OPENABLE)
                        type = "*/*"
                    }
                    startActivityForResult(intent, REQ_FILE_CHOOSER)
                    true
                }.getOrElse {
                    fileChooserCallback = null
                    false
                }
            }
        }

        setDownloadListener { url, _, _, _, _ -> downloadToWindows(url) }
    }

    private fun applyForceDark(wv: WebView) {
        if (Build.VERSION.SDK_INT >= 33) {
            wv.settings.isAlgorithmicDarkeningAllowed = BrowserStore.forceDark(this)
        }
    }

    private fun applyUserAgent(wv: WebView) {
        wv.settings.userAgentString = when (uaMode) {
            1 -> UA_CHROMIUM_DESKTOP
            2 -> UA_WP81_IE11
            else -> UA_CHROMIUM_MOBILE
        }
    }

    private fun openNewTab(url: String, incognito: Boolean) {
        val wv = createWebView(incognito)
        val tab = BrowserTab(if (incognito) "Private Tab" else "Loading…", url, incognito, wv)
        tabs.add(tab)
        switchToTab(tabs.lastIndex)
        wv.loadUrl(normalizeUrl(url))
    }

    private fun switchToTab(idx: Int) {
        if (idx !in tabs.indices) return
        activeIdx = idx
        webContainer.removeAllViews()
        val tab = tabs[idx]
        webContainer.addView(tab.webView, FrameLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT))
        urlBar.setText(tab.url)
        tabCountBtn.text = tabs.size.toString()
        bottomBar.setBackgroundColor(if (tab.incognito) 0xFF2D1B4E.toInt() else 0xFF1A1A1A.toInt())
        urlBar.setBackgroundColor(if (tab.incognito) 0xFF422970.toInt() else 0xFF2B2B2B.toInt())
    }

    private fun normalizeUrl(raw: String): String {
        val s = raw.trim()
        if (s.isEmpty()) return homeUrl()
        if (s.startsWith("http://") || s.startsWith("https://") || s.startsWith("about:")) return s
        return if (s.contains(".") && !s.contains(" ")) {
            "https://$s"
        } else {
            val q = URLEncoder.encode(s, "UTF-8")
            BrowserStore.searchEngine(this).queryPrefix + q
        }
    }

    private fun navigateTo(raw: String) {
        val url = normalizeUrl(raw)
        activeTab()?.let {
            it.url = url
            it.webView.loadUrl(url)
        } ?: openNewTab(url, incognito = false)
    }

    private fun updateLiteBadge() {
        val on = Wp81Theme.browserLiteMode(this)
        val saved = LiteModeEngine.formatBytes(LiteModeEngine.bytesSaved(this))
        liteBadge.text = if (on) "LITE · $saved" else "FULL"
        liteBadge.background = ColorDrawable(if (on) 0xFF008A00.toInt() else 0xFF0050EF.toInt())
    }

    private fun showBookmarksDialog() {
        val list = BrowserStore.bookmarks(this)
        val labels = listOf("+ Bookmark current page") + list.map { "★ ${it.title}\n   ${it.url}" }
        AlertDialog.Builder(this)
            .setTitle("Bookmarks")
            .setItems(labels.toTypedArray()) { _, i ->
                if (i == 0) {
                    activeTab()?.let {
                        BrowserStore.addBookmark(this, it.title, it.url)
                        Toast.makeText(this, "Bookmarked!", Toast.LENGTH_SHORT).show()
                    }
                } else {
                    navigateTo(list[i - 1].url)
                }
            }
            .setNeutralButton("Manage") { _, _ ->
                if (list.isEmpty()) return@setNeutralButton
                val names = list.map { it.title }.toTypedArray()
                AlertDialog.Builder(this)
                    .setTitle("Tap bookmark to delete")
                    .setItems(names) { _, idx ->
                        list.removeAt(idx)
                        BrowserStore.saveBookmarks(this, list)
                        Toast.makeText(this, "Bookmark removed", Toast.LENGTH_SHORT).show()
                    }
                    .show()
            }
            .show()
    }

    private fun showHistoryDialog() {
        val hist = BrowserStore.history(this)
        if (hist.isEmpty()) {
            Toast.makeText(this, "History is empty", Toast.LENGTH_SHORT).show()
            return
        }
        val fmt = SimpleDateFormat("MMM d HH:mm", Locale.getDefault())
        val labels = hist.map { "${it.title}\n${fmt.format(Date(it.timeMs))} · ${it.url}" }.toTypedArray()
        AlertDialog.Builder(this)
            .setTitle("History (${hist.size})")
            .setItems(labels) { _, i -> navigateTo(hist[i].url) }
            .setNegativeButton("Clear All") { _, _ ->
                BrowserStore.clearHistory(this)
                Toast.makeText(this, "History cleared", Toast.LENGTH_SHORT).show()
            }
            .show()
    }

    private fun showDownloadsDialog() {
        val dls = BrowserStore.downloads(this)
        if (dls.isEmpty()) {
            Toast.makeText(this, "No downloads yet (saved to C:\\Data\\Users\\Public\\Downloads)", Toast.LENGTH_SHORT).show()
            return
        }
        val labels = dls.map { "${it.fileName} (${LiteModeEngine.formatBytes(it.sizeBytes)})\n${it.path}" }.toTypedArray()
        AlertDialog.Builder(this)
            .setTitle("Downloads")
            .setItems(labels) { _, _ -> }
            .setPositiveButton("Close", null)
            .show()
    }

    private fun showTabsDialog() {
        val labels = tabs.mapIndexed { i, t ->
            val pfx = if (i == activeIdx) "● " else ""
            val priv = if (t.incognito) "[Private] " else ""
            "$pfx$priv${t.title}"
        } + listOf("+ New Tab", "+ New Private Tab")
        AlertDialog.Builder(this)
            .setTitle("Tabs (${tabs.size})")
            .setItems(labels.toTypedArray()) { _, i ->
                when (i) {
                    tabs.size -> openNewTab(homeUrl(), incognito = false)
                    tabs.size + 1 -> openNewTab(homeUrl(), incognito = true)
                    else -> switchToTab(i)
                }
            }
            .setNeutralButton("Close Current") { _, _ ->
                if (tabs.size > 1) {
                    tabs.removeAt(activeIdx).webView.destroy()
                    switchToTab((activeIdx - 1).coerceAtLeast(0))
                }
            }
            .show()
    }

    private fun showMenu() {
        val uaName = when (uaMode) { 1 -> "Chromium Desktop"; 2 -> "WP8.1 IE11"; else -> "Chromium Mobile" }
        val engName = BrowserStore.searchEngine(this).name
        val darkOn = if (BrowserStore.forceDark(this)) "ON" else "OFF"
        val items = arrayOf(
            "New Tab",
            "New Private Tab",
            "Downloads",
            "Bookmarks",
            "History",
            "Search Engine: $engName",
            "User-Agent: $uaName",
            "Force Dark Pages: $darkOn",
            "Find in Page",
            "View Page Source",
            "DevTools JS Console",
            "Share URL",
            "Reset Data-Saver Stats",
            "Home",
        )
        AlertDialog.Builder(this)
            .setTitle("Chromium Mobile")
            .setItems(items) { _, i ->
                when (i) {
                    0 -> openNewTab(homeUrl(), incognito = false)
                    1 -> openNewTab(homeUrl(), incognito = true)
                    2 -> showDownloadsDialog()
                    3 -> showBookmarksDialog()
                    4 -> showHistoryDialog()
                    5 -> pickSearchEngine()
                    6 -> {
                        uaMode = (uaMode + 1) % 3
                        tabs.forEach { applyUserAgent(it.webView) }
                        activeTab()?.webView?.reload()
                        Toast.makeText(this, "UA: ${when (uaMode) { 1 -> "Desktop"; 2 -> "WP8.1 IE11"; else -> "Mobile" }}", Toast.LENGTH_SHORT).show()
                    }
                    7 -> {
                        val next = !BrowserStore.forceDark(this)
                        BrowserStore.setForceDark(this, next)
                        tabs.forEach { applyForceDark(it.webView) }
                        activeTab()?.webView?.reload()
                    }
                    8 -> promptFindInPage()
                    9 -> viewPageSource()
                    10 -> openJsConsole()
                    11 -> activeTab()?.url?.let { u ->
                        startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, u), "Share URL"))
                    }
                    12 -> {
                        LiteModeEngine.resetStats(this)
                        updateLiteBadge()
                    }
                    13 -> navigateTo(homeUrl())
                }
            }
            .show()
    }

    private fun pickSearchEngine() {
        val names = BrowserStore.SEARCH_ENGINES.map { it.name }.toTypedArray()
        AlertDialog.Builder(this)
            .setTitle("Search Engine")
            .setSingleChoiceItems(names, BrowserStore.engineIndex(this)) { d, idx ->
                BrowserStore.setEngineIndex(this, idx)
                Toast.makeText(this, "Search: ${names[idx]}", Toast.LENGTH_SHORT).show()
                d.dismiss()
            }
            .show()
    }

    private fun viewPageSource() {
        val wv = activeTab()?.webView ?: return
        wv.evaluateJavascript("document.documentElement.outerHTML") { raw ->
            val tv = TextView(this).apply {
                text = raw?.take(20_000) ?: "(empty)"
                typeface = Typeface.MONOSPACE
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 10.5f)
                setTextColor(Color.WHITE)
                setPadding(20, 20, 20, 20)
            }
            val sc = ScrollView(this).apply { setBackgroundColor(0xFF0E1117.toInt()); addView(tv) }
            AlertDialog.Builder(this).setTitle("Page Source").setView(sc).setPositiveButton("Close", null).show()
        }
    }

    private fun openJsConsole() {
        val wv = activeTab()?.webView ?: return
        val input = EditText(this).apply {
            hint = "e.g. document.title"
            typeface = Typeface.MONOSPACE
        }
        AlertDialog.Builder(this)
            .setTitle("DevTools JS Console")
            .setView(input)
            .setPositiveButton("Eval") { _, _ ->
                val expr = input.text.toString()
                wv.evaluateJavascript(expr) { res ->
                    AlertDialog.Builder(this)
                        .setTitle("Result")
                        .setMessage(res ?: "null")
                        .setPositiveButton("OK", null)
                        .show()
                }
            }
            .setNegativeButton("Cancel", null)
            .show()
    }

    private fun promptFindInPage() {
        val input = EditText(this)
        AlertDialog.Builder(this)
            .setTitle("Find in page")
            .setView(input)
            .setPositiveButton("Find") { _, _ -> activeTab()?.webView?.findAllAsync(input.text.toString()) }
            .setNegativeButton("Clear") { _, _ -> activeTab()?.webView?.clearMatches() }
            .show()
    }

    private fun downloadToWindows(url: String) {
        val rawPath = Uri.parse(url).path.orEmpty()
        val pathLeaf = rawPath.substringAfterLast('/').takeIf { it.isNotBlank() }
        val fileName = pathLeaf ?: Uri.parse(url).lastPathSegment?.takeIf { it.isNotBlank() } ?: "download_${System.currentTimeMillis()}"
        val ext = fileName.substringAfterLast('.', "").lowercase()
        val isPackage = ext in setOf("xap", "appx", "appxbundle", "msix", "msixbundle", "cer")
        val targetDir = if (isPackage) {
            File(cacheDir, "downloads").apply { mkdirs() }
        } else {
            File(filesDir, "windows/Data/Users/Public/Downloads").apply { mkdirs() }
        }
        val dst = File(targetDir, fileName)
        Toast.makeText(this, if (isPackage) "Downloading package $fileName…" else "Downloading $fileName…", Toast.LENGTH_SHORT).show()
        val taskId = TaskMonitor.start("Download: $fileName")
        dlPool.execute {
            val ok = runCatching {
                val conn = URL(url).openConnection() as HttpURLConnection
                conn.connectTimeout = 12_000
                conn.readTimeout = 45_000
                conn.setRequestProperty(
                    "User-Agent",
                    "Mozilla/5.0 (Linux; Android 14; Pixel 7 Pro) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36",
                )
                val cookies = CookieManager.getInstance().getCookie(url)
                if (!cookies.isNullOrBlank()) conn.setRequestProperty("Cookie", cookies)
                conn.inputStream.use { input ->
                    dst.outputStream().use { output -> input.copyTo(output, 64 * 1024) }
                }
                true
            }.getOrDefault(false)
            TaskMonitor.finish(taskId, if (ok) "Saved $fileName" else "Failed")
            runOnUiThread {
                if (ok) {
                    BrowserStore.recordDownload(this, BrowserStore.DownloadEntry(fileName, dst.absolutePath, url, dst.length(), System.currentTimeMillis()))
                    if (isPackage) {
                        Toast.makeText(this, "Opening $fileName in WinDroid Installer…", Toast.LENGTH_SHORT).show()
                        startActivity(Intent(this, run.w10m.app.InstallActivity::class.java).apply {
                            putExtra(run.w10m.app.InstallActivity.EXTRA_LOCAL_FILE, dst.absolutePath)
                        })
                    } else {
                        Toast.makeText(this, "Saved to C:\\Data\\Users\\Public\\Downloads\\$fileName", Toast.LENGTH_LONG).show()
                    }
                } else {
                    runCatching {
                        val req = DownloadManager.Request(Uri.parse(url)).setNotificationVisibility(DownloadManager.Request.VISIBILITY_VISIBLE_NOTIFY_COMPLETED)
                        getSystemService(DownloadManager::class.java)?.enqueue(req)
                    }
                }
            }
        }
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_FILE_CHOOSER) {
            val results = if (resultCode == RESULT_OK && data?.data != null) arrayOf(data.data!!) else null
            fileChooserCallback?.onReceiveValue(results)
            fileChooserCallback = null
        }
    }

    @Deprecated("Deprecated in Java")
    override fun onBackPressed() {
        if (customView != null) {
            activeTab()?.webView?.webChromeClient?.onHideCustomView()
            return
        }
        val wv = activeTab()?.webView
        if (wv != null && wv.canGoBack()) wv.goBack() else super.onBackPressed()
    }

    override fun onDestroy() {
        super.onDestroy()
        tabs.forEach { it.webView.destroy() }
        dlPool.shutdownNow()
    }
}
