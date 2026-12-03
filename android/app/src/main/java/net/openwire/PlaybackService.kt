package net.openwire

import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.net.wifi.WifiManager
import android.os.Build
import android.os.IBinder
import android.os.PowerManager
import android.util.Log

/**
 * Holds the socket and the audio path while the screen is off.
 * mediaPlayback type keeps Android from freezing us mid-stream.
 *
 * Nothing in here is allowed to throw out of onStartCommand: an exception there
 * is an instant process death with no message, which is what "it crashes and
 * closes when I connect" looked like. Failures land in [lastError] and the UI
 * shows them.
 */
class PlaybackService : Service() {

    companion object {
        const val ACTION_START = "net.openwire.action.START"
        const val ACTION_STOP = "net.openwire.action.STOP"
        const val EXTRA_HOST = "host"
        const val EXTRA_PORT = "port"
        const val EXTRA_UDP_PORT = "udpPort"
        const val EXTRA_KBPS = "kbps"
        const val EXTRA_CODEC = "codec"
        const val EXTRA_CAN_PCM = "canPcm"
        const val EXTRA_NAME = "name"
    const val EXTRA_MODE = "mode"

        private const val CHANNEL_ID = "openwire.playback"
        private const val NOTIFICATION_ID = 41

        @Volatile var state: String = "idle"
            private set

        @Volatile var connectedTo: String = ""
            private set

        /** Identity of the current stream, for the hero readout. */
        @Volatile var serverName: String = ""
            private set
        @Volatile var serverHost: String = ""
            private set
        @Volatile var serverPort: Int = 0
            private set
        @Volatile var serverKbps: Int = 0
            private set

        @Volatile var level: Float = 0f
            private set

        /** "udp" or "tcp" once connected. */
        @Volatile var transport: String = ""
            private set

        /** "opus" or "direct" - what is actually being decoded. */
        @Volatile var codecName: String = ""
            private set

        /** Frames the jitter buffer is holding. */
        @Volatile var bufferedFrames: Int = 0
            private set

        @Volatile var lostFrames: Long = 0
            private set

        @Volatile var bufferMs: Int = 0
            private set

        /** Last failure, shown in the app instead of a silent exit. */
        @Volatile var lastError: String = ""
            private set

        fun clearError() {
            lastError = ""
        }
    }

    private var player: OpusPlayer? = null
    private var client: StreamClient? = null
    private var jitter: JitterBuffer? = null
    private var wakeLock: PowerManager.WakeLock? = null
    private var wifiLock: WifiManager.WifiLock? = null

    /** False once the stream is torn down, so a pending stall probe stays quiet. */
    @Volatile private var streaming = false

