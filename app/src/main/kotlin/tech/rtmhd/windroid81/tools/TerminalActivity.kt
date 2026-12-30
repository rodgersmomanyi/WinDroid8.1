package tech.rtmhd.windroid81.tools

import android.annotation.SuppressLint
import android.app.Activity
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.system.Os
import android.system.OsConstants
import android.util.TypedValue
import android.view.KeyEvent
import android.view.ViewGroup
import android.view.inputmethod.EditorInfo
import android.webkit.WebView
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.BufferedReader
import java.io.File
import java.io.InputStreamReader
import java.util.concurrent.Executors

/**
 * Clean-room Windows Phone 8.1 Command Prompt (`C:\>`) inspired by ImMobile's console & JSRuntime.
 * Includes filesystem commands, PE header inspection, archive commands, `selftest`, `ffu`,
 * and `js <expr>` evaluated safely via an offscreen Chromium WebView.
 */
class TerminalActivity : Activity() {
    private val pool = Executors.newSingleThreadExecutor()
    private lateinit var rootDrive: File
    private lateinit var curDir: File
    private lateinit var outView: TextView
    private lateinit var scroll: ScrollView
    private lateinit var input: EditText
    private lateinit var jsWebView: WebView
    private val buf = StringBuilder()

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        rootDrive = File(filesDir, "windows").apply { mkdirs() }
        curDir = rootDrive
        jsWebView = WebView(this).apply { settings.javaScriptEnabled = true }

