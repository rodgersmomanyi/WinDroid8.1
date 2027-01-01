package tech.rtmhd.windroid81.metro

import android.app.Activity
import android.content.ClipData
import android.content.ClipboardManager
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.net.Uri
import android.os.Bundle
import android.util.TypedValue
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.widget.Button
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONObject
import run.w10m.app.MainActivity
import java.io.BufferedReader
import java.io.BufferedWriter
import java.io.File
import java.io.FileWriter
import java.io.InputStreamReader
import java.util.concurrent.Executors
import java.util.concurrent.atomic.AtomicBoolean

/**
 * Windows Phone 8.1 ARM32 NT 6.3 Kernel Bring-Up Console.
 *
 * Lets the user:
 *  - Run the Phase 1 Thumb-2 ARMNT self-test (`libpocketnt.so --wp81-selftest`) right on device.
 *  - Import a Lumia WP8.1 `.ffu` file via SAF -> inspect & extract `MainOS` with `libwp81ffu.so`.
 *  - Launch `--wp81-boot`, `--wp81-probe`, or the full W10M framebuffer (`MainActivity`).
 *  - View live kernel logs and a tally of `[wp81-missing]` NT 6.3 syscalls.
 */
class KernelConsoleActivity : Activity() {
    private val pool = Executors.newSingleThreadExecutor()
    private lateinit var statusView: TextView
    private lateinit var logView: TextView
    private lateinit var missingView: TextView
    private val logBuf = StringBuilder()
    private val missingMap = LinkedHashMap<String, Int>()