    /**
     * Bumped on every start(). Threads from an older stream check this and exit:
     * without it, a codec fallback left the previous stats thread alive forever,
     * logging a dead buffer's counters.
     */
    private val generation = java.util.concurrent.atomic.AtomicInteger(0)

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onCreate() {
        super.onCreate()
        val manager = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            val channel = NotificationChannel(
                CHANNEL_ID, "Playback", NotificationManager.IMPORTANCE_LOW
            )
            channel.setShowBadge(false)
            manager.createNotificationChannel(channel)
        }
    }

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        // A restart with no intent means the system killed us; nothing to resume.
        if (intent == null) {
            stopSelf()
            return START_NOT_STICKY
        }

        when (intent.action) {
            ACTION_STOP -> {
                shutdown()
                return START_NOT_STICKY
            }

            ACTION_START -> {
                val host = intent.getStringExtra(EXTRA_HOST)
                if (host.isNullOrEmpty()) {
                    stopSelf()
                    return START_NOT_STICKY
                }
                val tcpPort = intent.getIntExtra(EXTRA_PORT, 47810)
                try {
                    start(
                        host = host,
                        tcpPort = tcpPort,
                        udpPort = intent.getIntExtra(EXTRA_UDP_PORT, tcpPort + UDP_PORT_OFFSET),
                        kbps = intent.getIntExtra(EXTRA_KBPS, 256000),
                        codec = intent.getIntExtra(EXTRA_CODEC, -1),
                        canPcm = intent.getBooleanExtra(EXTRA_CAN_PCM, true),
                        name = intent.getStringExtra(EXTRA_NAME) ?: host,
                        mode = intent.getIntExtra(EXTRA_MODE, 0)
                    )
                } catch (t: Throwable) {
                    fail(t)
                }
            }
        }
        return START_STICKY
    }

    private fun fail(t: Throwable) {
        lastError = t.javaClass.simpleName + ": " + (t.message ?: "no message")
        state = "error"
        teardown()
        try {
            stopForeground(STOP_FOREGROUND_REMOVE)
        } catch (_: Throwable) {
        }
        stopSelf()
    }

    private fun start(host: String, tcpPort: Int, udpPort: Int, kbps: Int, codec: Int,
                      name: String, canPcm: Boolean = true, mode: Int = 0) {
        teardown()
        val gen = generation.incrementAndGet()
        lastError = ""

        // Mode is the latency/robustness trade, and it only moves one number:
        // how deep the queue is allowed to sit. The track buffer has a hard
        // floor of two frames - one frame (20 ms) underruns on this output and
        // the stream falls apart end to end, which is what game mode did.
        // Game also pins the queue: it never grows, so it stays sharp and pays
        // for it with crackle on music.
        val queueFrames = when (mode) {
            2 -> 2      // game  - 40 ms, pinned
            1 -> 2      // video - 40 ms, may grow
            else -> 3   // music - 60 ms, may grow
        }
        val growFrames = if (mode == 2) 0 else 2

        // -1 = let the app choose. No Opus decoder on this device? Take the raw
        // path, which needs no decoder at all.
        val wantPcm = when {
            codec == 1 -> true
            // Opus was asked for but this device cannot decode it: raw is the only
            // path that produces sound instead of a visible error.
            codec == 0 -> canPcm && !OpusPlayer.hasOpusDecoder()
            else -> !OpusPlayer.hasOpusDecoder()
        }

        connectedTo = "$name \u00B7 $host:$tcpPort \u00B7 " +
            if (wantPcm) "direct" else "${kbps / 1000} kbps"
        serverName = name
        serverHost = host
        serverPort = tcpPort
        serverKbps = kbps
        state = "connecting"
        transport = ""
        codecName = if (wantPcm) "direct" else "opus"
        startForegroundCompat(connectedTo)

        val power = getSystemService(Context.POWER_SERVICE) as PowerManager
        wakeLock = power.newWakeLock(PowerManager.PARTIAL_WAKE_LOCK, "openwire:playback").apply {
            setReferenceCounted(false)
            acquire(6 * 60 * 60 * 1000L)
        }

        // Wi-Fi power save parks the radio between packets, and one park is
        // several frames of audio. WIFI_MODE_FULL_HIGH_PERF has been a no-op
        // since Android 10, so the low-latency lock is the one that matters.
        try {
            val wifi = applicationContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
            val mode = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                WifiManager.WIFI_MODE_FULL_LOW_LATENCY
            } else {
                @Suppress("DEPRECATION")
                WifiManager.WIFI_MODE_FULL_HIGH_PERF
            }
            wifiLock = wifi.createWifiLock(mode, "openwire:stream").apply {
                setReferenceCounted(false)
                acquire()
            }
        } catch (_: Throwable) {
        }

        val audio = OpusPlayer(direct = wantPcm, context = applicationContext)
        audio.start()
        player = audio
        bufferMs = audio.bufferMs
        codecName = if (audio.decoding) "opus" else "direct"

        // The callback needs the buffer it belongs to for the stats readout;
        // a local var keeps that from being a self-referencing initialiser.
        var buffer: JitterBuffer? = null
        val handler: (ByteArray?) -> Unit = { frame ->
            audio.push(frame)
            level = audio.level
            buffer?.let {
                lostFrames = it.lost
                bufferedFrames = it.held()
            }
        }
        val jb = JitterBuffer(onFrame = handler, targetFrames = queueFrames, maxExtraFrames = growFrames)
        buffer = jb
        jitter = jb
        jb.start()

        val net = StreamClient(
            host = host,
            tcpPort = tcpPort,
            udpPort = udpPort,
            kbps = if (wantPcm) 256000 else kbps,
            codec = if (wantPcm) 1 else 0,
            jitter = jb,
            onTcpFrame = { frame ->
                // TCP is already ordered: decode straight through.
                audio.push(frame)
                level = audio.level
            },
            onState = { s -> state = s },
            onTransport = { t -> transport = t }
        )
        net.start()
        client = net
        streaming = true

        // Loss has to be measured, not inferred, and the UI can be scrolled out
        // of view. Five-second counters go to logcat.
        Thread({
            while (streaming && generation.get() == gen) {
                try {
                    Thread.sleep(5000)
                } catch (_: InterruptedException) {
                    return@Thread
                }
                if (!streaming || generation.get() != gen) return@Thread
                Log.i("OpenWire", "stats rx=${jb.received} lost=${jb.lost} " +
                    "held=${jb.held()} track=${audio.bufferMs}ms " +
                    "level=${audio.level} bytes=${audio.produced} " +
                    "late=${jb.late} trim=${jb.trimmed} " +
                    "hole=${jb.concealed} starve=${jb.starved} pop=${jb.popped}")
            }
        }, "openwire-stats").start()

        // A decoder that is queued frames but produces no PCM is not decoding.
        // That is what "Opus has no sound" looks like: no exception, no audio.
        // Probe once, then take the raw tier instead of leaving the user silent.
        if (!wantPcm && canPcm) {
            val probe = audio
            Thread({
                try {
                    Thread.sleep(4000)
                } catch (_: InterruptedException) {
                    return@Thread
                }
                if (!streaming || generation.get() != gen) return@Thread
                Log.i("OpenWire", "opus probe fed=${probe.fed} bytes=${probe.produced} " +
                    "peak=${probe.peak} stalled=${probe.stalled()}")
                if (!probe.stalled()) return@Thread
                if (probe.produced == 0L) {
                    lastError = "opus decoded nothing - switched to direct"
                } else {
                    lastError = "opus decoded silence - switched to direct"
                }
                start(host, tcpPort, udpPort, kbps, 1, name, canPcm = false, mode = mode)
            }, "openwire-probe").start()
        }
    }

    private fun startForegroundCompat(text: String) {
        val open = PendingIntent.getActivity(
            this, 0, Intent(this, MainActivity::class.java),
            PendingIntent.FLAG_IMMUTABLE or PendingIntent.FLAG_UPDATE_CURRENT
        )

        val builder = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O) {
            Notification.Builder(this, CHANNEL_ID)
        } else {
            @Suppress("DEPRECATION")
            Notification.Builder(this)
        }

        val notification = builder
            .setContentTitle("OpenWire")
            .setContentText(text)
            .setSmallIcon(android.R.drawable.ic_media_play)
            .setOngoing(true)
            .setContentIntent(open)
            .build()

        if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
            startForeground(
                NOTIFICATION_ID, notification,
                ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PLAYBACK
            )
        } else {
            startForeground(NOTIFICATION_ID, notification)
        }
    }

    private fun teardown() {
        streaming = false
        client?.stop()
        client = null
        jitter?.stop()
        jitter = null
        player?.stop()
        player = null
        level = 0f
        transport = ""
        bufferedFrames = 0
        lostFrames = 0
        bufferMs = 0
        wakeLock?.let { if (it.isHeld) it.release() }
        wakeLock = null
        wifiLock?.let { if (it.isHeld) it.release() }
        wifiLock = null
    }

    private fun shutdown() {
        teardown()
        state = "idle"
        connectedTo = ""
        codecName = ""
        serverName = ""
        serverHost = ""
        serverPort = 0
        serverKbps = 0
        stopForeground(STOP_FOREGROUND_REMOVE)
        stopSelf()
    }

    override fun onDestroy() {
        teardown()
        state = "idle"
        super.onDestroy()
    }
}
