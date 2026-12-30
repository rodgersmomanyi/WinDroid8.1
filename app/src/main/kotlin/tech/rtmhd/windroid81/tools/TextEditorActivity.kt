package tech.rtmhd.windroid81.tools

import android.app.Activity
import android.app.AlertDialog
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.util.TypedValue
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File

/**
 * Clean-room Code & Text Editor with monospaced editing, Find & Replace,
 * line count, font-size toggle, and direct Save / Save As on `C:\`.
 */
class TextEditorActivity : Activity() {
    companion object {
        const val EXTRA_PATH = "text_editor_path"
    }

    private var target: File? = null
    private var textSizeSp = 13f
    private lateinit var editor: EditText
    private lateinit var status: TextView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val path = intent?.getStringExtra(EXTRA_PATH)
        target = path?.let { File(it) }
        val initial = target?.takeIf { it.isFile }?.runCatching { readText() }?.getOrDefault("") ?: ""

        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@TextEditorActivity, 12)
            setPadding(p, Wp81Theme.dp(this@TextEditorActivity, 16), p, p)
        }
        root.addView(TextView(this).apply {
            text = "code editor · ${target?.name ?: "untitled.txt"}"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 20f)
            typeface = Wp81Theme.lightTypeface()
        })

        val bar = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        fun b(label: String, color: Int = 0xFF2B2B2B.toInt(), fn: () -> Unit) = Button(this).apply {
            text = label; isAllCaps = false; setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            background = ColorDrawable(color)
            layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(this@TextEditorActivity, 38), 1f).apply {
                setMargins(2, 6, 2, 6)
            }
            setOnClickListener { fn() }
        }
        bar.addView(b("Save", Wp81Theme.accentColor(this)) { save() })
        bar.addView(b("Find/Repl") { promptFindReplace() })
        bar.addView(b("A+/A-") {
            textSizeSp = when {
                textSizeSp < 13f -> 13f
                textSizeSp < 16f -> 16f
                else -> 10.5f
            }
            editor.setTextSize(TypedValue.COMPLEX_UNIT_SP, textSizeSp)
        })
        root.addView(bar)

        editor = EditText(this).apply {
            setText(initial)
            setTextColor(0xFFE6EDF3.toInt())
            setHintTextColor(0xFF666666.toInt())
            hint = "Write code, XML, INI, or notes…"
            typeface = Typeface.MONOSPACE
            setTextSize(TypedValue.COMPLEX_UNIT_SP, textSizeSp)
            gravity = android.view.Gravity.TOP or android.view.Gravity.START
            background = ColorDrawable(0xFF0D1117.toInt())
            val p = Wp81Theme.dp(this@TextEditorActivity, 10)
            setPadding(p, p, p, p)
        }
        val scroll = ScrollView(this).apply { isFillViewport = true; addView(editor) }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))

        status = TextView(this).apply {
            text = "Lines: ${initial.lines().size} · Chars: ${initial.length}"
            setTextColor(Wp81Theme.subColor(this@TextEditorActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            setPadding(0, Wp81Theme.dp(this@TextEditorActivity, 6), 0, 0)
        }
        root.addView(status)
        Wp81Theme.applyInsets(root, 12, 10, 12, 10)
        setContentView(root)
    }

    private fun save() {
        val f = target ?: File(filesDir, "windows/Data/Users/Public/Documents/untitled_${System.currentTimeMillis()}.txt").also {
            it.parentFile?.mkdirs()
            target = it
        }
        runCatching {
            val content = editor.text.toString()
            f.writeText(content)
            status.text = "Saved ${f.name} · Lines: ${content.lines().size} · Chars: ${content.length}"
            Toast.makeText(this, "Saved ${f.name}", Toast.LENGTH_SHORT).show()
        }.onFailure { Toast.makeText(this, "Save failed: ${it.message}", Toast.LENGTH_LONG).show() }
    }

    private fun promptFindReplace() {
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(24, 12, 24, 0) }
        val findEt = EditText(this).apply { hint = "Find" }
        val replEt = EditText(this).apply { hint = "Replace with" }
        box.addView(findEt); box.addView(replEt)
        AlertDialog.Builder(this).setTitle("Find & Replace").setView(box)
            .setPositiveButton("Replace All") { _, _ ->
                val f = findEt.text.toString()
                if (f.isNotEmpty()) {
                    val cur = editor.text.toString()
                    val count = cur.split(f).size - 1
                    editor.setText(cur.replace(f, replEt.text.toString()))
                    Toast.makeText(this, "Replaced $count occurrence(s)", Toast.LENGTH_SHORT).show()
                }
            }.setNegativeButton("Cancel", null).show()
    }
}
