package tech.rtmhd.windroid81.companion

import android.content.ClipData
import android.content.ClipboardManager
import android.content.Context
import java.io.File

/** Two-way Android ClipboardManager <-> Windows `drive_c/WinDroid81/clipboard.txt` bridge. */
object ClipboardBridge {
    private fun clipFile(context: Context): File =
        File(context.filesDir, "windows/WinDroid81/clipboard.txt").apply { parentFile?.mkdirs() }

    fun getAndroidClipboard(context: Context): String {
        val cm = context.getSystemService(ClipboardManager::class.java) ?: return ""
        return cm.primaryClip?.getItemAt(0)?.coerceToText(context)?.toString().orEmpty()
    }

    fun setAndroidClipboard(context: Context, text: String) {
        context.getSystemService(ClipboardManager::class.java)
            ?.setPrimaryClip(ClipData.newPlainText("WinDroid8.1", text))
    }

    fun pushToWindows(context: Context, text: String) {
        runCatching { clipFile(context).writeText(text, Charsets.UTF_8) }
    }

    fun pullFromWindows(context: Context): String {
        val f = clipFile(context)
        return if (f.isFile) runCatching { f.readText(Charsets.UTF_8) }.getOrDefault("") else ""
    }
}
