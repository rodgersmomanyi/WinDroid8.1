package tech.rtmhd.windroid81.tools

import android.app.Activity
import android.app.ActivityManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.os.StatFs
import android.system.Os
import android.system.OsConstants
import android.util.TypedValue
import android.view.ViewGroup
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File

/**
 * Clean-room Device Info, OS Page-Size Check, Process Stats, and Async Task Monitor
 * (inspired by ImMobile's Device Info Viewer & Processes / Async Task Manager).
 */
class SystemMonitorActivity : Activity() {
    private var tab = 0
    private lateinit var content: LinearLayout
    private val tabs = mutableListOf<TextView>()

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        val bg = Wp81Theme.bgColor(this)
        val fg = Wp81Theme.fgColor(this)
        window.statusBarColor = bg
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(bg)
            val p = Wp81Theme.dp(this@SystemMonitorActivity, 14)
            setPadding(p, Wp81Theme.dp(this@SystemMonitorActivity, 18), p, p)
        }
        root.addView(TextView(this).apply {
            text = "system monitor"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        })

        val pivot = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        listOf("device info", "processes & tasks").forEachIndexed { i, label ->
            val tv = TextView(this).apply {
                text = label
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
                typeface = Wp81Theme.lightTypeface()
                setPadding(0, Wp81Theme.dp(this@SystemMonitorActivity, 10), Wp81Theme.dp(this@SystemMonitorActivity, 20), Wp81Theme.dp(this@SystemMonitorActivity, 10))
                setOnClickListener { Wp81Sounds.tileTap(this@SystemMonitorActivity); tab = i; render() }
            }
            tabs += tv
            pivot.addView(tv)
        }
        root.addView(pivot)

        content = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(content) }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
    }

    override fun onResume() {
        super.onResume()
        render()
    }

    private fun render() {
        val accent = Wp81Theme.accentColor(this)
        tabs.forEachIndexed { i, tv -> tv.setTextColor(if (i == tab) accent else Wp81Theme.subColor(this)) }
        content.removeAllViews()
        if (tab == 0) renderDeviceInfo(accent) else renderTasks(accent)
    }

    private fun row(k: String, v: String, color: Int) {
        content.addView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = ColorDrawable(Wp81Theme.surfaceColor(this@SystemMonitorActivity))
            val p = Wp81Theme.dp(this@SystemMonitorActivity, 10)
            setPadding(p, p, p, p)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = Wp81Theme.dp(this@SystemMonitorActivity, 5)
            }
            addView(TextView(this@SystemMonitorActivity).apply {
                text = k; setTextColor(color); setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            })
            addView(TextView(this@SystemMonitorActivity).apply {
                text = v; setTextColor(Wp81Theme.fgColor(this@SystemMonitorActivity)); setTextSize(TypedValue.COMPLEX_UNIT_SP, 14f); typeface = Typeface.MONOSPACE
            })
        })
    }

    private fun renderDeviceInfo(accent: Int) {
        val pageSz = runCatching { Os.sysconf(OsConstants._SC_PAGESIZE) }.getOrDefault(-1L)
        val pageStatus = if (pageSz == 4096L) "4096 bytes (PASS — compatible with NT kernel)" else "$pageSz bytes (WARNING — 4 KB required)"
        row("OS Memory Page Size", pageStatus, if (pageSz == 4096L) 0xFF008A00.toInt() else 0xFFA20025.toInt())
        row("Device", "${Build.MANUFACTURER} ${Build.MODEL} (Android ${Build.VERSION.RELEASE} / API ${Build.VERSION.SDK_INT})", accent)
        row("ABIs", Build.SUPPORTED_ABIS.joinToString(", "), accent)
        row("CPU Cores", Runtime.getRuntime().availableProcessors().toString(), accent)

        val am = getSystemService(ActivityManager::class.java)
        val mi = ActivityManager.MemoryInfo()
        am?.getMemoryInfo(mi)
        row("RAM", "${mi.availMem / (1024 * 1024)} MB free / ${mi.totalMem / (1024 * 1024)} MB total", accent)

        val stat = StatFs(Environment.getDataDirectory().path)
        val freeGb = stat.availableBytes / (1024.0 * 1024 * 1024)
        val totGb = stat.totalBytes / (1024.0 * 1024 * 1024)
        row("Internal Storage", String.format("%.2f GB free / %.2f GB total", freeGb, totGb), accent)

        val dm = resources.displayMetrics
        val maxHz = display?.supportedModes?.maxOfOrNull { it.refreshRate.toInt() } ?: 60
        row("Display", "${dm.widthPixels} × ${dm.heightPixels} @ max ${maxHz} Hz", accent)

        val wp81Ready = File(filesDir, "windows_wp81/Windows/System32/ntdll.dll").isFile ||
            File(filesDir, "windows/Windows/System32/ntdll.dll").isFile
        row("Windows MainOS", if (wp81Ready) "Detected" else "Not unpacked yet", accent)
    }

    private fun renderTasks(accent: Int) {
        val rt = Runtime.getRuntime()
        row("JVM Heap", "${(rt.totalMemory() - rt.freeMemory()) / (1024 * 1024)} MB used / ${rt.maxMemory() / (1024 * 1024)} MB max", accent)
        row("Active Threads", "${Thread.activeCount()} threads", accent)

        val tasks = TaskMonitor.snapshot()
        if (tasks.isEmpty()) {
            row("Async Task Queue", "Idle — no background tasks recorded yet", Wp81Theme.subColor(this))
        } else {
            tasks.forEach { t ->
                row("#${t.id} ${t.label}", "${t.status}", if (t.doneMs == 0L) 0xFF1BA1E2.toInt() else 0xFF008A00.toInt())
            }
        }
    }
}