        window.statusBarColor = Color.BLACK
        window.navigationBarColor = Color.BLACK

        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(0xFF0A0D12.toInt())
            val p = Wp81Theme.dp(this@TerminalActivity, 10)
            setPadding(p, Wp81Theme.dp(this@TerminalActivity, 16), p, p)
        }
        outView = TextView(this).apply {
            setTextColor(0xFFDCE7FF.toInt())
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
            typeface = Typeface.MONOSPACE
        }
        scroll = ScrollView(this).apply { addView(outView) }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))

        val inputRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        input = EditText(this).apply {
            hint = "type command (help)"
            setHintTextColor(0xFF666666.toInt())
            setTextColor(0xFF4ADE80.toInt())
            typeface = Typeface.MONOSPACE
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13f)
            setSingleLine(true)
            imeOptions = EditorInfo.IME_ACTION_DONE
            background = ColorDrawable(0xFF161B22.toInt())
            val p = Wp81Theme.dp(this@TerminalActivity, 8)
            setPadding(p, p, p, p)
            setOnEditorActionListener { _, actionId, ev ->
                if (actionId == EditorInfo.IME_ACTION_DONE || (ev != null && ev.keyCode == KeyEvent.KEYCODE_ENTER)) {
                    submit()
                    true
                } else false
            }
        }
        val runBtn = Button(this).apply {
            text = "RUN"
            setTextColor(Color.WHITE)
            background = ColorDrawable(Wp81Theme.accentColor(this@TerminalActivity))
            setOnClickListener { submit() }
        }
        inputRow.addView(input, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        inputRow.addView(runBtn)
        root.addView(inputRow)
        Wp81Theme.applyInsets(root, 10, 8, 10, 8)
        setContentView(root)

        println("WinDroid8.1 Command Prompt [NT 6.3 / ARM32 Bring-Up]")
        println("Type 'help' for commands.\n")
    }

    private fun winPath(f: File): String {
        val rel = f.canonicalPath.removePrefix(rootDrive.canonicalPath).trimStart('/').replace('/', '\\')
        return if (rel.isEmpty()) "C:\\" else "C:\\$rel"
    }

    private fun println(line: String) {
        buf.append(line).append('\n')
        runOnUiThread {
            outView.text = buf.toString()
            scroll.post { scroll.fullScroll(ScrollView.FOCUS_DOWN) }
        }
    }

    private fun submit() {
        val cmdLine = input.text.toString().trim()
        input.setText("")
        if (cmdLine.isEmpty()) return
        println("${winPath(curDir)}> $cmdLine")
        exec(cmdLine)
    }

    private fun resolvePath(arg: String): File {
        val clean = arg.replace('\\', '/')
        val candidate = if (clean.startsWith("C:/", ignoreCase = true) || clean.startsWith("c:/")) {
            File(rootDrive, clean.substring(3))
        } else {
            File(curDir, clean)
        }
        return if (candidate.canonicalPath.startsWith(rootDrive.canonicalPath)) candidate else rootDrive
    }

    private fun exec(line: String) {
        val parts = line.split(Regex("\\s+"), limit = 2)
        val cmd = parts[0].lowercase()
        val arg = parts.getOrElse(1) { "" }.trim()
        when (cmd) {
            "help" -> println(
                "dir / ls      - list current directory\n" +
                    "cd <dir>      - change directory\n" +
                    "pwd           - print Windows path\n" +
                    "type / cat    - print file text\n" +
                    "mkdir <name>  - create directory\n" +
                    "del <file>    - delete file\n" +
                    "ver           - show OS & kernel version\n" +
                    "sysinfo       - show CPU, RAM, page size\n" +
                    "js <expr>     - evaluate JavaScript (Chromium engine)\n" +
                    "unzip <file>  - extract archive to folder\n" +
                    "selftest      - run libpocketnt.so --wp81-selftest\n" +
                    "ffu <args>    - invoke libwp81ffu.so\n" +
                    "clear         - clear console",
            )
            "clear", "cls" -> { buf.setLength(0); runOnUiThread { outView.text = "" } }
            "pwd" -> println(winPath(curDir))
            "ver" -> println("WinDroid8.1 v0.1.0-wp81 (NT 6.3.14219 ARMNT + W10M 10.0.15254)")
            "sysinfo" -> {
                val pageSz = runCatching { Os.sysconf(OsConstants._SC_PAGESIZE) }.getOrDefault(-1L)
                val rt = Runtime.getRuntime()
                println("ABI: ${android.os.Build.SUPPORTED_ABIS.joinToString()}")
                println("PageSize: $pageSz bytes ${if (pageSz == 4096L) "(OK)" else "(WARN: 4KB needed)"}")
                println("CPUs: ${rt.availableProcessors()} · Heap: ${(rt.totalMemory() - rt.freeMemory()) / (1024 * 1024)} MB / ${rt.maxMemory() / (1024 * 1024)} MB")
            }
            "dir", "ls" -> {
                val items = curDir.listFiles().orEmpty().sortedWith(compareByDescending<File> { it.isDirectory }.thenBy { it.name })
                if (items.isEmpty()) println("(empty)") else items.forEach {
                    println(if (it.isDirectory) "<DIR>    ${it.name}" else String.format("%8d %s", it.length(), it.name))
                }
            }
            "cd" -> {
                val dst = if (arg.isEmpty()) rootDrive else resolvePath(arg)
                if (dst.isDirectory) curDir = dst else println("Path not found: $arg")
            }
            "mkdir" -> {
                if (arg.isNotEmpty()) {
                    val d = resolvePath(arg)
                    println(if (d.mkdirs()) "Created ${d.name}" else "Failed")
                }
            }
            "del", "rm" -> {
                val f = resolvePath(arg)
                println(if (f.isFile && f.delete()) "Deleted ${f.name}" else "File not found: $arg")
            }
            "type", "cat" -> {
                val f = resolvePath(arg)
                if (f.isFile) println(runCatching { f.readText().take(4000) }.getOrDefault("(unreadable)")) else println("Not found: $arg")
            }
            "unzip" -> {
                val f = resolvePath(arg)
                if (f.isFile) {
                    val dst = File(curDir, f.nameWithoutExtension)
                    val res = ArchiveHelper.extract(f, dst)
                    println(res.fold(onSuccess = { "Extracted $it files -> ${dst.name}" }, onFailure = { "Error: ${it.message}" }))
                } else println("Archive not found: $arg")
            }
            "js" -> {
                if (arg.isEmpty()) println("usage: js <expression>")
                else runOnUiThread { jsWebView.evaluateJavascript(arg) { r -> println("=> $r") } }
            }
            "selftest" -> runNative(listOf(File(applicationInfo.nativeLibraryDir, "libpocketnt.so").absolutePath, "--wp81-selftest"))
            "ffu" -> {
                val args = mutableListOf(File(applicationInfo.nativeLibraryDir, "libwp81ffu.so").absolutePath)
                if (arg.isNotEmpty()) args.addAll(arg.split(Regex("\\s+")))
                runNative(args)
            }
            else -> println("Unknown command '$cmd'. Type 'help'.")
        }
    }

    private fun runNative(args: List<String>) {
        pool.execute {
            runCatching {
                val p = ProcessBuilder(args).redirectErrorStream(true).start()
                BufferedReader(InputStreamReader(p.inputStream)).use { br ->
                    while (true) println(br.readLine() ?: break)
                }
                println("[exit ${p.waitFor()}]")
            }.onFailure { println("ERROR: ${it.message}") }
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        jsWebView.destroy()
        pool.shutdownNow()
    }
}
