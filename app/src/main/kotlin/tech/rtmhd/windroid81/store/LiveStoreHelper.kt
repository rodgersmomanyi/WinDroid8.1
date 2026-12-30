package tech.rtmhd.windroid81.store

import android.content.Context
import android.util.Log
import org.xmlpull.v1.XmlPullParser
import org.xmlpull.v1.XmlPullParserFactory
import run.w10m.app.AppInstaller
import run.w10m.app.Windows
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File
import java.io.StringReader
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Integration helper for One Live's "Live Store" community store (WP8.1 & Windows 10 Mobile).
 *
 * Fetches official signed CDN download URLs live from `store.live.net.co` (never committing
 * third-party binaries to git), reads public version updates from the Zinc RSS feeds
 * (`zinc.onelive.me/v1/rss/app/{145|580}` — no API key required), and queues packages into
 * WinDroid's `AppInstaller` / `AutoInstall` folder on first boot or on demand.
 */
object LiveStoreHelper {
    private const val TAG = "LiveStore"

    const val WP81_APP_URL = "https://store.live.net.co/app/145"
    const val W10M_APP_URL = "https://store.live.net.co/app/580"
    const val WP81_NET_URL = "https://store.live.net.co/app/804"
    const val W10M_NET_URL = "https://store.live.net.co/app/764"
    const val WEB_PORTAL_URL = "https://store.live.net.co/"
    const val DEV_CENTER_URL = "https://store-dev.live.net.co/"
    const val HELP_GUIDE_URL = "https://www.onelive.me/help/store/article/1"
    const val TERMS_URL = "https://policies.onelive.me/legal/livestore/termsofuse"
    const val CMD_INJECTOR_URL = "https://github.com/fadilfadz01/CMD.Injector_WP8/releases/latest"
    const val ZINC_RSS_WP81 = "https://zinc.onelive.me/v1/rss/app/145"
    const val ZINC_RSS_W10M = "https://zinc.onelive.me/v1/rss/app/580"

    private const val KEY_AUTO_ENABLED = "livestore_auto_enabled"
    private const val KEY_PREINSTALLED_DRIVE = "livestore_preinstalled_drive"
    private const val USER_AGENT =
        "Mozilla/5.0 (Linux; Android 14; Pixel 7 Pro) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Mobile Safari/537.36"

    private val CDN_LINK_REGEX =
        Regex("""https://cdn\.store\.live\.net\.co/updates/[^"'\s<>]+""")

    private val bgPool = Executors.newSingleThreadExecutor()
    private val inFlight = AtomicBoolean(false)

    fun isAutoPreinstallEnabled(context: Context): Boolean =
        Wp81Theme.prefs(context).getBoolean(KEY_AUTO_ENABLED, true)

    fun setAutoPreinstallEnabled(context: Context, enabled: Boolean) {
        Wp81Theme.prefs(context).edit().putBoolean(KEY_AUTO_ENABLED, enabled).apply()
    }

    fun isPreinstalledFor(context: Context, driveKey: String): Boolean =
        Wp81Theme.prefs(context).getString(KEY_PREINSTALLED_DRIVE, null) == driveKey

    private fun markPreinstalled(context: Context, driveKey: String) {
        Wp81Theme.prefs(context).edit().putString(KEY_PREINSTALLED_DRIVE, driveKey).apply()
    }

    /**
     * Resolves a live signed CDN URL (`https://cdn.store.live.net.co/updates/...`) from a
     * Live Store app detail page (`/app/145` for WP8.1 or `/app/580` for Windows 10 Mobile).
     */
    fun resolveSignedDownloadUrl(appPageUrl: String): Result<String> = runCatching {
        val conn = (URL(appPageUrl).openConnection() as HttpURLConnection).apply {
            connectTimeout = 12_000
            readTimeout = 15_000
            instanceFollowRedirects = true
            setRequestProperty("User-Agent", USER_AGENT)
            setRequestProperty("Accept", "text/html,application/xhtml+xml")
        }
        try {
            val code = conn.responseCode
            if (code !in 200..299) {
                throw IllegalStateException("HTTP $code from store.live.net.co (open in browser to download)")
            }
            val html = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
            val match = CDN_LINK_REGEX.find(html)?.value
                ?: throw IllegalStateException("No signed CDN link found (Cloudflare check or page changed — open in browser)")
            match.replace("&amp;", "&")
        } finally {
            conn.disconnect()
        }
    }

