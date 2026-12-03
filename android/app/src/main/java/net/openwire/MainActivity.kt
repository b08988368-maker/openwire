package net.openwire

import android.Manifest
import android.app.Activity
import android.content.Intent
import android.content.pm.PackageManager
import android.graphics.Color
import android.graphics.Typeface
import android.graphics.drawable.GradientDrawable
import android.os.Build
import android.os.Bundle
import android.os.Handler
import android.os.Looper
import android.text.InputType
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.view.WindowInsets
import android.widget.EditText
import android.widget.FrameLayout
import android.widget.ImageView
import android.widget.LinearLayout
import android.widget.ScrollView
import android.widget.TextView

class MainActivity : Activity() {

    private lateinit var core: SignalCore
    private lateinit var chip: TextView
    private lateinit var stateLabel: TextView
    private lateinit var heroTitle: TextView
    private lateinit var heroSub: TextView
    private lateinit var statsText: TextView
    private lateinit var errorText: TextView
    private lateinit var errorBox: LinearLayout
    private lateinit var serversBox: LinearLayout
    private lateinit var manual: EditText
    private lateinit var connectBtn: TextView
    private lateinit var disconnect: TextView
    private lateinit var scanAction: TextView
    private lateinit var modeHint: TextView
    private lateinit var qualityBlock: LinearLayout

    private val pills = mutableListOf<TextView>()
    private val codecPills = mutableListOf<TextView>()
    private val modePills = mutableListOf<TextView>()
    private val rows = mutableListOf<LinearLayout>()
    private val dots = mutableListOf<View>()

    private var servers: List<ServerInfo> = emptyList()
    private var selected = -1
    private var qualityIndex = 2                     // 256 kbps
    private var codecIndex = 1                       // 0 opus, 1 direct
    private var modeIndex = 0                        // 0 music, 1 video, 2 game
    private var scanning = false

    private var cBg = 0
    private var cCard = 0
    private var cCardHi = 0
    private var cStroke = 0
    private var cStrokeHi = 0
    private var cAccent = 0
    private var cAccent2 = 0
    private var cMain = 0
    private var cDim = 0
    private var cFaint = 0
    private var cWarn = 0

    private val qualities = intArrayOf(64000, 128000, 256000, 510000)
    private val qualityNames = arrayOf("64", "128", "256", "510")
    private val modeNames = arrayOf("Music", "Video", "Game")

    private val handler = Handler(Looper.getMainLooper())
    private val tick = object : Runnable {
        override fun run() {
            render()
            handler.postDelayed(this, 100)
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        cBg = getColor(R.color.bg)
        cCard = getColor(R.color.card)
        cCardHi = getColor(R.color.card_hi)
        cStroke = getColor(R.color.stroke)
        cStrokeHi = getColor(R.color.stroke_hi)
        cAccent = getColor(R.color.accent)
        cAccent2 = getColor(R.color.accent2)
        cMain = getColor(R.color.text_main)
        cDim = getColor(R.color.text_dim)
        cFaint = getColor(R.color.text_faint)
        cWarn = getColor(R.color.warn)

        window.statusBarColor = cBg
        window.navigationBarColor = cBg

        val pad = dp(20)
        val root = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setBackgroundColor(cBg)
            setPadding(pad, dp(22), pad, dp(28))
        }

        // ---------------------------------------------------------- header
        val header = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        header.addView(ImageView(this).apply {
            setImageResource(R.drawable.ic_mark)
        }, LinearLayout.LayoutParams(dp(30), dp(30)))

        header.addView(label("OpenWire", 21f, cMain).apply {
            setPadding(dp(11), 0, 0, 0)
            letterSpacing = 0.01f
        })

        header.addView(View(this), LinearLayout.LayoutParams(0, 1, 1f))

        chip = label("IDLE", 9.5f, cDim, bold = true).apply {
            letterSpacing = 0.16f
            gravity = Gravity.CENTER
            setPadding(dp(11), dp(6), dp(11), dp(6))
            background = pill(cCardHi, cStroke)
        }
        header.addView(chip)

        root.addView(header)

        // ------------------------------------------------------------ hero
        val hero = FrameLayout(this).apply {
            background = card(28, cCard, cStroke)
            clipToOutline = true
        }

        core = SignalCore(this)
        hero.addView(core, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
        ))

