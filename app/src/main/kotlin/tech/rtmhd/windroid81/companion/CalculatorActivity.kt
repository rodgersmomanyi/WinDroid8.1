package tech.rtmhd.windroid81.companion

import android.app.Activity
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.ViewGroup
import android.widget.GridLayout
import android.widget.LinearLayout
import android.widget.TextView
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import kotlin.math.cos
import kotlin.math.ln
import kotlin.math.sin
import kotlin.math.sqrt

/** WP8.1 Calculator+ with Standard, Scientific, and Programmer (HEX/DEC/OCT/BIN) display modes. */
class CalculatorActivity : Activity() {
    private var expr = ""
    private var mode = 0 // 0=Standard, 1=Scientific, 2=Programmer
    private lateinit var display: TextView
    private lateinit var subDisplay: TextView
    private lateinit var tape: TextView
    private val history = ArrayDeque<String>()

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
            val p = Wp81Theme.dp(this@CalculatorActivity, 12)
            setPadding(p, Wp81Theme.dp(this@CalculatorActivity, 16), p, p)
        }

        val tabs = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        listOf("standard", "scientific", "programmer").forEachIndexed { i, label ->
            tabs.addView(TextView(this).apply {
                text = label
                setTextColor(if (i == mode) accent else Wp81Theme.subColor(this@CalculatorActivity))
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
                setPadding(0, 0, Wp81Theme.dp(this@CalculatorActivity, 16), Wp81Theme.dp(this@CalculatorActivity, 8))
                setOnClickListener {
                    mode = i
                    recreate()
                }
            })
        }
        root.addView(tabs)

        tape = TextView(this).apply {
            setTextColor(Wp81Theme.subColor(this@CalculatorActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            gravity = Gravity.END
            maxLines = 3
        }
        root.addView(tape, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Wp81Theme.dp(this, 56)))

        display = TextView(this).apply {
            text = "0"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 44f)
            typeface = Wp81Theme.lightTypeface()
            gravity = Gravity.END or Gravity.CENTER_VERTICAL
            maxLines = 1
        }
        root.addView(display, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Wp81Theme.dp(this, 76)))

        subDisplay = TextView(this).apply {
            setTextColor(accent)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
            gravity = Gravity.END
        }
        root.addView(subDisplay, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Wp81Theme.dp(this, 44)))

        val keys = if (mode == 1) {
            listOf("sin", "cos", "√", "ln", "C", "⌫", "(", ")", "7", "8", "9", "/", "4", "5", "6", "*", "1", "2", "3", "-", "0", ".", "=", "+")
        } else {
            listOf("C", "⌫", "(", ")", "7", "8", "9", "/", "4", "5", "6", "*", "1", "2", "3", "-", "0", ".", "=", "+")
        }

        val grid = GridLayout(this).apply { columnCount = 4 }
        val btnW = (resources.displayMetrics.widthPixels - Wp81Theme.dp(this, 24) - Wp81Theme.dp(this, 18)) / 4
        val btnH = Wp81Theme.dp(this, if (mode == 1) 64 else 76)
        for (k in keys) {
            val isEq = k == "="
            val isOp = k in setOf("/", "*", "-", "+", "C", "⌫", "sin", "cos", "√", "ln")
            val tv = TextView(this).apply {
                text = k
                setTextColor(if (isEq) Color.WHITE else fg)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 20f)
                typeface = Wp81Theme.lightTypeface()
                gravity = Gravity.CENTER
                background = ColorDrawable(when {
                    isEq -> accent
                    isOp -> Wp81Theme.surfaceColor(this@CalculatorActivity)
                    else -> Wp81Theme.darken(Wp81Theme.surfaceColor(this@CalculatorActivity), 0.72f)
                })
                setOnClickListener { onKey(k) }
            }
            grid.addView(tv, GridLayout.LayoutParams().apply {
                width = btnW; height = btnH
                setMargins(0, 0, Wp81Theme.dp(this@CalculatorActivity, 6), Wp81Theme.dp(this@CalculatorActivity, 6))
            })
        }
        root.addView(grid)
        Wp81Theme.applyInsets(root, 12, 10, 12, 10)
        setContentView(root)
    }

    private fun onKey(k: String) {
        Wp81Sounds.tileTap(this)
        when (k) {
            "C" -> expr = ""
            "⌫" -> if (expr.isNotEmpty()) expr = expr.dropLast(1)
            "sin" -> expr = sin(eval(expr)).toString()
            "cos" -> expr = cos(eval(expr)).toString()
            "√" -> expr = sqrt(eval(expr).coerceAtLeast(0.0)).toString()
            "ln" -> expr = ln(eval(expr).coerceAtLeast(1e-9)).toString()
            "=" -> {
                val r = eval(expr)
                val out = if (r % 1.0 == 0.0) r.toLong().toString() else String.format("%.6g", r)
                history.addFirst("$expr = $out")
                while (history.size > 3) history.removeLast()
                tape.text = history.joinToString("\n")
                expr = out
                updateProgrammer(r)
            }
            else -> expr += k
        }
        display.text = expr.ifEmpty { "0" }
        if (mode == 2) updateProgrammer(eval(expr))
    }

    private fun updateProgrammer(v: Double) {
        val n = v.toLong()
        if (mode == 2) {
            subDisplay.text = "HEX ${n.toString(16).uppercase()}  ·  OCT ${n.toString(8)}  ·  BIN ${n.toString(2)}"
        } else {
            subDisplay.text = ""
        }
    }

    // Minimal recursive-descent arithmetic parser (+ - * / parentheses).
    private class ExprParser(private val s: String) {
        private var pos = 0

        fun parse(): Double = parseExpr()

        private fun parseExpr(): Double {
            var x = parseTerm()
            while (pos < s.length) {
                when (s[pos]) {
                    '+' -> { pos++; x += parseTerm() }
                    '-' -> { pos++; x -= parseTerm() }
                    else -> return x
                }
            }
            return x
        }

        private fun parseTerm(): Double {
            var x = parseFactor()
            while (pos < s.length) {
                when (s[pos]) {
                    '*' -> { pos++; x *= parseFactor() }
                    '/' -> { pos++; val d = parseFactor(); x = if (d != 0.0) x / d else 0.0 }
                    else -> return x
                }
            }
            return x
        }

        private fun parseFactor(): Double {
            if (pos < s.length && s[pos] == '-') { pos++; return -parseFactor() }
            if (pos < s.length && s[pos] == '(') {
                pos++
                val x = parseExpr()
                if (pos < s.length && s[pos] == ')') pos++
                return x
            }
            val start = pos
            while (pos < s.length && (s[pos].isDigit() || s[pos] == '.')) pos++
            return s.substring(start, pos).toDoubleOrNull() ?: 0.0
        }
    }

    private fun eval(input: String): Double {
        val s = input.replace(" ", "")
        if (s.isEmpty()) return 0.0
        return runCatching { ExprParser(s).parse() }.getOrDefault(0.0)
    }
}
