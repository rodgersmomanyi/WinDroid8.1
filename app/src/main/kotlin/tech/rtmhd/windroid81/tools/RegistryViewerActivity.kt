package tech.rtmhd.windroid81.tools

import android.app.Activity
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.util.TypedValue
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File

/**
 * Clean-room Windows Registry Hive Viewer (`regf`).
 * Browses real hives in `C:\Windows\System32\config\` when unpacked, or shows a read-only
 * WP8.1 NT 6.3 virtual preview tree before an FFU image is imported.
 */
class RegistryViewerActivity : Activity() {
    private lateinit var pathView: TextView
    private lateinit var listBox: LinearLayout
    private var curHive: RegfParser.Hive? = null
    private val navStack = ArrayDeque<Pair<String, Int>>()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@RegistryViewerActivity, 14)
            setPadding(p, Wp81Theme.dp(this@RegistryViewerActivity, 18), p, p)
        }
        root.addView(TextView(this).apply {
            text = "registry viewer"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        })
        pathView = TextView(this).apply {
            text = "Select a hive"
            setTextColor(Wp81Theme.accentColor(this@RegistryViewerActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
            setPadding(0, Wp81Theme.dp(this@RegistryViewerActivity, 6), 0, Wp81Theme.dp(this@RegistryViewerActivity, 8))
        }
        root.addView(pathView)

        val backBtn = TextView(this).apply {
            text = "↑ Up"
            setTextColor(Color.WHITE)
            background = ColorDrawable(0xFF2B2B2B.toInt())
            val p = Wp81Theme.dp(this@RegistryViewerActivity, 8)
            setPadding(p * 2, p, p * 2, p)
            setOnClickListener { navigateUp() }
        }
        root.addView(backBtn, LinearLayout.LayoutParams(ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            bottomMargin = Wp81Theme.dp(this@RegistryViewerActivity, 8)
        })

        listBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(listBox) }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
        showHivePicker()
    }

    private fun showHivePicker() {
        curHive = null
        navStack.clear()
        pathView.text = "HKLM\\ (Windows Registry Hives)"
        listBox.removeAllViews()

        val configDirs = listOf(
            File(filesDir, "windows_wp81/Windows/System32/config"),
            File(filesDir, "windows/Windows/System32/config"),
        )
        val hives = configDirs.flatMap { d -> d.listFiles().orEmpty().toList() }
            .filter { it.isFile && it.name.uppercase() in setOf("SYSTEM", "SOFTWARE", "SAM", "SECURITY", "DEFAULT") }

        if (hives.isNotEmpty()) {
            hives.forEach { f ->
                addRow("▤ ${f.name} (${f.length() / 1024} KB)", "Real regf hive · ${f.parentFile?.parentFile?.parentFile?.name}", Wp81Theme.accentColor(this)) {
                    val res = RegfParser.open(f)
                    res.fold(
                        onSuccess = { h ->
                            curHive = h
                            navStack.clear()
                            navStack.addLast(f.name to h.rootOffset)
                            renderKey(h.rootOffset)
                        },
                        onFailure = { Toast.makeText(this, "Cannot parse hive: ${it.message}", Toast.LENGTH_LONG).show() },
                    )
                }
            }
        }

        // Always provide a virtual WP8.1 NT 6.3 reference preview
        addRow("❖ WP8.1 NT 6.3 Reference Preview", "No FFU required · Browse expected SOFTWARE/SYSTEM keys", 0xFF647687.toInt()) {
            showVirtualPreview()
        }
    }

    private fun renderKey(relOffset: Int) {
        val h = curHive ?: return
        val node = h.readKey(relOffset) ?: return
        pathView.text = navStack.joinToString("\\") { it.first }
        listBox.removeAllViews()
        node.subkeys.forEach { (name, off) ->
            addRow("▣ $name", "Subkey", 0xFFF0A30A.toInt()) {
                navStack.addLast(name to off)
                renderKey(off)
            }
        }
        node.values.forEach { v ->
            addRow("${v.name}  [${v.type}]", v.displayValue, Wp81Theme.accentColor(this), mono = true) {}
        }
        if (node.subkeys.isEmpty() && node.values.isEmpty()) {
            addRow("(empty key)", "", Wp81Theme.subColor(this)) {}
        }
    }

    private fun showVirtualPreview() {
        pathView.text = "PREVIEW\\HKLM\\SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion"
        listBox.removeAllViews()
        listOf(
            "ProductName [REG_SZ]" to "Windows Phone 8.1",
            "CurrentVersion [REG_SZ]" to "6.3",
            "CurrentBuild [REG_SZ]" to "14219",
            "ProcessorArchitecture [REG_SZ]" to "ARMNT (Thumb-2 / 0x01C4)",
            "HKLM\\Software\\Microsoft\\Wow64\\arm" to "Native 32-bit OS (no WOW64)",
            "HKLM\\SYSTEM\\CurrentControlSet\\Control\\Session Manager" to "smss.exe -> wininit.exe -> services.exe",
        ).forEach { (k, v) ->
            addRow(k, v, 0xFF1BA1E2.toInt(), mono = true) {}
        }
    }

    private fun navigateUp() {
        if (navStack.size > 1) {
            navStack.removeLast()
            renderKey(navStack.last().second)
        } else {
            showHivePicker()
        }
    }

    private fun addRow(title: String, sub: String, accent: Int, mono: Boolean = false, onClick: () -> Unit) {
        listBox.addView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = ColorDrawable(Wp81Theme.surfaceColor(this@RegistryViewerActivity))
            val p = Wp81Theme.dp(this@RegistryViewerActivity, 10)
            setPadding(p, p, p, p)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = Wp81Theme.dp(this@RegistryViewerActivity, 4)
            }
            addView(TextView(this@RegistryViewerActivity).apply {
                text = title
                setTextColor(accent)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
                if (mono) typeface = Typeface.MONOSPACE
            })
            if (sub.isNotEmpty()) {
                addView(TextView(this@RegistryViewerActivity).apply {
                    text = sub
                    setTextColor(Wp81Theme.fgColor(this@RegistryViewerActivity))
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
                    if (mono) typeface = Typeface.MONOSPACE
                })
            }
            setOnClickListener { Wp81Sounds.tileTap(this@RegistryViewerActivity); onClick() }
        })
    }
}
