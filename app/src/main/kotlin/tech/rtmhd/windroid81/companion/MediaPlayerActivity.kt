package tech.rtmhd.windroid81.companion

import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.graphics.drawable.ColorDrawable
import android.media.MediaPlayer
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
import android.widget.VideoView
import tech.rtmhd.windroid81.metro.Wp81Sounds
import tech.rtmhd.windroid81.metro.Wp81Theme
import java.io.File
import java.util.Locale

/**
 * Metro Music+Videos Hub playing local audio/video from Windows `Music` / `Videos`
 * or picked directly from Android via SAF.
 */
class MediaPlayerActivity : Activity() {
    private var audioPlayer: MediaPlayer? = null
    private lateinit var videoView: VideoView
    private lateinit var nowPlaying: TextView
    private lateinit var listBox: LinearLayout
    private var playlist = listOf<File>()
    private var curIdx = -1
    private var shuffle = false

    companion object {
        private const val REQ_PICK = 9201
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
            val p = Wp81Theme.dp(this@MediaPlayerActivity, 14)
            setPadding(p, Wp81Theme.dp(this@MediaPlayerActivity, 18), p, p)
        }

        root.addView(TextView(this).apply {
            text = "media player+"
            setTextColor(fg)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 28f)
            typeface = Wp81Theme.lightTypeface()
        })

        nowPlaying = TextView(this).apply {
            text = "Select a track from Windows Music/Videos or pick media"
            setTextColor(Color.WHITE)
            setTextSize(TypedValue.COMPLEX_UNIT_SP, 13.5f)
            background = ColorDrawable(accent)
            val p = Wp81Theme.dp(this@MediaPlayerActivity, 12)
            setPadding(p, p, p, p)
        }
        root.addView(nowPlaying, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
            topMargin = Wp81Theme.dp(this@MediaPlayerActivity, 8)
        })

        videoView = VideoView(this).apply { visibility = View.GONE }
        root.addView(videoView, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, Wp81Theme.dp(this, 200)))

        val controls = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL; gravity = Gravity.CENTER }
        fun ctl(label: String, fn: () -> Unit): Button = Button(this).apply {
            text = label; isAllCaps = false; setTextColor(Color.WHITE)
            background = ColorDrawable(0xFF2B2B2B.toInt())
            layoutParams = LinearLayout.LayoutParams(0, Wp81Theme.dp(this@MediaPlayerActivity, 40), 1f).apply {
                setMargins(Wp81Theme.dp(this@MediaPlayerActivity, 2), Wp81Theme.dp(this@MediaPlayerActivity, 6), Wp81Theme.dp(this@MediaPlayerActivity, 2), 0)
            }
            setOnClickListener { fn() }
        }
        controls.addView(ctl("Pick") {
            startActivityForResult(Intent(Intent.ACTION_OPEN_DOCUMENT).addCategory(Intent.CATEGORY_OPENABLE).setType("*/*"), REQ_PICK)
        })
        controls.addView(ctl("Pause/Play") {
            if (videoView.visibility == View.VISIBLE) {
                if (videoView.isPlaying) videoView.pause() else videoView.start()
            } else audioPlayer?.let { if (it.isPlaying) it.pause() else it.start() }
        })
        controls.addView(ctl("Next") { playNext() })
        controls.addView(ctl("Shuffle") {
            shuffle = !shuffle
            Toast.makeText(this, "Shuffle ${if (shuffle) "ON" else "OFF"}", Toast.LENGTH_SHORT).show()
        })
        root.addView(controls)

        listBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        val scroll = ScrollView(this).apply { addView(listBox) }
        root.addView(scroll, LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f).apply {
            topMargin = Wp81Theme.dp(this@MediaPlayerActivity, 10)
        })

        Wp81Theme.applyInsets(root, 14, 10, 14, 10)
        setContentView(root)
        scanLibrary()
    }

    private fun scanLibrary() {
        val dirs = listOf(
            File(filesDir, "windows/Data/Users/Public/Music"),
            File(filesDir, "windows/Data/Users/Public/Videos"),
        )
        val exts = setOf("mp3", "m4a", "wav", "ogg", "flac", "mp4", "mkv", "webm")
        playlist = dirs.flatMap { it.listFiles().orEmpty().toList() }
            .filter { it.isFile && it.extension.lowercase(Locale.ROOT) in exts }
            .sortedBy { it.name.lowercase(Locale.ROOT) }
        listBox.removeAllViews()
        if (playlist.isEmpty()) {
            listBox.addView(TextView(this).apply {
                text = "No media found in C:\\Data\\Users\\Public\\Music or Videos.\nTap 'Pick' to play any audio/video file from Android."
                setTextColor(Wp81Theme.subColor(this@MediaPlayerActivity))
            })
            return
        }
        playlist.forEachIndexed { i, f ->
            listBox.addView(TextView(this).apply {
                text = "♪  ${f.name}"
                setTextColor(Wp81Theme.fgColor(this@MediaPlayerActivity))
                setTextSize(TypedValue.COMPLEX_UNIT_SP, 15f)
                background = ColorDrawable(Wp81Theme.surfaceColor(this@MediaPlayerActivity))
                val p = Wp81Theme.dp(this@MediaPlayerActivity, 12)
                setPadding(p, p, p, p)
                layoutParams = LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT).apply {
                    bottomMargin = Wp81Theme.dp(this@MediaPlayerActivity, 4)
                }
                setOnClickListener {
                    Wp81Sounds.tileTap(this@MediaPlayerActivity)
                    curIdx = i
                    playUri(Uri.fromFile(f), f.name)
                }
            })
        }
    }

    private fun playNext() {
        if (playlist.isEmpty()) return
        curIdx = if (shuffle) (0..playlist.lastIndex).random() else (curIdx + 1) % playlist.size
        val f = playlist[curIdx]
        playUri(Uri.fromFile(f), f.name)
    }

    private fun playUri(uri: Uri, name: String) {
        releaseAudio()
        val isVideo = name.substringAfterLast('.', "").lowercase(Locale.ROOT) in setOf("mp4", "mkv", "webm")
        nowPlaying.text = "Playing: $name"
        if (isVideo) {
            videoView.visibility = View.VISIBLE
            videoView.setVideoURI(uri)
            videoView.start()
        } else {
            videoView.visibility = View.GONE
            runCatching {
                audioPlayer = MediaPlayer().apply {
                    setDataSource(this@MediaPlayerActivity, uri)
                    setOnCompletionListener { playNext() }
                    prepare()
                    start()
                }
            }.onFailure { Toast.makeText(this, "Playback error: ${it.message}", Toast.LENGTH_SHORT).show() }
        }
    }

    override fun onActivityResult(requestCode: Int, resultCode: Int, data: Intent?) {
        super.onActivityResult(requestCode, resultCode, data)
        if (requestCode == REQ_PICK && resultCode == RESULT_OK) {
            val uri = data?.data ?: return
            playUri(uri, uri.lastPathSegment ?: "Picked media")
        }
    }

    private fun releaseAudio() {
        audioPlayer?.runCatching { stop(); release() }
        audioPlayer = null
    }

    override fun onDestroy() {
        super.onDestroy()
        releaseAudio()
        videoView.stopPlayback()
    }
}
