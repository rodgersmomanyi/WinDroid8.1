package tech.rtmhd.windroid81.tools

import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.ColorDrawable
import android.os.Bundle
import android.util.Base64
import android.util.TypedValue
import android.view.ViewGroup
import android.widget.Button
import android.widget.EditText
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView
import android.widget.Toast
import org.json.JSONArray
import org.json.JSONObject
import tech.rtmhd.windroid81.browser.MetroBrowserActivity
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File
import java.net.HttpURLConnection
import java.net.URL
import java.util.concurrent.Executors

/**
 * Clean-room GitHub Repository & Releases Browser (inspired by ImMobile's GitHub Browser & ImmWUT).
 * Uses public GitHub REST API v3 (no auth token required for public repos).
 */
class GitHubBrowserActivity : Activity() {
    private val pool = Executors.newSingleThreadExecutor()
    private lateinit var repoInput: EditText
    private lateinit var outputBox: LinearLayout

    private val presets = listOf(
        "rodgersmomanyi/WinDroid8.1",
        "WindySha/WinDroid",
        "everettjf/PocketNT",
        "basharast/ImMobile",
        "basharast/ImLibretro",
    )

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
            val p = Wp81Theme.dp(this@GitHubBrowserActivity, 14)
            setPadding(p, Wp81Theme.dp(this@GitHubBrowserActivity, 18), p, p)
        }
        root.addView(TextView(this).apply {
            text = "github & wut hub"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        })

        val inputRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        repoInput = EditText(this).apply {
            setText(presets.first())
            hint = "owner/repo"
            setHintTextColor(Wp81Theme.subColor(this@GitHubBrowserActivity))
            setTextColor(fg)
            setSingleLine(true)
            background = ColorDrawable(Wp81Theme.surfaceColor(this@GitHubBrowserActivity))
            val p = Wp81Theme.dp(this@GitHubBrowserActivity, 9)
            setPadding(p, p, p, p)
        }
        val goBtn = Button(this).apply {
            text = "Open"
            isAllCaps = false
            setTextColor(Color.WHITE)
            background = ColorDrawable(accent)
            setOnClickListener { loadRepo(repoInput.text.toString().trim()) }
        }
        inputRow.addView(repoInput, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))
        inputRow.addView(goBtn)
        root.addView(inputRow, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@GitHubBrowserActivity, 8)
        })

        val presetRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        presets.forEach { repo ->
            val short = repo.substringAfter('/')
            presetRow.addView(TextView(this).apply {
                text = short
                setTextColor(Color.WHITE)
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 11f)
                gravity = android.view.Gravity.CENTER
                background = ColorDrawable(0xFF2B2B2B.toInt())
                layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(this@GitHubBrowserActivity, 30), 1f).apply {
                    setMargins(0, Wp81Theme.dp(this@GitHubBrowserActivity, 6), Wp81Theme.dp(this@GitHubBrowserActivity, 4), Wp81Theme.dp(this@GitHubBrowserActivity, 6))
                }
                setOnClickListener {
                    Wp81Sounds.tileTap(this@GitHubBrowserActivity)
                    repoInput.setText(repo)
                    loadRepo(repo)
                }
            })
        }
        root.addView(presetRow)

        outputBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(ScrollView(this).apply { addView(outputBox) }, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f))
        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
        loadRepo(presets.first())
    }

    private fun apiGet(url: String): String {
        val conn = (URL(url).openConnection() as HttpURLConnection).apply {
            setRequestProperty("User-Agent", "WinDroid8.1")
            connectTimeout = 8_000
            readTimeout = 12_000
        }
        return conn.inputStream.bufferedReader().use { it.readText() }
    }

    private fun card(title: String, body: String, color: Int, mono: Boolean = false, onClick: (() -> Unit)? = null) {
        outputBox.addView(LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            background = ColorDrawable(Wp81Theme.surfaceColor(this@GitHubBrowserActivity))
            val p = Wp81Theme.dp(this@GitHubBrowserActivity, 12)
            setPadding(p, p, p, p)
            layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                bottomMargin = Wp81Theme.dp(this@GitHubBrowserActivity, 6)
            }
            addView(TextView(this@GitHubBrowserActivity).apply {
                text = title; setTextColor(color); setTextSize(TypedValue.COMPLEX_UNIT_SP, 14.5f); typeface = Wp81Theme.semiTypeface()
            })
            addView(TextView(this@GitHubBrowserActivity).apply {
                text = body; setTextColor(Wp81Theme.fgColor(this@GitHubBrowserActivity)); setTextSize(TypedValue.COMPLEX_UNIT_SP, 12f)
                if (mono) typeface = Typeface.MONOSPACE
            })
            if (onClick != null) setOnClickListener { Wp81Sounds.tileTap(this@GitHubBrowserActivity); onClick() }
        })
    }

    private fun loadRepo(repo: String) {
        if (!repo.contains("/")) return
        outputBox.removeAllViews()
        card("Loading $repo…", "Querying GitHub API v3", Wp81Theme.accentColor(this))
        pool.execute {
            val res = runCatching {
                val info = JSONObject(apiGet("https://api.github.com/repos/$repo"))
                val releases = runCatching { JSONArray(apiGet("https://api.github.com/repos/$repo/releases?per_page=3")) }.getOrElse { JSONArray() }
                val readmeText = runCatching {
                    val rm = JSONObject(apiGet("https://api.github.com/repos/$repo/readme"))
                    val b64 = rm.optString("content").replace("\n", "")
                    String(Base64.decode(b64, Base64.DEFAULT), Charsets.UTF_8).take(2500)
                }.getOrDefault("(README unavailable)")
                Triple(info, releases, readmeText)
            }
            runOnUiThread {
                outputBox.removeAllViews()
                res.fold(
                    onSuccess = { (info, releases, readme) ->
                        val htmlUrl = info.optString("html_url", "https://github.com/$repo")
                        card(
                            "${info.optString("full_name")}  ★ ${info.optInt("stargazers_count")}",
                            "${info.optString("description")}\nTap to open in Chromium Mobile",
                            Wp81Theme.accentColor(this),
                        ) {
                            startActivity(Intent(this, MetroBrowserActivity::class.java).putExtra(MetroBrowserActivity.EXTRA_URL, htmlUrl))
                        }
                        for (i in 0 until releases.length()) {
                            val rel = releases.getJSONObject(i)
                            val assets = rel.optJSONArray("assets") ?: JSONArray()
                            val tag = rel.optString("tag_name")
                            card("Release $tag", "${assets.length()} asset(s)", 0xFF008A00.toInt())
                            for (a in 0 until assets.length().coerceAtMost(6)) {
                                val asset = assets.getJSONObject(a)
                                val name = asset.optString("name")
                                val dlUrl = asset.optString("browser_download_url")
                                val sizeKb = asset.optLong("size") / 1024
                                card("↓ $name ($sizeKb KB)", "Tap to download into C:\\WinDroid81\\AutoInstall\\", 0xFF1BA1E2.toInt()) {
                                    downloadAsset(name, dlUrl)
                                }
                            }
                        }
                        card("README.md", readme, Wp81Theme.accentColor(this), mono = true)
                    },
                    onFailure = { card("Error loading $repo", it.message ?: "Network error", 0xFFA20025.toInt()) },
                )
            }
        }
    }

    private fun downloadAsset(name: String, url: String) {
        val dir = File(filesDir, "windows/WinDroid81/AutoInstall").apply { mkdirs() }
        val dst = File(dir, name)
        val tid = TaskMonitor.start("GitHub: $name")
        Toast.makeText(this, "Downloading $name…", Toast.LENGTH_SHORT).show()
        pool.execute {
            val ok = runCatching {
                val conn = URL(url).openConnection() as HttpURLConnection
                conn.connectTimeout = 10_000
                conn.readTimeout = 30_000
                conn.inputStream.use { inp -> dst.outputStream().use { out -> inp.copyTo(out) } }
                true
            }.getOrDefault(false)
            TaskMonitor.finish(tid, if (ok) "Saved" else "Failed")
            runOnUiThread {
                Toast.makeText(this, if (ok) "Saved $name to AutoInstall/" else "Download failed", Toast.LENGTH_LONG).show()
            }
        }
    }

    override fun onDestroy() {
        super.onDestroy()
        pool.shutdownNow()
    }
}