    private val VERSION_REGEX = Regex("""Current version:\s*([^<\s]+)""")
    private val MIN_OS_REGEX = Regex("""Min\.\s*system version:\s*([^<\s]+)""")

    /**
     * Fetches the live current version directly from the `store.live.net.co` app detail page
     * (no API key required). Falls back to Zinc RSS only if explicitly requested.
     */
    fun fetchAppPageVersion(appPageUrl: String): Result<String> = runCatching {
        val conn = (URL(appPageUrl).openConnection() as HttpURLConnection).apply {
            connectTimeout = 10_000
            readTimeout = 12_000
            setRequestProperty("User-Agent", USER_AGENT)
            setRequestProperty("Accept", "text/html,application/xhtml+xml")
        }
        try {
            val code = conn.responseCode
            if (code !in 200..299) throw IllegalStateException("HTTP $code")
            val html = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
            val ver = VERSION_REGEX.find(html)?.groupValues?.get(1)
            val minOs = MIN_OS_REGEX.find(html)?.groupValues?.get(1)
            when {
                ver != null && minOs != null -> "v$ver (min OS $minOs)"
                ver != null -> "v$ver"
                else -> "Live portal reachable"
            }
        } finally {
            conn.disconnect()
        }
    }

    /**
     * Fetches a human-readable summary of the latest release from the public Zinc RSS feed
     * (falls back to scraping `store.live.net.co/app/{id}` when Zinc returns AC1 missing API key).
     */
    fun fetchZincRssSummary(rssUrl: String): Result<String> {
        val rssResult = runCatching {
            val conn = (URL(rssUrl).openConnection() as HttpURLConnection).apply {
                connectTimeout = 10_000
                readTimeout = 12_000
                setRequestProperty("User-Agent", USER_AGENT)
                setRequestProperty("Accept", "application/rss+xml, application/xml, text/xml")
            }
            try {
                val code = conn.responseCode
                if (code !in 200..299) throw IllegalStateException("RSS HTTP $code")
                val xml = conn.inputStream.bufferedReader(Charsets.UTF_8).use { it.readText() }
                val parser = XmlPullParserFactory.newInstance().newPullParser()
                parser.setInput(StringReader(xml))
                var inItem = false
                var tag = ""
                var itemTitle = ""
                var pubDate = ""
                var channelTitle = ""
                while (parser.eventType != XmlPullParser.END_DOCUMENT) {
                    when (parser.eventType) {
                        XmlPullParser.START_TAG -> {
                            tag = parser.name.orEmpty()
                            if (tag.equals("item", ignoreCase = true)) inItem = true
                        }
                        XmlPullParser.TEXT -> {
                            val t = parser.text?.trim().orEmpty()
                            if (t.isNotEmpty()) {
                                if (inItem) {
                                    if (tag.equals("title", true) && itemTitle.isEmpty()) itemTitle = t
                                    if (tag.equals("pubDate", true) && pubDate.isEmpty()) pubDate = t
                                } else if (tag.equals("title", true) && channelTitle.isEmpty()) {
                                    channelTitle = t
                                }
                            }
                        }
                        XmlPullParser.END_TAG -> {
                            if (parser.name.equals("item", ignoreCase = true)) break
                            tag = ""
                        }
                    }
                    parser.next()
                }
                when {
                    itemTitle.isNotEmpty() && pubDate.isNotEmpty() -> "$itemTitle (${pubDate.take(16)})"
                    itemTitle.isNotEmpty() -> itemTitle
                    channelTitle.isNotEmpty() -> channelTitle
                    else -> "Live feed reachable"
                }
            } finally {
                conn.disconnect()
            }
        }
        if (rssResult.isSuccess) return rssResult
        val appId = rssUrl.substringAfterLast('/').takeIf { it.all(Char::isDigit) && it.isNotEmpty() }
            ?: return rssResult
        return fetchAppPageVersion("https://store.live.net.co/app/$appId")
    }