        val center = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            gravity = Gravity.CENTER
        }
        stateLabel = label("STANDBY", 10f, cDim, bold = true).apply {
            letterSpacing = 0.22f
            gravity = Gravity.CENTER
        }
        center.addView(stateLabel)

        heroTitle = label("No server", 18f, cMain).apply {
            gravity = Gravity.CENTER
            setPadding(0, dp(6), 0, dp(2))
        }
        center.addView(heroTitle)

        heroSub = label("scan to begin", 11f, cFaint).apply {
            gravity = Gravity.CENTER
            typeface = Typeface.MONOSPACE
        }
        center.addView(heroSub)

        hero.addView(center, FrameLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.MATCH_PARENT
        ))

        root.addView(hero, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(236)
        ).apply { topMargin = dp(20) })

        // ------------------------------------------------- live stats row
        // No internal top padding: the row has a fixed height, and 12 dp of
        // padding inside an 16 dp box clipped the descenders in half.
        statsText = label("", 10.5f, cFaint).apply {
            typeface = Typeface.MONOSPACE
            gravity = Gravity.CENTER_HORIZONTAL
        }
        root.addView(statsText, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(16)
        ).apply { topMargin = dp(12) })

        // ------------------------------------------------------ error strip
        errorBox = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(14), dp(12), dp(14), dp(12))
            background = card(14, cCard, cWarn)
            visibility = View.GONE
            setOnClickListener {
                OpenWireApp.clearCrash(this@MainActivity)
                PlaybackService.clearError()
                render()
            }
        }
        errorText = label("", 11.5f, cWarn).apply {
            typeface = Typeface.MONOSPACE
            setLineSpacing(0f, 1.15f)
        }
        errorBox.addView(errorText)
        errorBox.addView(label("tap to dismiss", 9.5f, cFaint).apply {
            setPadding(0, dp(7), 0, 0)
        })
        root.addView(errorBox, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(14) })

        // --------------------------------------------------------- servers
        val serverHead = LinearLayout(this).apply {
            orientation = LinearLayout.HORIZONTAL
            gravity = Gravity.CENTER_VERTICAL
        }
        serverHead.addView(label("SERVERS", 10f, cDim, bold = true).apply { letterSpacing = 0.2f })
        serverHead.addView(View(this), LinearLayout.LayoutParams(0, 1, 1f))
        scanAction = label("SCAN", 10.5f, cAccent, bold = true).apply {
            letterSpacing = 0.16f
            setPadding(dp(10), dp(8), dp(2), dp(8))
            setOnClickListener { scanNetwork() }
        }
        serverHead.addView(scanAction)
        root.addView(serverHead, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(24) })

        serversBox = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        root.addView(serversBox, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(10) })

        manual = EditText(this).apply {
            hint = "or type an address"
            inputType = InputType.TYPE_CLASS_TEXT or InputType.TYPE_TEXT_VARIATION_URI
            textSize = 14f
            setTextColor(cMain)
            setHintTextColor(cFaint)
            background = card(14, cCard, cStroke)
            setPadding(dp(16), dp(13), dp(16), dp(13))
            isSingleLine = true
            setOnFocusChangeListener { _, focused ->
                background = card(14, cCard, if (focused) cAccent else cStroke)
            }
        }
        root.addView(manual, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(10) })

        // ----------------------------------------------------------- tuning
        // One panel instead of four floating sections: the controls read as a
        // single block of settings, and the dividers make the grouping obvious
        // at a glance instead of leaving the eye to find the section headers.
        val panel = LinearLayout(this).apply {
            orientation = LinearLayout.VERTICAL
            setPadding(dp(16), dp(16), dp(16), dp(16))
            background = card(20, cCard, cStroke)
        }
        root.addView(panel, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(24) })

        // ------------------------------------------------------------- mode
        val modeBlock = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        modeBlock.addView(label("MODE", 10f, cDim, bold = true).apply { letterSpacing = 0.2f })

        val modeRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        for (i in modeNames.indices) {
            val pillView = label(modeNames[i], 13f, cDim, bold = true).apply {
                gravity = Gravity.CENTER
                setPadding(0, dp(11), 0, dp(11))
                setOnClickListener {
                    modeIndex = i
                    paintQuality()
                }
            }
            modePills.add(pillView)
            modeRow.addView(pillView, LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f
            ).apply { rightMargin = if (i < modeNames.size - 1) dp(8) else 0 })
        }
        modeBlock.addView(modeRow, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(10) })

        // States the trade instead of hiding it: game is the sharpest and the
        // least forgiving, and music is the first thing that suffers for it.
        modeBlock.addView(label("Game is sharpest, but music can crackle in it", 10.5f, cWarn).apply {
            alpha = 0.85f
            setPadding(dp(2), dp(10), 0, 0)
        })

        panel.addView(modeBlock)

        // ----------------------------------------------------------- codec
        panel.addView(divider(), LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(1)
        ).apply { topMargin = dp(16) })

        panel.addView(label("CODEC", 10f, cDim, bold = true).apply { letterSpacing = 0.2f },
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(16) })

        val codecRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        for (i in 0 until 2) {
            val pillView = label(if (i == 0) "Opus" else "Direct", 13f, cDim, bold = true).apply {
                gravity = Gravity.CENTER
                setPadding(0, dp(11), 0, dp(11))
                setOnClickListener {
                    codecIndex = i
                    paintQuality()
                }
            }
            codecPills.add(pillView)
            codecRow.addView(pillView, LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f
            ).apply { rightMargin = if (i == 0) dp(8) else 0 })
        }
        panel.addView(codecRow, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(10) })

        // --------------------------------------------------------- quality
        // Hidden while Direct is chosen: raw pcm ignores the bitrate, so four
        // pills that do nothing are four pills of noise on the screen. The
        // divider lives inside the block so hiding it hides the rule with it.
        qualityBlock = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
        qualityBlock.addView(divider(), LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(1)
        ).apply { topMargin = dp(16) })
        qualityBlock.addView(label("QUALITY", 10f, cDim, bold = true).apply { letterSpacing = 0.2f },
            LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { topMargin = dp(16) })

        val qualityRow = LinearLayout(this).apply { orientation = LinearLayout.HORIZONTAL }
        for (i in qualities.indices) {
            val pillView = label(qualityNames[i], 13f, cDim, bold = true).apply {
                gravity = Gravity.CENTER
                setPadding(0, dp(11), 0, dp(11))
                setOnClickListener {
                    qualityIndex = i
                    paintQuality()
                }
            }
            pills.add(pillView)
            qualityRow.addView(pillView, LinearLayout.LayoutParams(
                0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f
            ).apply { rightMargin = if (i < qualities.size - 1) dp(8) else 0 })
        }
        qualityBlock.addView(qualityRow, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ).apply { topMargin = dp(10) })

        panel.addView(qualityBlock, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
        ))

        // One line under the whole panel instead of a caption under every row:
        // it states exactly what the three choices add up to, and it updates as
        // they change, so nothing on the panel needs a paragraph.
        modeHint = label("", 10.5f, cFaint).apply { setPadding(dp(2), dp(12), 0, 0) }
        panel.addView(modeHint)

        // --------------------------------------------------------- actions
        connectBtn = label("Connect", 15.5f, getColor(R.color.on_accent), bold = true).apply {
            gravity = Gravity.CENTER
            letterSpacing = 0.02f
            background = GradientDrawable().apply {
                orientation = GradientDrawable.Orientation.LEFT_RIGHT
                colors = intArrayOf(cAccent, cAccent2)
                cornerRadius = dp(18).toFloat()
            }
            setOnClickListener { connect() }
        }
        root.addView(connectBtn, LinearLayout.LayoutParams(
            ViewGroup.LayoutParams.MATCH_PARENT, dp(56)
        ).apply { topMargin = dp(22) })

        disconnect = label("Disconnect", 13f, cDim, bold = true).apply {
            gravity = Gravity.CENTER
            letterSpacing = 0.04f
            setPadding(0, dp(15), 0, dp(6))
            setOnClickListener {
                startService(
                    Intent(this@MainActivity, PlaybackService::class.java)
                        .setAction(PlaybackService.ACTION_STOP)
                )
            }
        }
        root.addView(disconnect)

        val scroll = ScrollView(this).apply {
            isFillViewport = true
            setBackgroundColor(cBg)
            addView(root, ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ))
        }

        // Insets go on the scroll container, not the content. Padding on the child
        // scrolls away with the content, which is exactly why the wordmark slid
        // under the status bar once the list moved. clipToPadding keeps content
        // out of the bar area while it scrolls.
        scroll.clipToPadding = true
        scroll.setOnApplyWindowInsetsListener { v, insets ->
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.R) {
                val bars = insets.getInsets(WindowInsets.Type.systemBars())
                v.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            } else {
                @Suppress("DEPRECATION")
                v.setPadding(insets.systemWindowInsetLeft, insets.systemWindowInsetTop,
                             insets.systemWindowInsetRight, insets.systemWindowInsetBottom)
            }
            insets
        }

        setContentView(scroll)

        paintQuality()
        showEmptyServers()

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU &&
            checkSelfPermission(Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED
        ) {
            requestPermissions(arrayOf(Manifest.permission.POST_NOTIFICATIONS), 1)
        }

        scanNetwork()

        // Automation hook: `am start ... --es host <addr> --ei codec 0|1` opens a
        // stream without touching the UI. The service is intentionally not
        // exported, so this is the only way to drive a test from the shell.
        val autoHost = intent?.getStringExtra("host")
        if (!autoHost.isNullOrEmpty()) {
            manual.setText(autoHost)
            if (intent.hasExtra("codec")) codecIndex = intent.getIntExtra("codec", codecIndex)
            if (intent.hasExtra("mode")) modeIndex = intent.getIntExtra("mode", modeIndex)
            if (intent.hasExtra("kbps")) {
                val want = intent.getIntExtra("kbps", 0)
                val idx = qualities.indexOf(want)
                if (idx >= 0) qualityIndex = idx
            }
            paintQuality()
            connect()
        }
    }

    // ---------------------------------------------------------------- render

    private fun render() {
        val state = PlaybackService.state
        val live = state == "connected"
        val busy = state == "connecting" || state == "reconnecting"
        val failed = state == "error"

        core.setLive(live)
        core.setScanning(scanning)
        core.setLevel(PlaybackService.level)

        chip.text = when {
            failed -> "ERROR"
            live -> "LIVE"
            busy -> "LINKING"
            scanning -> "SCANNING"
            else -> "IDLE"
        }
        chip.setTextColor(
            when {
                failed -> cWarn
                live -> cAccent
                busy || scanning -> cAccent2
                else -> cDim
            }
        )
        chip.background = pill(cCardHi, if (live) cAccent else if (failed) cWarn else cStroke)

        stateLabel.text = when {
            failed -> "NO SIGNAL"
            // The transport and codec moved to the stats line: at 0.22 tracking
            // this string was wider than the ring and collided with it.
            live -> "STREAMING"
            busy -> "CONNECTING"
            scanning -> "SEARCHING"
            else -> "STANDBY"
        }
        stateLabel.setTextColor(if (live) cAccent else if (failed) cWarn else cDim)

        val target = PlaybackService.connectedTo
        if (target.isEmpty()) {
            val picked = servers.getOrNull(selected)
            heroTitle.text = picked?.name ?: "No server"
            heroSub.text = picked?.let { "${it.host}:${it.port}" } ?: "scan to begin"
        } else {
            val name = PlaybackService.serverName
            val host = PlaybackService.serverHost
            // Same address twice read as a mistake: the title was falling back to
            // the host when a typed address left the server without a name.
            heroTitle.text = if (name.isNotEmpty() && name != host) name else host
            heroSub.text = "port ${PlaybackService.serverPort}"
        }

        if (live && PlaybackService.bufferMs > 0) {
            // Only values that mean something: the reorder tree is normally empty
            // because the consumer feeds the track directly, so "buffer 0 ms" was
            // a gauge that read zero no matter what.
            val parts = mutableListOf<String>()
            parts += PlaybackService.transport.ifEmpty { "udp" }
            parts += if (PlaybackService.codecName == "direct") {
                "direct"
            } else {
                "opus ${PlaybackService.serverKbps / 1000}k"
            }
            parts += "track ${PlaybackService.bufferMs} ms"
            if (PlaybackService.lostFrames > 0) parts += "lost ${PlaybackService.lostFrames}"
            statsText.text = parts.joinToString(" \u00B7 ")
        } else {
            statsText.text = ""
        }

        val message = PlaybackService.lastError.ifEmpty { OpenWireApp.lastCrash }
        if (message.isNotEmpty()) {
            errorBox.visibility = View.VISIBLE
            errorText.text = message.lineSequence().take(6).joinToString("\n")
        } else {
            errorBox.visibility = View.GONE
        }

        disconnect.alpha = if (live || busy) 1f else 0.35f
        connectBtn.alpha = if (live) 0.55f else 1f
    }

    // --------------------------------------------------------------- actions

    private fun scanNetwork() {
        if (scanning) return
        scanning = true
        scanAction.text = "SCANNING"
        scanAction.setTextColor(cDim)
        Thread {
            val found = Discovery(applicationContext).scan()
            runOnUiThread {
                scanning = false
                scanAction.text = "SCAN"
                scanAction.setTextColor(cAccent)
                servers = found
                selected = if (found.size == 1) 0 else -1
                renderServers()

                // OpenWire starts after the phone as often as before it. A single
                // scan at launch left the app sitting on "no servers" until the
                // user noticed and pressed SCAN by hand, which reads as "it will
                // not connect". Keep looking while the empty list is on screen.
                if (found.isEmpty() && !isFinishing && !isDestroyed) {
                    scanAction.text = "SEARCHING"
                    window.decorView.postDelayed({
                        if (!scanning && !isFinishing && !isDestroyed && servers.isEmpty()) scanNetwork()
                    }, 3000)
                }
            }
        }.start()
    }

    private fun renderServers() {
        serversBox.removeAllViews()
        rows.clear()
        dots.clear()

        if (servers.isEmpty()) {
            showEmptyServers()
            return
        }

        servers.forEachIndexed { index, info ->
            val row = LinearLayout(this).apply {
                orientation = LinearLayout.HORIZONTAL
                gravity = Gravity.CENTER_VERTICAL
                setPadding(dp(14), dp(13), dp(14), dp(13))
                setOnClickListener {
                    selected = index
                    manual.setText("")
                    renderServers()
                }
            }

            val dot = View(this)
            dots.add(dot)
            row.addView(dot, LinearLayout.LayoutParams(dp(9), dp(9)).apply {
                rightMargin = dp(13)
            })

            val texts = LinearLayout(this).apply { orientation = LinearLayout.VERTICAL }
            texts.addView(label(info.name, 14.5f, cMain))
            texts.addView(label("${info.host}:${info.port}", 11f, cDim).apply {
                typeface = Typeface.MONOSPACE
                setPadding(0, dp(2), 0, 0)
            })
            row.addView(texts, LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f))

            row.addView(label(if (info.hasPcm) "pcm" else "opus", 10.5f, cFaint).apply {
                typeface = Typeface.MONOSPACE
            })

            rows.add(row)
            serversBox.addView(row, LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT, ViewGroup.LayoutParams.WRAP_CONTENT
            ).apply { bottomMargin = dp(8) })
        }

        paintRows()
    }

    private fun paintRows() {
        rows.forEachIndexed { index, row ->
            val chosen = index == selected
            row.background = card(16, if (chosen) cCardHi else cCard, if (chosen) cAccent else cStroke)
            val dot = dots.getOrNull(index) ?: return@forEachIndexed
            dot.background = GradientDrawable().apply {
                shape = GradientDrawable.OVAL
                setColor(if (chosen) cAccent else Color.TRANSPARENT)
                setStroke(dp(1.5f).toInt(), if (chosen) cAccent else cStrokeHi)
            }
        }
    }

    private fun showEmptyServers() {
        serversBox.addView(label("Nothing on the network yet.", 13f, cFaint).apply {
            setPadding(dp(2), dp(2), 0, dp(6))
        })
    }

    private fun paintQuality() {
        val direct = codecIndex == 1

        pills.forEachIndexed { i, pillView ->
            val on = i == qualityIndex && !direct
            pillView.alpha = if (direct) 0.4f else 1f
            pillView.setTextColor(if (on) getColor(R.color.on_accent) else cDim)
            pillView.background = GradientDrawable().apply {
                cornerRadius = dp(13).toFloat()
                if (on) {
                    orientation = GradientDrawable.Orientation.LEFT_RIGHT
                    colors = intArrayOf(cAccent, cAccent2)
                } else {
                    setColor(cCard)
                    setStroke(dp(1f).toInt(), cStroke)
                }
            }
        }

        codecPills.forEachIndexed { i, pillView ->
            val on = i == codecIndex
            pillView.setTextColor(if (on) getColor(R.color.on_accent) else cDim)
            pillView.background = GradientDrawable().apply {
                cornerRadius = dp(13).toFloat()
                if (on) {
                    orientation = GradientDrawable.Orientation.LEFT_RIGHT
                    colors = intArrayOf(cAccent, cAccent2)
                } else {
                    setColor(cCard)
                    setStroke(dp(1f).toInt(), cStroke)
                }
            }
        }

        qualityBlock.visibility = if (direct) View.GONE else View.VISIBLE

        val queueMs = if (modeIndex == 0) 60 else 40
        val trackMs = if (modeIndex == 2) 20 else 40
        modeHint.text = modeNames[modeIndex].lowercase() +
            " \u00B7 " + queueMs + " ms queue \u00B7 " + trackMs + " ms track \u00B7 " +
            if (direct) "raw pcm" else qualityNames[qualityIndex] + " kbps opus"

        modePills.forEachIndexed { i, pillView ->
            val on = i == modeIndex
            pillView.setTextColor(if (on) getColor(R.color.on_accent) else cDim)
            pillView.background = GradientDrawable().apply {
                cornerRadius = dp(13).toFloat()
                if (on) {
                    orientation = GradientDrawable.Orientation.LEFT_RIGHT
                    colors = intArrayOf(cAccent, cAccent2)
                } else {
                    setColor(cCard)
                    setStroke(dp(1f).toInt(), cStroke)
                }
            }
        }
    }

    private fun connect() {
        val typed = manual.text.toString().trim()
        val picked = servers.getOrNull(selected)
        val host = if (typed.isNotEmpty()) typed else picked?.host
        if (host.isNullOrEmpty()) {
            heroSub.text = "pick a server first"
            return
        }

        val port = if (typed.isNotEmpty()) 47810 else picked?.port ?: 47810
        val udpPort = if (typed.isNotEmpty()) port + UDP_PORT_OFFSET
                      else picked?.udpPort ?: (port + UDP_PORT_OFFSET)
        val name = if (typed.isNotEmpty()) host else picked?.name ?: host

        // Direct needs a server that advertises pcm; a v1 box only has opus.
        val direct = codecIndex == 1 && (picked == null || picked.hasPcm)

        startForegroundService(
            Intent(this, PlaybackService::class.java).apply {
                action = PlaybackService.ACTION_START
                putExtra(PlaybackService.EXTRA_HOST, host)
                putExtra(PlaybackService.EXTRA_PORT, port)
                putExtra(PlaybackService.EXTRA_UDP_PORT, udpPort)
                putExtra(PlaybackService.EXTRA_KBPS, qualities[qualityIndex])
                putExtra(PlaybackService.EXTRA_CODEC, if (direct) 1 else 0)
                putExtra(PlaybackService.EXTRA_CAN_PCM, picked?.hasPcm ?: true)
        putExtra(PlaybackService.EXTRA_MODE, modeIndex)
                putExtra(PlaybackService.EXTRA_NAME, name)
            }
        )
    }

    // --------------------------------------------------------------- helpers

    private fun label(value: String, size: Float, color: Int, bold: Boolean = false): TextView =
        TextView(this).apply {
            text = value
            textSize = size
            setTextColor(color)
            if (bold) typeface = Typeface.create("sans-serif-medium", Typeface.NORMAL)
        }

    private fun card(radius: Int, fill: Int, strokeColor: Int): GradientDrawable =
        GradientDrawable().apply {
            cornerRadius = dp(radius).toFloat()
            setColor(fill)
            setStroke(dp(1f).toInt(), strokeColor)
        }

    private fun pill(fill: Int, strokeColor: Int): GradientDrawable =
        GradientDrawable().apply {
            cornerRadius = dp(20).toFloat()
            setColor(fill)
            setStroke(dp(1f).toInt(), strokeColor)
        }

    private fun divider(): View = View(this).apply { setBackgroundColor(cStroke) }

    private fun dp(value: Int): Int = (value * resources.displayMetrics.density).toInt()
    private fun dp(value: Float): Float = value * resources.displayMetrics.density

    override fun onResume() {
        super.onResume()
        handler.post(tick)
    }

    override fun onPause() {
        handler.removeCallbacks(tick)
        super.onPause()
    }
}