    companion object {
        private const val REQ_FFU = 8101
        private const val REQ_PROBE_EXE = 8102
    }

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
            val p = Wp81Theme.dp(this@KernelConsoleActivity, 14)
            setPadding(p, Wp81Theme.dp(this@KernelConsoleActivity, 20), p, p)
        }

        val title = TextView(this).apply {
            text = "wp8.1 kernel console"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        }
        val subtitle = TextView(this).apply {
            text = "True ARM32 (Thumb-2) NT 6.3 bring-up · Dynarmic A32 + libwp81ffu.so"
            setTextColor(Wp81Theme.subColor(this@KernelConsoleActivity))
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12.5f)
        }
        root.addView(title)
        root.addView(subtitle)

        statusView = TextView(this).apply {
            text = detectDriveSummary()
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            background = ColorDrawable(accent)
            val p = Wp81Theme.dp(this@KernelConsoleActivity, 10)
            setPadding(p, p, p, p)
        }
        root.addView(statusView, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@KernelConsoleActivity, 10)
        })

        // Action row 1
        val row1 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        row1.addView(actionBtn("Run Self-Test", 0xFF008A00.toInt()) { runSelfTest() })
        row1.addView(actionBtn("Import .FFU", 0xFF0050EF.toInt()) { pickFile(REQ_FFU) })
        root.addView(row1, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@KernelConsoleActivity, 8)
        })

        // Action row 2
        val row2 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        row2.addView(actionBtn("Boot WP8.1", 0xFFA20025.toInt()) { bootWp81() })
        row2.addView(actionBtn("Probe EXE", 0xFF6A00FF.toInt()) { pickFile(REQ_PROBE_EXE) })
        row2.addView(actionBtn("W10M Mode", 0xFF555555.toInt()) {
            startActivity(Intent(this, MainActivity::class.java))
        })
        root.addView(row2, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@KernelConsoleActivity, 4)
        })

        val rowProbe = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        rowProbe.addView(actionBtn("Probe WININIT", 0xFF6A00FF.toInt()) { probeSystemExe("wininit.exe") })
        rowProbe.addView(actionBtn("Probe CSRSS", 0xFF6A00FF.toInt()) { probeSystemExe("csrss.exe") })
        root.addView(rowProbe, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@KernelConsoleActivity, 4)
        })

        val rowProbe2 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        rowProbe2.addView(actionBtn("LSASS", 0xFF4A148C.toInt()) { probeRelPath("Windows/System32/lsass.exe", 10) })
        rowProbe2.addView(actionBtn("SERVICES", 0xFF4A148C.toInt()) { probeRelPath("Windows/System32/services.exe", 10) })
        rowProbe2.addView(actionBtn("MobileUI", 0xFF00695C.toInt()) { probeRelPath("Windows/System32/MobileUI.exe", 10) })
        rowProbe2.addView(actionBtn("StartHost", 0xFF00695C.toInt()) { probeRelPath("PROGRAMS/START/starthost.exe", 10) })
        root.addView(rowProbe2, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@KernelConsoleActivity, 4)
        })

        missingView = TextView(this).apply {
            text = "Missing NT 6.3 syscalls: none logged yet"
            setTextColor(0xFFF0A30A.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            typeface = Typeface.MONOSPACE
            val p = Wp81Theme.dp(this@KernelConsoleActivity, 8)
            setPadding(p, p, p, p)
            background = ColorDrawable(0xFF1A1A1A.toInt())
        }
        root.addView(missingView, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@KernelConsoleActivity, 8)
        })

        logView = TextView(this).apply {
            text = "Ready. Tap 'Run Self-Test' to verify Thumb-2 Dynarmic execution + NT 6.3 syscalls.\n"
            setTextColor(0xFFDCE7FF.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 11.5f)
            typeface = Typeface.MONOSPACE
            val p = Wp81Theme.dp(this@KernelConsoleActivity, 10)
            setPadding(p, p, p, p)
        }
        val scroll = ScrollView(this).apply {
            setBackgroundColor(0xFF0B0E14.toInt())
            addView(logView)
        }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f).apply {
            topMargin = Wp81Theme.dp(this@KernelConsoleActivity, 8)
        })

        val row3 = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        row3.addView(actionBtn("Copy Log", 0xFF333333.toInt()) {
            getSystemService(ClipboardManager::class.java)
                ?.setPrimaryClip(ClipData.newPlainText("WP8.1 Kernel Log", logBuf.toString()))
            Toast.makeText(this, "Kernel log copied", Toast.LENGTH_SHORT).show()
        })
        row3.addView(actionBtn("Clear", 0xFF333333.toInt()) {
            logBuf.setLength(0)
            missingMap.clear()
            logView.text = ""
            missingView.text = "Missing NT 6.3 syscalls: none logged yet"
        })
        root.addView(row3, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@KernelConsoleActivity, 6)
        })

        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
        handleProbeIntent(intent)
    }

    override fun onNewIntent(intent: Intent?) {
        super.onNewIntent(intent)
        setIntent(intent)
        handleProbeIntent(intent)
    }

    private fun handleProbeIntent(i: Intent?) {
        if (i?.getBooleanExtra("boot_test", false) == true) {
            val timeoutSec = i.getIntExtra("timeout_sec", 25)
            logBuf.setLength(0)
            missingMap.clear()
            logView.text = ""
            missingView.text = "Missing NT 6.3 syscalls: none logged yet"
            val kernel = binPath("libpocketnt.so")
            val root = driveDir().absolutePath
            appendLog("==> Boot-Test WP8.1 (timeout=${timeoutSec}s): $kernel --root $root -v --wp81-boot")
            runBinary(listOf(kernel, "--root", root, "-v", "--wp81-boot"), timeoutSec)
            return
        }
        val rel = i?.getStringExtra("probe")?.trim()?.takeIf { it.isNotEmpty() } ?: return
        val timeoutSec = i.getIntExtra("timeout_sec", 12)
        logBuf.setLength(0)
        missingMap.clear()
        logView.text = ""
        missingView.text = "Missing NT 6.3 syscalls: none logged yet"
        probeRelPath(rel, timeoutSec)
    }

    private fun actionBtn(label: String, color: Int, onClick: () -> Unit): Button = Button(this).apply {
        text = label
        setTextColor(Color.WHITE)
        isAllCaps = false
        setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
        background = ColorDrawable(color)
        layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(this@KernelConsoleActivity, 42), 1f).apply {
            setMargins(Wp81Theme.dp(this@KernelConsoleActivity, 2), 0, Wp81Theme.dp(this@KernelConsoleActivity, 2), 0)
        }
        setOnClickListener {
            Wp81Sounds.tileTap(this@KernelConsoleActivity)
            onClick()
        }
    }

    private fun driveDir(): File = File(filesDir, "windows/c").apply { mkdirs() }
    private fun binPath(name: String): String = File(applicationInfo.nativeLibraryDir, name).absolutePath

    private fun childIgnoreCase(dir: File, name: String): File? =
        dir.listFiles()?.firstOrNull { it.name.equals(name, ignoreCase = true) }

    private fun detectDriveSummary(): String {
        val sys32 = childIgnoreCase(driveDir(), "Windows")?.let { childIgnoreCase(it, "System32") }
        val ntdll = sys32?.let { childIgnoreCase(it, "ntdll.dll") }
        val smss = sys32?.let { childIgnoreCase(it, "smss.exe") }
        return when {
            ntdll != null && smss != null -> "MainOS present · ${ntdll.name} & ${smss.name} found"
            ntdll != null -> "MainOS partial · ${ntdll.name} found"
            else -> "No WP8.1 MainOS extracted yet · Tap 'Import .FFU' or 'Run Self-Test'"
        }
    }

    private fun appendLog(line: String) {
        logBuf.append(line).append('\n')
        if (line.contains("[wp81-missing]")) {
            val match = Regex("name=([^ ]+)").find(line)?.groupValues?.get(1) ?: "unknown"
            missingMap[match] = (missingMap[match] ?: 0) + 1
        }
        runOnUiThread {
            logView.text = logBuf.toString()
            if (missingMap.isNotEmpty()) {
                missingView.text = "Missing NT 6.3 syscalls (${missingMap.size}): " +
                    missingMap.entries.joinToString(", ") { "${it.key}×${it.value}" }
            }
        }
    }

    private fun resolveRelPath(rel: String): File? {
        var cur = driveDir()
        for (seg in rel.replace('\\', '/').split('/').filter { it.isNotEmpty() }) {
            cur = childIgnoreCase(cur, seg) ?: return null
        }
        return cur.takeIf { it.isFile }
    }

    private fun runBinary(args: List<String>, timeoutSec: Int = 0, onDone: (Int, String) -> Unit = { _, _ -> }) {
        pool.execute {
            val out = StringBuilder()
            val logFile = runCatching {
                val dir = getExternalFilesDir(null) ?: filesDir
                dir.mkdirs()
                File(dir, "probe_last.log")
            }.getOrNull()
            val writer = runCatching { logFile?.let { BufferedWriter(FileWriter(it, false)) } }.getOrNull()
            val done = AtomicBoolean(false)
            val code = runCatching {
                val pb = ProcessBuilder(args).redirectErrorStream(true)
                val p = pb.start()
                if (timeoutSec > 0) {
                    Thread {
                        runCatching { Thread.sleep(timeoutSec * 1000L) }
                        if (!done.get() && p.isAlive) {
                            val msg = "[probe-timeout] stopped after ${timeoutSec}s"
                            appendLog(msg)
                            runCatching { writer?.write(msg); writer?.newLine(); writer?.flush() }
                            p.destroy()
                            runCatching { Thread.sleep(2000L) }
                            if (p.isAlive) p.destroyForcibly()
                        }
                    }.apply { isDaemon = true; start() }
                }
                BufferedReader(InputStreamReader(p.inputStream)).use { br ->
                    while (true) {
                        val line = br.readLine() ?: break
                        out.append(line).append('\n')
                        runCatching { writer?.write(line); writer?.newLine(); writer?.flush() }
                        appendLog(line)
                    }
                }
                p.waitFor()
            }.getOrElse { e ->
                val msg = "ERROR: ${e.message}"
                runCatching { writer?.write(msg); writer?.newLine(); writer?.flush() }
                appendLog(msg)
                -1
            }
            done.set(true)
            runCatching { writer?.flush(); writer?.close() }
            runCatching {
                logFile?.appendText("[probe-done] exit=$code\n")
            }
            runOnUiThread {
                statusView.text = detectDriveSummary()
                onDone(code, out.toString())
            }
        }
    }

    private fun runSelfTest() {
        val kernel = binPath("libpocketnt.so")
        appendLog("==> Running: $kernel --wp81-selftest")
        statusView.text = "Running Phase 1 Thumb-2 ARMNT self-test…"
        runBinary(listOf(kernel, "--wp81-selftest")) { code, out ->
            val jsonLine = out.lines().lastOrNull { it.trim().startsWith("{") }
            if (jsonLine != null) {
                runCatching {
                    val obj = JSONObject(jsonLine)
                    val ok = obj.optString("status") == "pass"
                    statusView.text = if (ok) {
                        "PASS · NT ${obj.optString("nt_version")} · TEB32=${obj.optString("teb32")} · ${obj.optInt("syscalls")} syscalls"
                    } else {
                        "FAIL · exit=$code · faults=${obj.optInt("faults")}"
                    }
                    statusView.setBackgroundColor(if (ok) 0xFF008A00.toInt() else 0xFFA20025.toInt())
                }
            } else {
                statusView.text = "Self-test ended with code $code"
            }
        }
    }

    private fun bootWp81() {
        val kernel = binPath("libpocketnt.so")
        val root = driveDir().absolutePath
        appendLog("==> Booting WP8.1: $kernel --root $root --wp81-boot")
        runBinary(listOf(kernel, "--root", root, "--wp81-boot"))
    }

    private fun probeSystemExe(name: String) = probeRelPath("Windows/System32/$name", 10)

    private fun probeRelPath(rel: String, timeoutSec: Int) {
        val exe = resolveRelPath(rel)
        if (exe == null) {
            appendLog("ERROR: $rel was not found in ${driveDir().absolutePath}")
            runCatching {
                val dir = getExternalFilesDir(null) ?: filesDir
                dir.mkdirs()
                File(dir, "probe_last.log").writeText("ERROR: $rel not found\n[probe-done] exit=-2\n")
            }
            return
        }
        val kernel = binPath("libpocketnt.so")
        appendLog("==> Probing WP8.1 $rel (timeout=${timeoutSec}s)")
        runBinary(listOf(kernel, "--root", driveDir().absolutePath, "-v", "--wp81-probe", exe.absolutePath), timeoutSec)
    }

    private fun pickFile(req: Int) {
        val intent = Intent(Intent.ACTION_OPEN_DOCUMENT).apply {
            addCategory(Intent.CATEGORY_OPENABLE)
            type = "*/*"
        }
        startActivityForResult(intent, req)
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (resultCode != RESULT_OK) return
        val uri: Uri = data?.data ?: return
        when (requestCode) {
            REQ_FFU -> importAndExtractFfu(uri)
            REQ_PROBE_EXE -> probeExe(uri)
        }
    }

    private fun copyUriToCache(uri: Uri, targetName: String): File? {
        val dst = File(cacheDir, targetName)
        return runCatching {
            contentResolver.openInputStream(uri)?.use { input ->
                dst.outputStream().use { output -> input.copyTo(output) }
            }
            dst
        }.getOrNull()
    }

    private fun importAndExtractFfu(uri: Uri) {
        statusView.text = "Copying .ffu to workspace cache…"
        pool.execute {
            val ffuFile = copyUriToCache(uri, "import.ffu")
            if (ffuFile == null) {
                appendLog("ERROR: Failed to read selected .ffu URI")
                return@execute
            }
            val tool = binPath("libwp81ffu.so")
            appendLog("==> Inspecting FFU: $tool inspect ${ffuFile.name} --json")
            runBinary(listOf(tool, "inspect", ffuFile.absolutePath, "--json")) { code, _ ->
                if (code == 0) {
                    val windowsDir = File(filesDir, "windows").apply { mkdirs() }
                    val outDir = driveDir()
                    appendLog("==> Extracting MainOS -> ${outDir.absolutePath}")
                    runBinary(listOf(tool, "extract", ffuFile.absolutePath, outDir.absolutePath, "--partition", "MainOS")) { extCode, _ ->
                        if (extCode == 0) {
                            runCatching { File(windowsDir, ".wp81-ffu").writeText("wp81-ffu\n") }
                            runCatching { File(windowsDir, ".w10m-image").writeText("wp81-ffu\n") }
                            runCatching { File(windowsDir, ".w10m-tag").writeText("wp81-ffu") }
                            appendLog("==> MainOS extracted! Return to main screen or tap Boot WP8.1.")
                        }
                    }
                }
            }
        }
    }

    private fun probeExe(uri: Uri) {
        pool.execute {
            val exe = copyUriToCache(uri, "probe.exe") ?: return@execute
            val kernel = binPath("libpocketnt.so")
            val root = driveDir()
            appendLog("==> Probing ARM32 EXE: ${exe.name}")
            runBinary(listOf(kernel, "--root", root.absolutePath, "-v", "--wp81-probe", exe.absolutePath))
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        pool.shutdownNow()
    }
}
