package tech.rtmhd.windroid81.metro

import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.view.Gravity
import android.view.KeyEvent
import android.view.MotionEvent
import android.view.View
import android.widget.FrameLayout
import android.widget.TextView

/**
 * Toggleable translucent Windows Phone 8.1 virtual gamepad overlay (8-way D-pad + A/B/X/Y + L/R + Start/Select).
 * Used inside GameHostActivity and optionally overlaid on run.w10m.app.MainActivity.
 */
class GamepadOverlay(
    context: Context,
    private val onKey: (keyCode: Int, down: Boolean) -> Unit,
) : FrameLayout(context) {

    init {
        isClickable = false
        isFocusable = false
        buildControls()
    }

    private fun padButton(label: String, keyCode: Int, sizeDp: Int, fillColor: Int = 0x55222222): TextView {
        val sz = Wp81Theme.dp(context, sizeDp)
        return TextView(context).apply {
            text = label
            setTextColor(0xEEFFFFFF.toInt())
            textSize = if (label.length > 2) 10f else 14f
            gravity = Gravity.CENTER
            typeface = Wp81Theme.semiTypeface()
            background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(fillColor)
                setStroke(Wp81Theme.dp(context, 1.5f), 0x88FFFFFF.toInt())
            }
            layoutParams = LayoutParams(sz, sz)
            setOnTouchListener { v, ev ->
                when (ev.actionMasked) {
                    MotionEvent.ACTION_DOWN -> {
                        v.alpha = 1f
                        onKey(keyCode, true)
                        true
                    }
                    MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                        v.alpha = 0.78f
                        onKey(keyCode, false)
                        true
                    }
                    else -> false
                }
            }
            alpha = 0.78f
        }
    }

    private fun buildControls() {
        val pad = Wp81Theme.dp(context, 14)

        // L / R shoulder buttons near top corners
        val lBtn = padButton("L", KeyEvent.KEYCODE_BUTTON_L1, 44).apply {
            (layoutParams as LayoutParams).apply {
                gravity = Gravity.TOP or Gravity.START
                setMargins(pad, Wp81Theme.dp(context, 56), 0, 0)
            }
        }
        val rBtn = padButton("R", KeyEvent.KEYCODE_BUTTON_R1, 44).apply {
            (layoutParams as LayoutParams).apply {
                gravity = Gravity.TOP or Gravity.END
                setMargins(0, Wp81Theme.dp(context, 56), pad, 0)
            }
        }
        addView(lBtn)
        addView(rBtn)

        // Left D-Pad cluster
        val dpadSize = Wp81Theme.dp(context, 148)
        val dpad = FrameLayout(context).apply {
            layoutParams = LayoutParams(dpadSize, dpadSize, Gravity.BOTTOM or Gravity.START).apply {
                setMargins(pad, 0, 0, Wp81Theme.dp(context, 56))
            }
        }
        dpad.addView(padButton("▲", KeyEvent.KEYCODE_DPAD_UP, 48).apply {
            (layoutParams as LayoutParams).gravity = Gravity.TOP or Gravity.CENTER_HORIZONTAL
        })
        dpad.addView(padButton("▼", KeyEvent.KEYCODE_DPAD_DOWN, 48).apply {
            (layoutParams as LayoutParams).gravity = Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
        })
        dpad.addView(padButton("◄", KeyEvent.KEYCODE_DPAD_LEFT, 48).apply {
            (layoutParams as LayoutParams).gravity = Gravity.START or Gravity.CENTER_VERTICAL
        })
        dpad.addView(padButton("►", KeyEvent.KEYCODE_DPAD_RIGHT, 48).apply {
            (layoutParams as LayoutParams).gravity = Gravity.END or Gravity.CENTER_VERTICAL
        })
        addView(dpad)

        // Right ABXY cluster with classic Xbox colors
        val abxy = FrameLayout(context).apply {
            layoutParams = LayoutParams(dpadSize, dpadSize, Gravity.BOTTOM or Gravity.END).apply {
                setMargins(0, 0, pad, Wp81Theme.dp(context, 56))
            }
        }
        abxy.addView(padButton("Y", KeyEvent.KEYCODE_BUTTON_Y, 46, 0x66F0A30A.toInt()).apply {
            (layoutParams as LayoutParams).gravity = Gravity.TOP or Gravity.CENTER_HORIZONTAL
        })
        abxy.addView(padButton("A", KeyEvent.KEYCODE_BUTTON_A, 46, 0x66008A00.toInt()).apply {
            (layoutParams as LayoutParams).gravity = Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL
        })
        abxy.addView(padButton("X", KeyEvent.KEYCODE_BUTTON_X, 46, 0x661BA1E2.toInt()).apply {
            (layoutParams as LayoutParams).gravity = Gravity.START or Gravity.CENTER_VERTICAL
        })
        abxy.addView(padButton("B", KeyEvent.KEYCODE_BUTTON_B, 46, 0x66E51400.toInt()).apply {
            (layoutParams as LayoutParams).gravity = Gravity.END or Gravity.CENTER_VERTICAL
        })
        addView(abxy)

        // Center Start / Select pills
        val center = FrameLayout(context).apply {
            layoutParams = LayoutParams(Wp81Theme.dp(context, 130), Wp81Theme.dp(context, 34), Gravity.BOTTOM or Gravity.CENTER_HORIZONTAL).apply {
                bottomMargin = Wp81Theme.dp(context, 62)
            }
        }
        center.addView(pillButton("SEL", KeyEvent.KEYCODE_BUTTON_SELECT).apply {
            (layoutParams as LayoutParams).gravity = Gravity.START or Gravity.CENTER_VERTICAL
        })
        center.addView(pillButton("STR", KeyEvent.KEYCODE_BUTTON_START).apply {
            (layoutParams as LayoutParams).gravity = Gravity.END or Gravity.CENTER_VERTICAL
        })
        addView(center)
    }

    private fun pillButton(label: String, keyCode: Int): View = TextView(context).apply {
        text = label
        setTextColor(Color.WHITE)
        textSize = 10f
        typeface = Wp81Theme.semiTypeface()
        gravity = Gravity.CENTER
        val w = Wp81Theme.dp(context, 56)
        val h = Wp81Theme.dp(context, 28)
        layoutParams = LayoutParams(w, h)
        background = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            cornerRadius = h / 2f
            setColor(0x55222222)
            setStroke(Wp81Theme.dp(context, 1f), 0x88FFFFFF.toInt())
        }
        setOnTouchListener { v, ev ->
            when (ev.actionMasked) {
                MotionEvent.ACTION_DOWN -> {
                    v.alpha = 1f
                    onKey(keyCode, true)
                    true
                }
                MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                    v.alpha = 0.8f
                    onKey(keyCode, false)
                    true
                }
                else -> false
            }
        }
        alpha = 0.8f
    }
}
