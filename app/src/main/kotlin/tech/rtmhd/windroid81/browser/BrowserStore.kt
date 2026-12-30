package tech.rtmhd.windroid81.browser

import android.content.Context
import org.json.JSONArray
import org.json.JSONObject
import tech.rtmhd.windroid81.metro.Wp81Theme

/**
 * Persistent storage for Chromium Mobile bookmarks, browsing history, downloads log,
 * search engine selection, and Force Dark Mode preference.
 */
object BrowserStore {
    private const val KEY_BOOKMARKS = "chromium_bookmarks_json"
    private const val KEY_HISTORY = "chromium_history_json"
    private const val KEY_DOWNLOADS = "chromium_downloads_json"
    private const val KEY_ENGINE = "chromium_search_engine"
    private const val KEY_FORCE_DARK = "chromium_force_dark"

    data class Bookmark(val title: String, val url: String)
    data class HistoryEntry(val title: String, val url: String, val timeMs: Long)
    data class DownloadEntry(val fileName: String, val path: String, val url: String, val sizeBytes: Long, val timeMs: Long)
    data class SearchEngine(val name: String, val queryPrefix: String, val homeUrl: String)

    val SEARCH_ENGINES = listOf(
        SearchEngine("DuckDuckGo", "https://duckduckgo.com/?q=", "https://duckduckgo.com/"),
        SearchEngine("DuckDuckGo Lite", "https://lite.duckduckgo.com/lite/?q=", "https://lite.duckduckgo.com/lite/"),
        SearchEngine("Google", "https://www.google.com/search?q=", "https://www.google.com/"),
        SearchEngine("Bing", "https://www.bing.com/search?q=", "https://www.bing.com/"),
        SearchEngine("Brave", "https://search.brave.com/search?q=", "https://search.brave.com/"),
        SearchEngine("Startpage", "https://www.startpage.com/do/search?query=", "https://www.startpage.com/"),
        SearchEngine("FrogFind (Ultra-Lite)", "http://frogfind.com/?q=", "http://frogfind.com/"),
    )

    private val DEFAULT_BOOKMARKS = listOf(
        Bookmark("Live Store", "https://store.live.net.co/"),
        Bookmark("Live Store Dev Center", "https://store-dev.live.net.co/"),
        Bookmark("WinDroid8.1 GitHub", "https://github.com/rodgersmomanyi/WinDroid8.1"),
        Bookmark("DuckDuckGo Lite", "https://lite.duckduckgo.com/lite/"),
        Bookmark("Wikipedia Mobile", "https://en.m.wikipedia.org"),
        Bookmark("Google", "https://www.google.com"),
        Bookmark("GitHub", "https://github.com/WindySha/WinDroid"),
        Bookmark("ImMobile", "https://github.com/basharast/ImMobile"),
        Bookmark("Hacker News", "https://news.ycombinator.com"),
        Bookmark("68k News", "http://68k.news"),
        Bookmark("FrogFind", "http://frogfind.com"),
        Bookmark("Internet Archive", "https://archive.org"),
    )

    fun engineIndex(context: Context): Int =
        Wp81Theme.prefs(context).getInt(KEY_ENGINE, 0).coerceIn(0, SEARCH_ENGINES.lastIndex)

    fun setEngineIndex(context: Context, idx: Int) {
        Wp81Theme.prefs(context).edit().putInt(KEY_ENGINE, idx.coerceIn(0, SEARCH_ENGINES.lastIndex)).apply()
    }

    fun searchEngine(context: Context): SearchEngine = SEARCH_ENGINES[engineIndex(context)]

    fun forceDark(context: Context): Boolean =
        Wp81Theme.prefs(context).getBoolean(KEY_FORCE_DARK, false)

    fun setForceDark(context: Context, on: Boolean) {
        Wp81Theme.prefs(context).edit().putBoolean(KEY_FORCE_DARK, on).apply()
    }

    fun bookmarks(context: Context): MutableList<Bookmark> {
        val raw = Wp81Theme.prefs(context).getString(KEY_BOOKMARKS, null) ?: return DEFAULT_BOOKMARKS.toMutableList()
        return runCatching {
            val arr = JSONArray(raw)
            MutableList(arr.length()) { i ->
                val o = arr.getJSONObject(i)
                Bookmark(o.optString("title"), o.optString("url"))
            }
        }.getOrElse { DEFAULT_BOOKMARKS.toMutableList() }
    }

    fun saveBookmarks(context: Context, list: List<Bookmark>) {
        val arr = JSONArray()
        list.forEach { b -> arr.put(JSONObject().put("title", b.title).put("url", b.url)) }
        Wp81Theme.prefs(context).edit().putString(KEY_BOOKMARKS, arr.toString()).apply()
    }

    fun addBookmark(context: Context, title: String, url: String) {
        val list = bookmarks(context)
        if (list.none { it.url == url }) {
            list.add(0, Bookmark(title.ifBlank { url }, url))
            saveBookmarks(context, list)
        }
    }

    fun history(context: Context): MutableList<HistoryEntry> {
        val raw = Wp81Theme.prefs(context).getString(KEY_HISTORY, "[]") ?: "[]"
        return runCatching {
            val arr = JSONArray(raw)
            MutableList(arr.length()) { i ->
                val o = arr.getJSONObject(i)
                HistoryEntry(o.optString("title"), o.optString("url"), o.optLong("timeMs"))
            }
        }.getOrElse { mutableListOf() }
    }

    fun recordHistory(context: Context, title: String, url: String) {
        if (url.isBlank() || url.startsWith("about:") || url.startsWith("data:")) return
        val list = history(context)
        list.removeAll { it.url == url }
        list.add(0, HistoryEntry(title.ifBlank { url }, url, System.currentTimeMillis()))
        val trimmed = list.take(200)
        val arr = JSONArray()
        trimmed.forEach { h -> arr.put(JSONObject().put("title", h.title).put("url", h.url).put("timeMs", h.timeMs)) }
        Wp81Theme.prefs(context).edit().putString(KEY_HISTORY, arr.toString()).apply()
    }

    fun clearHistory(context: Context) {
        Wp81Theme.prefs(context).edit().putString(KEY_HISTORY, "[]").apply()
    }

    fun downloads(context: Context): MutableList<DownloadEntry> {
        val raw = Wp81Theme.prefs(context).getString(KEY_DOWNLOADS, "[]") ?: "[]"
        return runCatching {
            val arr = JSONArray(raw)
            MutableList(arr.length()) { i ->
                val o = arr.getJSONObject(i)
                DownloadEntry(o.optString("fileName"), o.optString("path"), o.optString("url"), o.optLong("sizeBytes"), o.optLong("timeMs"))
            }
        }.getOrElse { mutableListOf() }
    }

    fun recordDownload(context: Context, entry: DownloadEntry) {
        val list = downloads(context)
        list.add(0, entry)
        val arr = JSONArray()
        list.take(100).forEach { d ->
            arr.put(JSONObject().put("fileName", d.fileName).put("path", d.path).put("url", d.url).put("sizeBytes", d.sizeBytes).put("timeMs", d.timeMs))
        }
        Wp81Theme.prefs(context).edit().putString(KEY_DOWNLOADS, arr.toString()).apply()
    }
}
