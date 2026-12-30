package tech.rtmhd.windroid81.metro

import android.content.Context
import android.content.SharedPreferences
import android.graphics.Color
import android.graphics.Typeface
import android.util.TypedValue
import android.view.View
import android.view.WindowInsets

/**
 * Authentic Windows Phone 8.1 Metro theme manager with all 20 classic accent colors,
 * Dark/Light background modes, Start tile opacity, and wallpaper preference.
 */
object Wp81Theme {
    private const val PREFS = "windroid81_prefs"
    private const val KEY_ACCENT = "accent_index"
    private const val KEY_LIGHT = "light_mode"
    private const val KEY_SOUNDS = "sounds_enabled"
    private const val KEY_GAMEPAD = "gamepad_enabled"
    private const val KEY_LITE_MODE = "browser_lite_mode"
    private const val KEY_LITE_NO_IMAGES = "browser_lite_no_images"
    private const val KEY_START_WALLPAPER = "start_wallpaper"
    private const val KEY_BING_WALLPAPER = "bing_wallpaper_enabled"
    private const val KEY_TRACKPAD = "trackpad_enabled"

    data class Accent(val name: String, val color: Int)

    val ACCENTS: List<Accent> = listOf(
        Accent("Cobalt", 0xFF0050EF.toInt()),
        Accent("Cyan", 0xFF1BA1E2.toInt()),
        Accent("Teal", 0xFF00ABA9.toInt()),
        Accent("Emerald", 0xFF008A00.toInt()),
        Accent("Lime", 0xFFA4C400.toInt()),
        Accent("Green", 0xFF60A917.toInt()),
        Accent("Indigo", 0xFF6A00FF.toInt()),
        Accent("Violet", 0xFFAA00FF.toInt()),
        Accent("Pink", 0xFFF472D0.toInt()),
        Accent("Magenta", 0xFFD80073.toInt()),
        Accent("Crimson", 0xFFA20025.toInt()),
        Accent("Red", 0xFFE51400.toInt()),
        Accent("Orange", 0xFFFA6800.toInt()),
        Accent("Amber", 0xFFF0A30A.toInt()),
        Accent("Yellow", 0xFFE3C800.toInt()),
        Accent("Brown", 0xFF825A2C.toInt()),
        Accent("Olive", 0xFF6D8764.toInt()),
        Accent("Steel", 0xFF647687.toInt()),
        Accent("Mauve", 0xFF76608A.toInt()),
        Accent("Sienna", 0xFFA0522D.toInt()),
    )

    fun prefs(context: Context): SharedPreferences =
        context.applicationContext.getSharedPreferences(PREFS, Context.MODE_PRIVATE)

    fun accentIndex(context: Context): Int =
        prefs(context).getInt(KEY_ACCENT, 0).coerceIn(0, ACCENTS.lastIndex)

    fun setAccentIndex(context: Context, index: Int) {
        prefs(context).edit().putInt(KEY_ACCENT, index.coerceIn(0, ACCENTS.lastIndex)).apply()
    }

    fun accentColor(context: Context): Int = ACCENTS[accentIndex(context)].color

    fun isLight(context: Context): Boolean = prefs(context).getBoolean(KEY_LIGHT, false)

    fun setLight(context: Context, light: Boolean) {
        prefs(context).edit().putBoolean(KEY_LIGHT, light).apply()
    }

    fun soundsEnabled(context: Context): Boolean = prefs(context).getBoolean(KEY_SOUNDS, true)

