package tech.rtmhd.windroid81.browser

import android.content.Context
import android.net.Uri
import android.webkit.WebResourceResponse
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.ByteArrayInputStream
import java.util.Locale

/**
 * Opera Mini-inspired Extreme Lite & Data-Saver engine for MetroBrowserActivity.
 *
 * Blocks ad/tracker domains, strips heavy web fonts & autoplay media in Lite Mode,
 * optionally blocks images for text-only browsing, and injects a clean mobile reader CSS.
 */
object LiteModeEngine {
    private const val KEY_BYTES_SAVED = "browser_bytes_saved"
    private const val KEY_REQ_BLOCKED = "browser_requests_blocked"

    private val BLOCKED_DOMAINS = listOf(
        "doubleclick.net",
        "googlesyndication.com",
        "googleadservices.com",
        "google-analytics.com",
        "googletagmanager.com",
        "facebook.net",
        "connect.facebook.net",
        "scorecardresearch.com",
        "taboola.com",
        "outbrain.com",
        "adservice.google.com",
        "ads.twitter.com",
        "ads-twitter.com",
        "amazon-adsystem.com",
        "criteo.com",
        "quantserve.com",
        "hotjar.com",
        "mixpanel.com",
        "segment.io",
        "sentry.io",
        "pubmatic.com",
        "rubiconproject.com",
        "openx.net",
        "adnxs.com",
        "popads.net",
    )

    private val FONT_EXTS = setOf("woff", "woff2", "ttf", "otf", "eot")
    private val HEAVY_MEDIA_EXTS = setOf("mp4", "webm", "m4v", "avi", "mov")

    fun bytesSaved(context: Context): Long =
        Wp81Theme.prefs(context).getLong(KEY_BYTES_SAVED, 0L)

    fun requestsBlocked(context: Context): Long =
        Wp81Theme.prefs(context).getLong(KEY_REQ_BLOCKED, 0L)

    fun resetStats(context: Context) {
        Wp81Theme.prefs(context).edit().putLong(KEY_BYTES_SAVED, 0L).putLong(KEY_REQ_BLOCKED, 0L).apply()
    }

    private fun recordSaving(context: Context, estimatedBytes: Long) {
        val prefs = Wp81Theme.prefs(context)
        prefs.edit()
            .putLong(KEY_BYTES_SAVED, prefs.getLong(KEY_BYTES_SAVED, 0L) + estimatedBytes)
            .putLong(KEY_REQ_BLOCKED, prefs.getLong(KEY_REQ_BLOCKED, 0L) + 1L)
            .apply()
    }

    fun shouldIntercept(context: Context, url: String): WebResourceResponse? {
        if (!Wp81Theme.browserLiteMode(context)) return null
        val uri = runCatching { Uri.parse(url) }.getOrNull() ?: return null
        val host = uri.host?.lowercase(Locale.ROOT).orEmpty()
        val path = uri.path?.lowercase(Locale.ROOT).orEmpty()
        val ext = path.substringAfterLast('.', "")

        if (BLOCKED_DOMAINS.any { host == it || host.endsWith(".$it") }) {
            recordSaving(context, 48_000L)
            return emptyResponse("text/plain")
        }
        if (ext in FONT_EXTS) {
            recordSaving(context, 75_000L)
            return emptyResponse("font/woff2")
        }
        if (ext in HEAVY_MEDIA_EXTS) {
            recordSaving(context, 450_000L)
            return emptyResponse("text/plain")
        }
        return null
    }

    private fun emptyResponse(mime: String): WebResourceResponse =
        WebResourceResponse(mime, "utf-8", ByteArrayInputStream(ByteArray(0)))

    fun readerCssInjectionJs(): String =
        "(function(){" +
            "if(document.getElementById('wp81-lite-css'))return;" +
            "var s=document.createElement('style');s.id='wp81-lite-css';" +
            "s.innerHTML='body{max-width:100%!important;overflow-x:hidden!important;line-height:1.45!important;} " +
            "img,video{max-width:100%!important;height:auto!important;} " +
            "[class*=\"cookie\"],[id*=\"cookie\"],[class*=\"banner-ad\"],iframe[src*=\"ads\"]{display:none!important;}';" +
            "document.head&&document.head.appendChild(s);" +
            "})();"

    fun formatBytes(bytes: Long): String = when {
        bytes < 1024L -> "$bytes B"
        bytes < 1024L * 1024L -> String.format(Locale.ROOT, "%.1f KB", bytes / 1024.0)
        bytes < 1024L * 1024L * 1024L -> String.format(Locale.ROOT, "%.2f MB", bytes / (1024.0 * 1024.0))
        else -> String.format(Locale.ROOT, "%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0))
    }
}