    /**
     * Downloads the package from a Live Store app page into `cache/livestore/` and stages it
     * into `AppInstaller` (for unpacked W10M drives) or `AutoInstall` (for WP8.1 / pending drives).
     * Returns the downloaded file path or queued job description.
     */
    fun downloadAndQueue(
        context: Context,
        appPageUrl: String,
        fallbackName: String,
        onProgress: (String) -> Unit = {},
    ): Result<File> = runCatching {
        onProgress("Resolving signed CDN URL…")
        val cdnUrl = resolveSignedDownloadUrl(appPageUrl).getOrThrow()
        val rawPath = android.net.Uri.parse(cdnUrl).path.orEmpty()
        val fileName = rawPath.substringAfterLast('/').takeIf {
            it.contains('.') && it.length in 5..120
        } ?: fallbackName

        val dir = File(context.cacheDir, "livestore").apply { mkdirs() }
        val dst = File(dir, fileName)
        onProgress("Downloading $fileName…")
        val conn = (URL(cdnUrl).openConnection() as HttpURLConnection).apply {
            connectTimeout = 15_000
            readTimeout = 60_000
            setRequestProperty("User-Agent", USER_AGENT)
        }
        try {
            val code = conn.responseCode
            if (code !in 200..299) throw IllegalStateException("CDN HTTP $code")
            conn.inputStream.use { src ->
                dst.outputStream().use { out -> src.copyTo(out, 64 * 1024) }
            }
        } finally {
            conn.disconnect()
        }
        if (!dst.isFile || dst.length() < 1024L) {
            throw IllegalStateException("Downloaded file is unexpectedly empty")
        }

        // Also mirror into AppHub AutoInstall directory for offline inspection / WP8.1 staging.
        runCatching {
            val autoDir = File(context.filesDir, "windows/WinDroid81/AutoInstall").apply { mkdirs() }
            dst.copyTo(File(autoDir, fileName), overwrite = true)
        }

        val win = Windows(context)
        if (win.drive.isDirectory && !win.isWp81Drive()) {
            onProgress("Queuing into Windows Developer Mode installer…")
            AppInstaller.prepareAndQueue(context, dst)
        }
        dst
    }

    /**
     * Automatically downloads & queues Live Store once per drive type after Windows completes
     * its first boot (retries silently on next boot if offline or blocked).
     */
    fun autoPreinstallIfNeeded(context: Context) {
        if (!isAutoPreinstallEnabled(context)) return
        val win = Windows(context)
        if (!win.isImageInstalled() || win.settingUp()) return
        val isWp81 = win.isWp81Drive()
        val driveKey = if (isWp81) "wp81" else "w10m"
        if (isPreinstalledFor(context, driveKey)) return
        if (!inFlight.compareAndSet(false, true)) return

        bgPool.execute {
            try {
                val url = if (isWp81) WP81_APP_URL else W10M_APP_URL
                val fallback = if (isWp81) "LiveStore_WP81.xap" else "LiveStore_W10M.appxbundle"
                val res = downloadAndQueue(context.applicationContext, url, fallback) { msg ->
                    Log.i(TAG, "auto-preinstall: $msg")
                }
                if (res.isSuccess) {
                    markPreinstalled(context.applicationContext, driveKey)
                    Log.i(TAG, "auto-preinstall queued ${res.getOrNull()?.name} for $driveKey")
                } else {
                    Log.w(TAG, "auto-preinstall deferred for $driveKey: ${res.exceptionOrNull()?.message}")
                }
            } finally {
                inFlight.set(false)
            }
        }
    }
}
