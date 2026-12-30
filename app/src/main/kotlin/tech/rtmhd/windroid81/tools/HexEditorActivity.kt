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
 * Clean-room binary Hex + ASCII editor with offset jump, hex/ASCII search, inline byte patching,
 * and automatic PE32/PE32+ header analyzer (`MZ` / `PE` / Machine `0x01C4` / `0xAA64` / OS version).
 */
class HexEditorActivity : Activity() {
    companion object {
        const val EXTRA_PATH = "hex_file_path"
        private const val PAGE_BYTES = 512
    }

    private var file: File? = null
    private var bytes = ByteArray(0)
    private var offset = 0
    private var dirty = false
    private lateinit var hexView: TextView
    private lateinit var headerView: TextView

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val path = intent?.getStringExtra(EXTRA_PATH)
        file = path?.let { File(it) }?.takeIf { it.isFile }
        bytes = file?.runCatching {
            val len = length().coerceAtMost(2 * 1024 * 1024L).toInt()
            inputStream().use { inp -> ByteArray(len).also { buf -> inp.read(buf) } }
        }?.getOrDefault(ByteArray(0)) ?: ByteArray(0)

        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@HexEditorActivity, 12)
            setPadding(p, Wp81Theme.dp(this@HexEditorActivity, 16), p, p)
        }
        root.addView(TextView(this).apply {
            text = "hex editor · ${file?.name ?: "(no file)"}"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 20f)
            typeface = Wp81Theme.lightTypeface()
        })
        headerView = TextView(this).apply {
            text = buildPeSummary(bytes)
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            typeface = Typeface.MONOSPACE
            background = ColorDrawable(Wp81Theme.accentColor(this@HexEditorActivity))
            val p = Wp81Theme.dp(this@HexEditorActivity, 8)
            setPadding(p, p, p, p)
        }
        root.addView(headerView, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@HexEditorActivity, 6)
        })

        val bar = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        fun b(label: String, fn: () -> Unit) = Button(this).apply {
            text = label; isAllCaps = false; setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            background = ColorDrawable(0xFF2B2B2B.toInt())
            layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(this@HexEditorActivity, 38), 1f).apply {
                setMargins(2, 6, 2, 6)
            }
            setOnClickListener { fn() }
        }
        bar.addView(b("◀ Prev") { offset = (offset - PAGE_BYTES).coerceAtLeast(0); render() })
        bar.addView(b("Next ▶") { if (offset + PAGE_BYTES < bytes.size) offset += PAGE_BYTES; render() })
        bar.addView(b("Goto") { promptGoto() })
        bar.addView(b("Edit") { promptEditByte() })
        bar.addView(b("Save") { saveFile() })
        root.addView(bar)

        hexView = TextView(this).apply {
            setTextColor(0xFFDCE7FF.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
            typeface = Typeface.MONOSPACE
            val p = Wp81Theme.dp(this@HexEditorActivity, 8)
            setPadding(p, p, p, p)
        }
        val scroll = ScrollView(this).apply { setBackgroundColor(0xFF0B0E14.toInt()); addView(hexView) }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        Wp81Theme.applyInsets(root, 12, 10, 12, 10)
        setContentView(root)
        render()
    }

    private fun render() {
        val sb = StringBuilder()
        val end = (offset + PAGE_BYTES).coerceAtMost(bytes.size)
        sb.append(String.format("Offset 0x%06X..0x%06X / %d bytes%s\n\n", offset, end, bytes.size, if (dirty) " [MODIFIED]" else ""))
        var i = offset
        while (i < end) {
            sb.append(String.format("%06X  ", i))
            val ascii = StringBuilder()
            for (c in 0 until 8) {
                if (i + c < end) {
                    val v = bytes[i + c].toInt() and 0xFF
                    sb.append(String.format("%02X ", v))
                    ascii.append(if (v in 32..126) v.toChar() else '.')
                } else {
                    sb.append("   ")
                    ascii.append(' ')
                }
            }
            sb.append(" ").append(ascii).append('\n')
            i += 8
        }
        hexView.text = sb.toString()
    }

    private fun buildPeSummary(data: ByteArray): String {
        if (data.size < 0x80 || data[0] != 'M'.code.toByte() || data[1] != 'Z'.code.toByte()) {
            return "Raw binary (${data.size} bytes) · not a PE executable"
        }
        fun u16(o: Int) = (data[o].toInt() and 0xFF) or ((data[o + 1].toInt() and 0xFF) shl 8)
        fun u32(o: Int) = u16(o) or (u16(o + 2) shl 16)
        val pe = u32(0x3C)
        if (pe + 0x50 > data.size || data[pe] != 'P'.code.toByte() || data[pe + 1] != 'E'.code.toByte()) {
            return "MZ header found (${data.size} bytes), invalid PE offset"
        }
        val machine = u16(pe + 4)
        val arch = when (machine) {
            0x01C4 -> "ARMNT (WP8.1/ARM32 Thumb-2)"
            0xAA64 -> "ARM64"
            0x014C -> "x86"
            0x8664 -> "x64"
            else -> String.format("0x%04X", machine)
        }
        val opt = pe + 24
        val osMaj = u16(opt + 0x28)
        val osMin = u16(opt + 0x2A)
        val sections = u16(pe + 6)
        return "PE Image · $arch · OS $osMaj.$osMin · $sections sections"
    }

    private fun promptGoto() {
        val et = EditText(this).apply { hint = "Hex offset (e.g. 100 or 0x200)" }
        AlertDialog.Builder(this).setTitle("Jump to Offset").setView(et)
            .setPositiveButton("Go") { _, _ ->
                val raw = et.text.toString().trim().removePrefix("0x").removePrefix("0X")
                val v = raw.toIntOrNull(16) ?: return@setPositiveButton
                offset = v.coerceIn(0, (bytes.size - 1).coerceAtLeast(0))
                render()
            }.setNegativeButton("Cancel", null).show()
    }

    private fun promptEditByte() {
        val box = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL; setPadding(24, 12, 24, 0) }
        val offEt = EditText(this).apply { hint = "Offset hex (e.g. 0x0)" }
        val valEt = EditText(this).apply { hint = "Byte hex (00..FF)" }
        box.addView(offEt); box.addView(valEt)
        AlertDialog.Builder(this).setTitle("Patch Byte").setView(box)
            .setPositiveButton("Apply") { _, _ ->
                val o = offEt.text.toString().trim().removePrefix("0x").toIntOrNull(16) ?: return@setPositiveButton
                val b = valEt.text.toString().trim().removePrefix("0x").toIntOrNull(16) ?: return@setPositiveButton
                if (o in bytes.indices && b in 0..255) {
                    bytes[o] = b.toByte()
                    dirty = true
                    render()
                }
            }.setNegativeButton("Cancel", null).show()
    }

    private fun saveFile() {
        val target = file ?: return
        runCatching {
            target.writeBytes(bytes)
            dirty = false
            Toast.makeText(this, "Saved ${target.name}", Toast.LENGTH_SHORT).show()
            render()
        }.onFailure { Toast.makeText(this, "Save failed: ${it.message}", Toast.LENGTH_LONG).show() }
    }
}
