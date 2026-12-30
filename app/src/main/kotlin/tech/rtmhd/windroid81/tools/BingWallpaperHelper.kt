package tech.rtmhd.windroid81.tools

import android.content.Context
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import org.json.JSONObject
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File
import java.net.HttpURLConnection
import java.net.URL

/**
 * Fetches & caches Microsoft Bing's public daily wallpaper for the Metro Start Screen
 * (clean-room alternative to ImMobile's BingWallpapers extension).
 */
object BingWallpaperHelper {
    private const val API_URL = "https://www.bing.com/HPImageArchive.aspx?format=js&idx=0&n=1&mkt=en-US"
    private const val KEY_TITLE = "bing_wallpaper_title"
    private const val KEY_COPY = "bing_wallpaper_copyright"

    private fun cacheFile(context: Context): File = File(context.filesDir, "bing_wallpaper.jpg")

    fun loadBitmap(context: Context): Bitmap? {
        val f = cacheFile(context)
        return if (f.isFile) runCatching { BitmapFactory.decodeFile(f.absolutePath) }.getOrNull() else null
    }

    fun title(context: Context): String = Wp81Theme.prefs(context).getString(KEY_TITLE, "").orEmpty()
    fun copyright(context: Context): String = Wp81Theme.prefs(context).getString(KEY_COPY, "").orEmpty()

    fun fetchToday(context: Context): Result<String> = runCatching {
        val id = TaskMonitor.start("Bing Daily Wallpaper")
        try {
            val conn = (URL(API_URL).openConnection() as HttpURLConnection).apply {
                connectTimeout = 8_000
                readTimeout = 10_000
            }
            val json = conn.inputStream.bufferedReader().use { it.readText() }
            val imgObj = JSONObject(json).getJSONArray("images").getJSONObject(0)
            val relUrl = imgObj.getString("url")
            val fullUrl = if (relUrl.startsWith("http")) relUrl else "https://www.bing.com$relUrl"
            val title = imgObj.optString("title", "Bing Daily Wallpaper")
            val copy = imgObj.optString("copyright", "")

            val imgConn = (URL(fullUrl).openConnection() as HttpURLConnection).apply {
                connectTimeout = 10_000
                readTimeout = 20_000
            }
            val dst = cacheFile(context)
            imgConn.inputStream.use { input ->
                dst.outputStream().use { out -> input.copyTo(out) }
            }
            Wp81Theme.prefs(context).edit()
                .putString(KEY_TITLE, title)
                .putString(KEY_COPY, copy)
                .apply()
            TaskMonitor.finish(id, "Saved")
            title
        } catch (e: Exception) {
            TaskMonitor.finish(id, "Failed: ${e.message}")
            throw e
        }
    }
}