    fun setSoundsEnabled(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_SOUNDS, enabled).apply()
    }

    fun gamepadEnabled(context: Context): Boolean = prefs(context).getBoolean(KEY_GAMEPAD, false)

    fun setGamepadEnabled(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_GAMEPAD, enabled).apply()
    }

    fun browserLiteMode(context: Context): Boolean = prefs(context).getBoolean(KEY_LITE_MODE, true)

    fun setBrowserLiteMode(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_LITE_MODE, enabled).apply()
    }

    fun browserNoImages(context: Context): Boolean = prefs(context).getBoolean(KEY_LITE_NO_IMAGES, false)

    fun setBrowserNoImages(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_LITE_NO_IMAGES, enabled).apply()
    }

    fun startWallpaper(context: Context): Int = prefs(context).getInt(KEY_START_WALLPAPER, 0)

    fun setStartWallpaper(context: Context, idx: Int) {
        prefs(context).edit().putInt(KEY_START_WALLPAPER, idx).apply()
    }

    fun bingWallpaperEnabled(context: Context): Boolean = prefs(context).getBoolean(KEY_BING_WALLPAPER, false)

    fun setBingWallpaperEnabled(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_BING_WALLPAPER, enabled).apply()
    }

    fun trackpadEnabled(context: Context): Boolean = prefs(context).getBoolean(KEY_TRACKPAD, false)

    fun setTrackpadEnabled(context: Context, enabled: Boolean) {
        prefs(context).edit().putBoolean(KEY_TRACKPAD, enabled).apply()
    }

    fun bgColor(context: Context): Int = if (isLight(context)) Color.WHITE else Color.BLACK
    fun fgColor(context: Context): Int = if (isLight(context)) 0xFF111111.toInt() else Color.WHITE
    fun subColor(context: Context): Int = if (isLight(context)) 0xFF555555.toInt() else 0xFFB0B0B0.toInt()
    fun surfaceColor(context: Context): Int = if (isLight(context)) 0xFFECECEC.toInt() else 0xFF1A1A1A.toInt()
    fun dividerColor(context: Context): Int = if (isLight(context)) 0x22000000 else 0x33FFFFFF

    fun dp(context: Context, v: Number): Int =
        TypedValue.applyDimension(
            TypedValue.COMPLEX_UNIT_DIP,
            v.toFloat(),
            context.resources.displayMetrics,
        ).toInt()

    fun lightTypeface(): Typeface = Typeface.create("sans-serif-light", Typeface.NORMAL)
    fun thinTypeface(): Typeface = Typeface.create("sans-serif-thin", Typeface.NORMAL)
    fun semiTypeface(): Typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)

    fun darken(color: Int, factor: Float = 0.78f): Int {
        val r = (Color.red(color) * factor).toInt().coerceIn(0, 255)
        val g = (Color.green(color) * factor).toInt().coerceIn(0, 255)
        val b = (Color.blue(color) * factor).toInt().coerceIn(0, 255)
        return Color.argb(Color.alpha(color), r, g, b)
    }

    fun lighten(color: Int, factor: Float = 0.18f): Int {
        val r = (Color.red(color) + (255 - Color.red(color)) * factor).toInt().coerceIn(0, 255)
        val g = (Color.green(color) + (255 - Color.green(color)) * factor).toInt().coerceIn(0, 255)
        val b = (Color.blue(color) + (255 - Color.blue(color)) * factor).toInt().coerceIn(0, 255)
        return Color.argb(Color.alpha(color), r, g, b)
    }

    /** Applies Android 15–17 edge-to-edge system bar, cutout, and IME insets as padding to a root view. */
    fun applyInsets(view: View, extraLeftDp: Int = 0, extraTopDp: Int = 0, extraRightDp: Int = 0, extraBottomDp: Int = 0) {
        val ctx = view.context
        val exL = dp(ctx, extraLeftDp)
        val exT = dp(ctx, extraTopDp)
        val exR = dp(ctx, extraRightDp)
        val exB = dp(ctx, extraBottomDp)
        view.setOnApplyWindowInsetsListener { v, insets ->
            val bars = insets.getInsets(
                WindowInsets.Type.systemBars() or WindowInsets.Type.displayCutout() or WindowInsets.Type.ime(),
            )
            v.setPadding(bars.left + exL, bars.top + exT, bars.right + exR, bars.bottom + exB)
            insets
        }
        view.requestApplyInsets()
    }
}
