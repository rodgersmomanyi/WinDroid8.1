package tech.rtmhd.windroid81.companion

import android.app.Activity
import android.app.AlertDialog
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.ViewGroup
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import tech.rtmhd.windroid81.store.XapInspector
import tech.rtmhd.windroid81.tools.ArchiveHelper
import tech.rtmhd.windroid81.tools.HexEditorActivity
import tech.rtmhd.windroid81.tools.TextEditorActivity
import android.content.Intent
import java.io.File
import java.util.Locale

/**
 * Enhanced Metro File Manager+ over the Windows `drive_c/` tree (`Downloads`, `Documents`,
 * `Pictures`, `Music`, `Videos`, `WinDroid81`, `C:\`), with search, mkdir, rename, delete,
 * text viewer, and one-tap `.xap`/`.appx` inspection.
 */
class FileManagerPlusActivity : Activity() {
    private lateinit var rootDrive: File
    private lateinit var curDir: File
    private lateinit var pathView: TextView
    private lateinit var listBox: LinearLayout
    private var filterText = ""

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        rootDrive = File(filesDir, "windows").apply { mkdirs() }
        curDir = rootDrive
        // Ensure standard public folders exist
        listOf("Downloads", "Documents", "Pictures", "Music", "Videos").forEach {
            File(rootDrive, "Data/Users/Public/$it").mkdirs()
        }
        File(rootDrive, "WinDroid81/AutoInstall").mkdirs()

        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@FileManagerPlusActivity, 14)
            setPadding(p, Wp81Theme.dp(this@FileManagerPlusActivity, 18), p, p)
        }

        root.addView(TextView(this).apply {
            text = "file manager+"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        })

        // Quick jump row
        val jumps = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        listOf("C:\\" to rootDrive, "Downloads" to File(rootDrive, "Data/Users/Public/Downloads"), "Docs" to File(rootDrive, "Data/Users/Public/Documents"), "WinDroid81" to File(rootDrive, "WinDroid81")).forEach { (label, dir) ->
            jumps.addView(TextView(this).apply {
                text = label
                setTextColor(Color.WHITE)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
                gravity = Gravity.CENTER
                background = ColorDrawable(Wp81Theme.accentColor(this@FileManagerPlusActivity))
                layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(this@FileManagerPlusActivity, 32), 1f).apply {
                    setMargins(0, 0, Wp81Theme.dp(this@FileManagerPlusActivity, 4), 0)
                }
                setOnClickListener {
                    Wp81Sounds.tileTap(this@FileManagerPlusActivity)
                    curDir = dir.apply { mkdirs() }
                    render()
                }
            })
        }
        root.addView(jumps, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@FileManagerPlusActivity, 8)
        })

        pathView = TextView(this).apply {
            setTextColor(Wp81Theme.subColor(this@FileManagerPlusActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            setPadding(0, Wp81Theme.dp(this@FileManagerPlusActivity, 8), 0, Wp81Theme.dp(this@FileManagerPlusActivity, 6))
        }
        root.addView(pathView)

        val actions = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        fun act(label: String, fn: () -> Unit): TextView = TextView(this).apply {
            text = label
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
            gravity = Gravity.CENTER
            background = ColorDrawable(Wp81Theme.surfaceColor(this@FileManagerPlusActivity))
            layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(this@FileManagerPlusActivity, 34), 1f).apply {
                setMargins(0, 0, Wp81Theme.dp(this@FileManagerPlusActivity, 4), 0)
            }
            setOnClickListener { fn() }
        }
        actions.addView(act("↑ Up") {
            if (curDir.canonicalPath != rootDrive.canonicalPath) {
                curDir = curDir.parentFile ?: rootDrive
                render()
            }
        })
        actions.addView(act("+ Folder") { promptMkdir() })
        actions.addView(act("Filter") { promptFilter() })
        root.addView(actions)

        listBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val scroll = ScrollView(this).apply { addView(listBox) }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f).apply {
            topMargin = Wp81Theme.dp(this@FileManagerPlusActivity, 8)
        })

        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
        render()
    }

    private fun winPath(f: File): String {
        val rel = f.canonicalPath.removePrefix(rootDrive.canonicalPath).trimStart('/').replace('/', '\\')
        return if (rel.isEmpty()) "C:\\" else "C:\\$rel"
    }

    private fun render() {
        val fg = Wp81Theme.fgColor(this)
        pathView.text = winPath(curDir) + if (filterText.isNotEmpty()) "  (filter: $filterText)" else ""
        listBox.removeAllViews()
        val items = curDir.listFiles().orEmpty()
            .filter { filterText.isBlank() || it.name.contains(filterText, ignoreCase = true) }
            .sortedWith(compareByDescending<File> { it.isDirectory }.thenBy { it.name.lowercase(Locale.ROOT) })

        if (items.isEmpty()) {
            listBox.addView(TextView(this).apply {
                text = "(empty folder)"
                setTextColor(Wp81Theme.subColor(this@FileManagerPlusActivity))
                setPadding(0, Wp81Theme.dp(this@FileManagerPlusActivity, 14), 0, 0)
            })
            return
        }
        for (item in items) {
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                val p = Wp81Theme.dp(this@FileManagerPlusActivity, 10)
                setPadding(p, p, p, p)
                background = ColorDrawable(Wp81Theme.surfaceColor(this@FileManagerPlusActivity))
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = Wp81Theme.dp(this@FileManagerPlusActivity, 4)
                }
                setOnClickListener {
                    if (item.isDirectory) {
                        curDir = item
                        render()
                    } else {
                        showFileActions(item)
                    }
                }
            }
            val icon = TextView(this).apply {
                text = if (item.isDirectory) "▣" else "▤"
                setTextColor(if (item.isDirectory) 0xFFF0A30A.toInt() else Wp81Theme.accentColor(this@FileManagerPlusActivity))
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 18f)
                setPadding(0, 0, Wp81Theme.dp(this@FileManagerPlusActivity, 10), 0)
            }
            val meta = TextView(this).apply {
                text = if (item.isDirectory) item.name else "${item.name}\n${item.length()} bytes"
                setTextColor(fg)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            }
            row.addView(icon)
            row.addView(meta, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
            listBox.addView(row)
        }
    }

    private fun showFileActions(file: File) {
        val opts = mutableListOf("Edit in Code Editor", "Open in Hex Editor", "View as Text", "Compress to .zip", "Rename", "Delete")
        if (ArchiveHelper.isArchive(file)) opts.add(0, "Extract Archive")
        val ext = file.extension.lowercase(Locale.ROOT)
        if (ext == "xap" || ext == "appx" || ext == "msix") opts.add(0, "Inspect Package Manifest")
        AlertDialog.Builder(this)
            .setTitle(file.name)
            .setItems(opts.toTypedArray()) { _, idx ->
                when (opts[idx]) {
                    "Edit in Code Editor" -> startActivity(Intent(this, TextEditorActivity::class.java).putExtra(TextEditorActivity.EXTRA_PATH, file.absolutePath))
                    "Open in Hex Editor" -> startActivity(Intent(this, HexEditorActivity::class.java).putExtra(HexEditorActivity.EXTRA_PATH, file.absolutePath))
                    "Extract Archive" -> {
                        val dst = File(file.parentFile, file.nameWithoutExtension)
                        val res = ArchiveHelper.extract(file, dst)
                        Toast.makeText(this, res.fold(onSuccess = { "Extracted $it files -> ${dst.name}" }, onFailure = { "Error: ${it.message}" }), Toast.LENGTH_LONG).show()
                        render()
                    }
                    "Compress to .zip" -> {
                        val dst = File(file.parentFile, "${file.nameWithoutExtension}.zip")
                        val res = ArchiveHelper.compress(file, dst)
                        Toast.makeText(this, res.fold(onSuccess = { "Created ${dst.name}" }, onFailure = { "Error: ${it.message}" }), Toast.LENGTH_LONG).show()
                        render()
                    }
                    "Inspect Package Manifest" -> {
                        val info = XapInspector.inspect(file)
                        val msg = info.fold(
                            onSuccess = { "Title: ${it.title}\nKind: ${it.kind} (${it.runtime})\nVersion: ${it.version}\nArch: ${it.architecture}\nPublisher: ${it.publisher}\nCaps: ${it.capabilities.joinToString()}" },
                            onFailure = { "Invalid package: ${it.message}" },
                        )
                        AlertDialog.Builder(this).setTitle("Manifest").setMessage(msg).setPositiveButton("OK", null).show()
                    }
                    "View as Text" -> {
                        val text = runCatching { file.readText().take(8000) }.getOrElse { "(cannot read: ${it.message})" }
                        AlertDialog.Builder(this).setTitle(file.name).setMessage(text).setPositiveButton("Close", null).show()
                    }
                    "Rename" -> {
                        val input = EditText(this).apply { setText(file.name) }
                        AlertDialog.Builder(this).setTitle("Rename").setView(input)
                            .setPositiveButton("Save") { _, _ ->
                                val dst = File(file.parentFile, input.text.toString().trim())
                                if (file.renameTo(dst)) render()
                            }
                            .setNegativeButton("Cancel", null).show()
                    }
                    "Delete" -> {
                        AlertDialog.Builder(this).setTitle("Delete ${file.name}?")
                            .setPositiveButton("Delete") { _, _ ->
                                file.delete()
                                Toast.makeText(this, "Deleted", Toast.LENGTH_SHORT).show()
                                render()
                            }
                            .setNegativeButton("Cancel", null).show()
                    }
                }
            }
            .show()
    }

    private fun promptMkdir() {
        val input = EditText(this).apply { hint = "Folder name" }
        AlertDialog.Builder(this).setTitle("New Folder").setView(input)
            .setPositiveButton("Create") { _, _ ->
                val name = input.text.toString().trim()
                if (name.isNotEmpty() && !name.contains('/')) {
                    File(curDir, name).mkdirs()
                    render()
                }
            }
            .setNegativeButton("Cancel", null).show()
    }

    private fun promptFilter() {
        val input = EditText(this).apply { setText(filterText); hint = "Filter by name" }
        AlertDialog.Builder(this).setTitle("Filter").setView(input)
            .setPositiveButton("Apply") { _, _ -> filterText = input.text.toString().trim(); render() }
            .setNeutralButton("Clear") { _, _ -> filterText = ""; render() }
            .show()
    }
}
