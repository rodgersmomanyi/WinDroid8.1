package tech.rtmhd.windroid81.companion

import android.app.Activity
import android.app.AlertDialog
import android.content.Intent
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
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File

/** Metro Notes+ storing plain text notes directly in `C:\Data\Users\Public\Documents\Notes\`. */
class NotesActivity : Activity() {
    private lateinit var notesDir: File
    private lateinit var listBox: LinearLayout

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        notesDir = File(filesDir, "windows/Data/Users/Public/Documents/Notes").apply { mkdirs() }
        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@NotesActivity, 14)
            setPadding(p, Wp81Theme.dp(this@NotesActivity, 18), p, p)
        }
        root.addView(TextView(this).apply {
            text = "notes+"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        })
        root.addView(Button(this).apply {
            text = "+ New Note"
            isAllCaps = false
            setTextColor(Color.WHITE)
            background = ColorDrawable(Wp81Theme.accentColor(this@NotesActivity))
            setOnClickListener { openEditor(null) }
        }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Wp81Theme.dp(this, 42)).apply {
            topMargin = Wp81Theme.dp(this@NotesActivity, 10)
            bottomMargin = Wp81Theme.dp(this@NotesActivity, 10)
        })

        listBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(listBox) }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
        render()
    }

    private fun render() {
        listBox.removeAllViews()
        val files = notesDir.listFiles()?.filter { it.isFile }?.sortedByDescending { it.lastModified() }.orEmpty()
        if (files.isEmpty()) {
            listBox.addView(TextView(this).apply {
                text = "No notes yet. Notes are saved directly in Windows:\nC:\\Data\\Users\\Public\\Documents\\Notes\\"
                setTextColor(Wp81Theme.subColor(this@NotesActivity))
            })
            return
        }
        for (f in files) {
            val body = runCatching { f.readText() }.getOrDefault("")
            listBox.addView(LinearLayout(this).apply {
                orientation = LinearLayout.VERTICAL
                background = ColorDrawable(Wp81Theme.surfaceColor(this@NotesActivity))
                val p = Wp81Theme.dp(this@NotesActivity, 12)
                setPadding(p, p, p, p)
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = Wp81Theme.dp(this@NotesActivity, 6)
                }
                addView(TextView(this@NotesActivity).apply {
                    text = f.nameWithoutExtension
                    setTextColor(Wp81Theme.accentColor(this@NotesActivity))
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 15.5f)
                    typeface = Wp81Theme.semiTypeface()
                })
                addView(TextView(this@NotesActivity).apply {
                    text = body.take(140)
                    setTextColor(Wp81Theme.fgColor(this@NotesActivity))
                    setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
                })
                setOnClickListener { openEditor(f) }
            })
        }
    }

    private fun openEditor(existing: File?) {
        val box = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            val p = Wp81Theme.dp(this@NotesActivity, 14)
            setPadding(p, p, p, p)
        }
        val titleEt = EditText(this).apply {
            hint = "Title"
            setText(existing?.nameWithoutExtension ?: "")
        }
        val bodyEt = EditText(this).apply {
            hint = "Write your note (use [ ] for checklist items)…"
            minLines = 6
            setText(existing?.let { runCatching { it.readText() }.getOrDefault("") } ?: "")
        }
        box.addView(titleEt)
        box.addView(bodyEt)

        val b = AlertDialog.Builder(this)
            .setTitle(if (existing == null) "New Note" else "Edit Note")
            .setView(box)
            .setPositiveButton("Save") { _, _ ->
                val name = titleEt.text.toString().trim().ifEmpty { "Note_${System.currentTimeMillis()}" }
                    .replace(Regex("[^a-zA-Z0-9 _-]"), "_")
                val target = File(notesDir, "$name.txt")
                if (existing != null && existing != target) existing.delete()
                target.writeText(bodyEt.text.toString())
                Wp81Sounds.tileTap(this)
                render()
            }
            .setNeutralButton("Share") { _, _ ->
                startActivity(Intent.createChooser(Intent(Intent.ACTION_SEND).setType("text/plain").putExtra(Intent.EXTRA_TEXT, bodyEt.text.toString()), "Share Note"))
            }
        if (existing != null) {
            b.setNegativeButton("Delete") { _, _ -> existing.delete(); render() }
        }
        b.show()
    }
}
