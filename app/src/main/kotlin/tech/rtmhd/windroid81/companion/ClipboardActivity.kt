package tech.rtmhd.windroid81.companion

import android.app.Activity
import android.graphics.Color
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
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme

/** Two-way Android <-> Windows Clipboard Sync activity with session history. */
class ClipboardActivity : Activity() {
    private val history = mutableListOf<String>()
    private lateinit var editor: EditText
    private lateinit var histBox: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        val accent = Wp81Theme.accentColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@ClipboardActivity, 14)
            setPadding(p, Wp81Theme.dp(this@ClipboardActivity, 18), p, p)
        }
        root.addView(TextView(this).apply {
            text = "clipboard sync"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        })

        editor = EditText(this).apply {
            setText(ClipboardBridge.getAndroidClipboard(this@ClipboardActivity))
            hint = "Shared Android ↔ Windows text"
            setHintTextColor(Wp81Theme.subColor(this@ClipboardActivity))
            setTextColor(fg)
            background = ColorDrawable(Wp81Theme.surfaceColor(this@ClipboardActivity))
            val p = Wp81Theme.dp(this@ClipboardActivity, 12)
            setPadding(p, p, p, p)
            minLines = 4
        }
        root.addView(editor, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@ClipboardActivity, 10)
        })

        val row = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        fun btn(label: String, color: Int, fn: () -> Unit): Button = Button(this).apply {
            text = label; isAllCaps = false; setTextColor(Color.WHITE)
            background = ColorDrawable(color)
            layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(this@ClipboardActivity, 42), 1f).apply {
                setMargins(0, Wp81Theme.dp(this@ClipboardActivity, 8), Wp81Theme.dp(this@ClipboardActivity, 4), 0)
            }
            setOnClickListener { Wp81Sounds.tileTap(this@ClipboardActivity); fn() }
        }
        row.addView(btn("Push → Windows", accent) {
            val txt = editor.text.toString()
            ClipboardBridge.pushToWindows(this, txt)
            ClipboardBridge.setAndroidClipboard(this, txt)
            addHistory(txt)
            Toast.makeText(this, "Synced to C:\\WinDroid81\\clipboard.txt", Toast.LENGTH_SHORT).show()
        })
        row.addView(btn("Pull ← Windows", 0xFF008A00.toInt()) {
            val txt = ClipboardBridge.pullFromWindows(this)
            editor.setText(txt)
            ClipboardBridge.setAndroidClipboard(this, txt)
            addHistory(txt)
            Toast.makeText(this, "Pulled from Windows", Toast.LENGTH_SHORT).show()
        })
        root.addView(row)

        root.addView(TextView(this).apply {
            text = "history"
            setTextColor(accent)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 16f)
            setPadding(0, Wp81Theme.dp(this@ClipboardActivity, 14), 0, Wp81Theme.dp(this@ClipboardActivity, 6))
        })
        histBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(histBox) }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
    }

    private fun addHistory(t: String) {
        if (t.isBlank()) return
        history.remove(t)
        history.add(0, t)
        histBox.removeAllViews()
        history.take(15).forEach { item ->
            histBox.addView(TextView(this).apply {
                text = item.take(120)
                setTextColor(Wp81Theme.fgColor(this@ClipboardActivity))
                background = ColorDrawable(Wp81Theme.surfaceColor(this@ClipboardActivity))
                val p = Wp81Theme.dp(this@ClipboardActivity, 10)
                setPadding(p, p, p, p)
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = Wp81Theme.dp(this@ClipboardActivity, 4)
                }
                setOnClickListener { editor.setText(item) }
            })
        }
    }
}
