package tech.rtmhd.windroid81.metro

import android.animation.ValueAnimator
import android.content.Context
import android.graphics.Color
import android.graphics.drawable.GradientDrawable
import android.text.TextUtils
import android.util.TypedValue
import android.view.Gravity
import android.view.MotionEvent
import android.view.View
import android.view.animation.DecelerateInterpolator
import android.widget.FrameLayout
import android.widget.LinearLayout
import android.widget.TextView

/**
 * Authentic Windows Phone 8.1 Metro Live Tile with Small (1x1), Medium (2x2), and Wide (4x2)
 * layouts, press-tilt feedback, optional badge count, and periodic live flip animation.
 */
class LiveTileView(
    context: Context,
    val tileTitle: String,
    val glyph: String,
    var tileColor: Int,
    var spanCols: Int,
    var spanRows: Int,
    var badgeCount: Int = 0,
    var backTitle: String = "",
    var backBody: String = "",
    val onTap: () -> Unit,
) : FrameLayout(context) {

    private val front = FrameLayout(context)
    private val back = LinearLayout(context)
    private val badgeView = TextView(context)
    private val backTitleView = TextView(context)
    private val backBodyView = TextView(context)
    private var showingBack = false
    private var flipRunnable: Runnable? = null

    init {
        isClickable = true
        isFocusable = true
        cameraDistance = context.resources.displayMetrics.density * 2400f
        updateTileBackground()

        // Front face
        val glyphView = TextView(context).apply {
            text = glyph
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, if (spanCols == 1) 24f else if (spanCols >= 4) 40f else 34f)
            gravity = Gravity.CENTER
            includeFontPadding = false
        }
        front.addView(glyphView, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.CENTER).apply {
            if (spanCols >= 2) bottomMargin = Wp81Theme.dp(context, 10)
        })

        if (spanCols >= 2) {
            val label = TextView(context).apply {
                text = tileTitle
                setTextColor(Color.WHITE)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
                typeface = Wp81Theme.semiTypeface()
                maxLines = 1
                ellipsize = TextUtils.TruncateAt.END
            }
            front.addView(label, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT, Gravity.BOTTOM or Gravity.START).apply {
                val p = Wp81Theme.dp(context, 9)
                setMargins(p, 0, p, Wp81Theme.dp(context, 6))
            })
        }

        badgeView.apply {
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f)
            typeface = Wp81Theme.lightTypeface()
            gravity = Gravity.END
            visibility = if (badgeCount > 0) View.VISIBLE else View.GONE
            text = if (badgeCount > 99) "99+" else badgeCount.toString()
        }
        front.addView(badgeView, LayoutParams(LayoutParams.WRAP_CONTENT, LayoutParams.WRAP_CONTENT, Gravity.TOP or Gravity.END).apply {
            setMargins(0, Wp81Theme.dp(context, 6), Wp81Theme.dp(context, 9), 0)
        })
        addView(front, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))

        // Back face (for Live Tile flip)
        back.orientation = LinearLayout.VERTICAL
        back.gravity = Gravity.TOP or Gravity.START
        val bp = Wp81Theme.dp(context, 9)
        back.setPadding(bp, bp, bp, bp)
        back.visibility = View.GONE
        backTitleView.apply {
            text = backTitle
            setTextColor(0xE6FFFFFF.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            typeface = Wp81Theme.semiTypeface()
            maxLines = 1
            ellipsize = TextUtils.TruncateAt.END
        }
        backBodyView.apply {
            text = backBody
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, if (spanCols >= 4) 15f else 13f)
            typeface = Wp81Theme.lightTypeface()
            maxLines = if (spanRows >= 2) 3 else 2
            ellipsize = TextUtils.TruncateAt.END
        }
        back.addView(backTitleView)
        back.addView(backBodyView, LinearLayout.LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(context, 3)
        })
        addView(back, LayoutParams(LayoutParams.MATCH_PARENT, LayoutParams.MATCH_PARENT))

        setOnClickListener {
            Wp81Sounds.tileTap(context)
            onTap()
        }
    }

    fun updateTileBackground() {
        background = GradientDrawable().apply {
            shape = GradientDrawable.RECTANGLE
            setColor(tileColor)
        }
    }

    fun updateLiveContent(title: String, body: String, badge: Int = badgeCount) {
        backTitle = title
        backBody = body
        backTitleView.text = title
        backBodyView.text = body
        badgeCount = badge
        if (badge > 0) {
            badgeView.text = if (badge > 99) "99+" else badge.toString()
            badgeView.visibility = View.VISIBLE
        } else {
            badgeView.visibility = View.GONE
        }
    }

    fun scheduleFlip(delayMs: Long) {
        cancelFlip()
        if (spanCols < 2 || backBody.isBlank()) return
        val r = object : Runnable {
            override fun run() {
                flip()
                postDelayed(this, 6500L + (delayMs % 3500L))
            }
        }
        flipRunnable = r
        postDelayed(r, delayMs)
    }

    fun cancelFlip() {
        flipRunnable?.let { removeCallbacks(it) }
        flipRunnable = null
    }

    override fun onDetachedFromWindow() {
        super.onDetachedFromWindow()
        cancelFlip()
    }

    private fun flip() {
        if (!isAttachedToWindow || backBody.isBlank()) return
        val toBack = !showingBack
        animate().rotationX(90f).setDuration(190L).setInterpolator(DecelerateInterpolator()).withEndAction {
            showingBack = toBack
            front.visibility = if (toBack) View.GONE else View.VISIBLE
            back.visibility = if (toBack) View.VISIBLE else View.GONE
            rotationX = -90f
            animate().rotationX(0f).setDuration(220L).setInterpolator(DecelerateInterpolator()).start()
        }.start()
    }

    override fun onTouchEvent(event: MotionEvent): Boolean {
        when (event.actionMasked) {
            MotionEvent.ACTION_DOWN -> {
                val nx = (event.x / width.coerceAtLeast(1)) - 0.5f
                val ny = (event.y / height.coerceAtLeast(1)) - 0.5f
                animate().scaleX(0.955f).scaleY(0.955f).rotationY(nx * 10f).rotationX(-ny * 10f).setDuration(90L).start()
            }
            MotionEvent.ACTION_UP, MotionEvent.ACTION_CANCEL -> {
                ValueAnimator.ofFloat(0f, 1f).setDuration(120L).start()
                animate().scaleX(1f).scaleY(1f).rotationX(0f).rotationY(0f).setDuration(140L).start()
            }
        }
        return super.onTouchEvent(event)
    }
}
