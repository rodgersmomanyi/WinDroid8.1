package tech.rtmhd.windroid81.tools

import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.MotionEvent
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView
import tech.rtmhd.windroid81.metro.Wp81Theme

/**
 * Translucent virtual multi-touch Trackpad overlay for desktop-like control inside MainActivity.
 */
class TrackpadOverlay(
    context: Context,
    private val onMove: (x: Float, y: Float) -> Unit,
    private val onClick: (right: Boolean) -> Unit,
) : FrameLayout(context) {

    private var cursorX = 360f
    private var cursorY = 640f
    private var lastX = 0f
    private var lastY = 0f
    private var downTime = 0L

    init {
        isClickable = false
        val padW = Wp81Theme.dp(context, 210)
        val padH = Wp81Theme.dp(context, 150)

        val panel = LinearLayout(context).apply {
            orientation = LinearLayout.VERTICAL
            background = GradientDrawable().apply {
                setColor(0x8811151E.toInt())
                setStroke(Wp81Theme.dp(context, 1.5f), 0x88FFFFFF.toInt())
                cornerRadius = Wp81Theme.dp(context, 10).toFloat()
            }
        }

        val surface = TextView(context).apply {
            text = "TRACKPAD"
            setTextColor(0x66FFFFFF)
            textSize = 11f
            gravity = Gravity.CENTER
            setOnTouchListener { _, ev ->
                when (ev.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        lastX = ev.x
                        lastY = ev.y
                        downTime = ev.eventTime
                        true
                    }
                    MotionEvent.ACTION_MOVE -> {
                        val dx = ev.x - lastX
                        val dy = ev.y - lastY
                        lastX = ev.x
                        lastY = ev.y
                        cursorX = (cursorX + dx * 1.4f).coerceIn(0f, 720f)
                        cursorY = (cursorY + dy * 1.4f).coerceIn(0f, 1280f)
                        onMove(cursorX, cursorY)
                        true
                    }
                    MotionEvent.ACTION_UP -> {
                        if (ev.eventTime - downTime < 170L) onClick(false)
                        true
                    }
                    else -> false
                }
            }
        }
        panel.addView(surface, LinearLayout.LayoutParams(LayoutParams.MATCH_PARENT, 0, 1f))

        val buttons = LinearLayout(context).apply { orientation = LinearLayout.HORIZONTAL }
        fun btn(label: String, right: Boolean) = TextView(context).apply {
            text = label
            setTextColor(Color.WHITE)
            textSize = 11f
            gravity = Gravity.CENTER
            setBackgroundColor(if (right) 0x55333A4A else 0x550050EF)
            layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(context, 34), 1f)
            setOnClickListener { onClick(right) }
        }
        buttons.addView(btn("L-CLICK", false))
        buttons.addView(btn("R-CLICK", true))
        panel.addView(buttons)

        addView(panel, LayoutParams(padW, padH, Gravity.BOTTOM or Gravity.END).apply {
            setMargins(0, 0, Wp81Theme.dp(context, 14), Wp81Theme.dp(context, 56))
        })
    }
}
