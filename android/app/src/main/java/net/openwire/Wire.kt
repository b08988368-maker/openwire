package net.openwire

import android.content.Context
import android.net.wifi.WifiManager
import android.os.SystemClock
import java.io.BufferedInputStream
import java.io.DataInputStream
import java.io.IOException
import java.net.DatagramPacket
import java.net.DatagramSocket
import java.net.InetAddress
import java.net.InetSocketAddress
import java.net.MulticastSocket
import java.net.NetworkInterface
import java.net.Socket
import java.net.SocketTimeoutException
import java.util.TreeMap

const val DISCOVERY_PORT = 47811
const val GROUP_ADDRESS = "239.255.42.99"
const val SAMPLE_RATE = 48000
const val CHANNELS = 2
const val FRAME_MS = 20
const val UDP_PORT_OFFSET = 2

/** Hard floor on the jitter buffer ceiling, in frames. 25 = 500 ms. */

data class ServerInfo(
    val name: String,
    val host: String,
    val port: Int,
    val rate: Int,
    val channels: Int,
    /** Bitmap of what the server can encode: bit 0 opus, bit 1 raw pcm. */
    val codecs: Int = 1,
    val udpPort: Int = port + UDP_PORT_OFFSET
) {
    val hasPcm: Boolean get() = (codecs and 2) != 0
}

/**
 * Multicast probe. Needs a MulticastLock or the kernel drops the packets on Wi-Fi.
 * Accepts both the v1 line (5 fields, TCP only) and the v2 line (6 fields, UDP port).
 */
class Discovery(private val appContext: Context) {

    fun scan(timeoutMs: Int = 1500): List<ServerInfo> {
        val wifi = appContext.getSystemService(Context.WIFI_SERVICE) as WifiManager
        val lock = wifi.createMulticastLock("openwire")
        lock.setReferenceCounted(false)
        lock.acquire()

        val found = LinkedHashMap<String, ServerInfo>()
        var socket: MulticastSocket? = null
        try {
            val sock = MulticastSocket(DISCOVERY_PORT)
            socket = sock
            sock.soTimeout = 400
            sock.broadcast = true
            try {
                sock.joinGroup(InetAddress.getByName(GROUP_ADDRESS))
            } catch (_: IOException) {
                // No IGMP: the broadcast probe below still reaches the server.
            }

            val query = "OWIRE1?".toByteArray(Charsets.US_ASCII)

            // Multicast first, then every subnet broadcast. A home router that
            // filters IGMP between clients - or a VPN that pulls the default
            // route off the LAN - kills multicast but never kills broadcast.
            val targets = ArrayList<InetAddress>()
            try {
                targets.add(InetAddress.getByName(GROUP_ADDRESS))
            } catch (_: IOException) {
            }
            targets.addAll(broadcastTargets())

            for (target in targets) {
                repeat(2) {
                    try {
                        sock.send(DatagramPacket(query, query.size, target, DISCOVERY_PORT))
                    } catch (_: IOException) {
                    }
                }
            }

            val buffer = ByteArray(256)
            val deadline = System.currentTimeMillis() + timeoutMs
            while (System.currentTimeMillis() < deadline) {
                val packet = DatagramPacket(buffer, buffer.size)
                try {
                    sock.receive(packet)
                } catch (_: SocketTimeoutException) {
                    continue
                }
                val line = String(packet.data, 0, packet.length, Charsets.US_ASCII).trim()
                val parts = line.split(' ')
                if (parts.size < 5) continue
                if (parts[0] != "OWIRE2" && parts[0] != "OWIRE1") continue

                val host = packet.address?.hostAddress ?: continue
                val tcpPort = parts[2].toIntOrNull() ?: continue
                val udpPort = if (parts.size >= 6) parts[5].toIntOrNull() ?: (tcpPort + UDP_PORT_OFFSET)
                              else tcpPort + UDP_PORT_OFFSET

                val info = ServerInfo(
                    name = parts[1],
                    host = host,
                    port = tcpPort,
                    rate = parts[3].toIntOrNull() ?: SAMPLE_RATE,
                    channels = parts[4].toIntOrNull() ?: CHANNELS,
                    codecs = if (parts.size >= 7) parts[6].toIntOrNull() ?: 1 else 1,
                    udpPort = udpPort
                )
                found["$host:$tcpPort"] = info
            }
        } catch (_: IOException) {
            // No Wi-Fi, AP isolation, or multicast blocked: caller falls back to manual IP.
        } finally {
            try {
                socket?.close()
            } catch (_: IOException) {
            }
            if (lock.isHeld) lock.release()
        }
        return found.values.toList()
    }

    /**
     * Every subnet broadcast this device can reach, plus the limited broadcast.
     * Derived from the interface addresses so it works on any prefix, not only
     * the /24 that home routers happen to use.
     */
    private fun broadcastTargets(): List<InetAddress> {
        val out = ArrayList<InetAddress>()
        try {
            for (nif in NetworkInterface.getNetworkInterfaces()) {
                if (!nif.isUp || nif.isLoopback) continue
                for (address in nif.interfaceAddresses) {
                    val b = address.broadcast ?: continue
                    if (!out.contains(b)) out.add(b)
                }
            }
        } catch (_: Exception) {
        }
        try {
            val limited = InetAddress.getByName("255.255.255.255")
            if (!out.contains(limited)) out.add(limited)
        } catch (_: Exception) {
        }
        return out
    }
}

/**
 * Reorder buffer between the network and the speaker.
 *
 * Packets arrive out of order or late on UDP. This holds `target` frames so a
 * short network stall is absorbed instead of heard, then plays in strict
 * sequence order. A frame that never arrived is reported as null so the player
 * writes silence: that keeps the audio clock exact instead of stuttering.
 */
class JitterBuffer(
    private val frameMs: Int = FRAME_MS,
    private val targetFrames: Int = 2,
    private val maxExtraFrames: Int = 2,
    private val onFrame: (ByteArray?) -> Unit
) {
    private val lock = Object()
    private val frames = TreeMap<Long, ByteArray>()

    @Volatile private var running = true
    private var thread: Thread? = null

    private var nextSeq = -1L
    private var wrapBase = 0L
    private var lastRaw = -1L
    private var startupUntil = 0L
    private var lastStartupTrim = 0L
    private var sinceGap = 0
    private var last: ByteArray? = null

    /** Frames held before playback starts. Set by the latency mode. */
    @Volatile var target = targetFrames
        private set

    @Volatile var lost = 0L
        private set

    @Volatile var received = 0L
        private set

    // Where the audio actually goes. Without these the only visible number was
    // `lost`, which cannot tell a hole from a trim from a late packet.
    @Volatile var late = 0L
        private set
    @Volatile var trimmed = 0L
        private set
    @Volatile var concealed = 0L
        private set
    @Volatile var starved = 0L
        private set
    @Volatile var popped = 0L
        private set


    /** Frames currently waiting to play. */
    fun held(): Int = synchronized(lock) { frames.size }

    fun start() {
        thread = Thread({ run() }, "openwire-jb").also {
            it.priority = Thread.MAX_PRIORITY
            it.start()
        }
    }

    fun stop() {
        running = false
        synchronized(lock) { lock.notifyAll() }
        thread?.interrupt()
        thread = null
    }

    fun push(rawSeq: Int, data: ByteArray) {
        synchronized(lock) {
            val seq = unwrap(rawSeq)
            received++
            if (nextSeq < 0) nextSeq = seq
            if (seq < nextSeq) { late++; return }  // late: the listener already moved on
            if (frames.containsKey(seq)) return     // duplicate
            frames[seq] = data

            // Opening burst drain, see run(). Only runs for the first couple of
            // seconds of playback, so the only audio it removes is the part the
            // listener has not heard yet.
            if (startupUntil > 0L) {
                val now = SystemClock.elapsedRealtime()
                if (now < startupUntil && frames.size > target &&
                    now - lastStartupTrim > 80
                ) {
                    val k = frames.firstKey()
                    frames.remove(k)
                    nextSeq = k + 1
                    lost++
                    trimmed++
                    lastStartupTrim = now
                }
            }

            // Nothing is dropped here. Every correction in this buffer is a cut
            // in the waveform, and a cut is what a listener hears on music: the
            // ceiling trim fired 30 times in 90 s on this link, each one removing
            // up to 140 ms at once. The queue is allowed to sit wherever the link
            // puts it. Only a pathological overflow is cleared, and by then the
            // stream has stalled, not jittered.
            val ceiling = 75  // 1.5 s
            if (frames.size > ceiling) {
                var drop = frames.size - target
                while (drop > 0 && frames.isNotEmpty()) {
                    val k = frames.firstKey()
                    frames.remove(k)
                    nextSeq = k + 1
                    lost++
                    trimmed++
                    drop--
                }
            }
            lock.notifyAll()
        }
    }

    /** Widen the buffer when the link proves it needs it, give it back when it does not. */
    fun noteGap() {
        sinceGap = 0
        if (target < targetFrames + maxExtraFrames) target++
    }

    /** One good frame. After 3 s clean, hand a millisecond of latency back. */
    private fun decay() {
        sinceGap++
        if (sinceGap > 150 && target > targetFrames) {
            target--
            sinceGap = 0
        }
    }

    private fun unwrap(raw: Int): Long {
        val r = raw.toLong() and 0xFFFFFFFFL
        if (lastRaw >= 0) {
            val prev = lastRaw
            if (prev > 0x80000000L && r < 0x40000000L) wrapBase += 0x100000000L
            else if (prev < 0x40000000L && r > 0x80000000L) wrapBase -= 0x100000000L
        }
        lastRaw = r
        return wrapBase + r
    }

    private fun run() {
        var playing = false
        while (running) {
            var out: ByteArray? = null
            var idle = false

            synchronized(lock) {
                if (!playing) {
                    if (frames.size < target) {
                        try {
                            lock.wait(40)
                        } catch (_: InterruptedException) {
                            return
                        }
                        idle = true
                    } else {
                        playing = true
                        // The opening burst after the handshake can land far
                        // deeper than target, and because playback consumes
                        // exactly what arrives, that depth is kept for the whole
                        // session - 480 ms in one measured run. Draining it while
                        // the stream is still opening costs nothing; doing it
                        // mid-song is the cut a listener hears.
                        startupUntil = SystemClock.elapsedRealtime() + 2500
                    }
                }

                if (playing) {
                    val key = frames.keys.firstOrNull()
                    if (key == null) {
                        // Starved between bursts. A 20 ms hole of silence is heard
                        // as a grain on music, so hold the last frame instead: the
                        // track clock still advances by exactly one frame, and a
                        // repeated block is far less audible than a gap.
                        out = last
                        starved++
                    } else if (key <= nextSeq) {
                        out = frames.remove(key)
                        nextSeq = key + 1
                        last = out
                        popped++
                        decay()
                    } else {
                        // A hole. Never jump forward: skipping deletes real time
                        // from the stream, so the track drains ahead of the
                        // network and underruns.
                        val missing = key - nextSeq
                        lost += 1
                        concealed++
                        noteGap()
                        if (missing > 4) {
                            // Too wide to conceal: the sender really did skip.
                            lost += missing - 1
                            nextSeq = key + 1
                            out = frames.remove(key)
                            last = out
                        } else {
                            nextSeq++
                            // Concealment: repeat the last good frame instead of
                            // writing a 20 ms hole. Over A2DP a gap is a click;
                            // one repeated block is nearly inaudible.
                            out = last
                        }
                    }
                }
            }

            if (idle) continue

            // AudioTrack.write blocks once its buffer is full, and that blocking
            // is what paces this loop: no wall-clock timer, no drift. A null frame
            // writes silence, which also takes exactly frameMs of track time, so
            // there is nothing to sleep for here.
            //
            // Nothing is ever cut out of a frame here. Trimming a few bytes off
            // every frame to drain the queue splices the waveform 50 times a
            // second, which is heard as a buzz - the queue is controlled at the
            // ceiling instead, where one dropped frame is a skip and not a tone.
            onFrame(out)
        }
    }
}

/**
 * UDP stream: handshake, then datagrams straight into the jitter buffer.
 * Falls back to TCP automatically if no ack comes back (UDP blocked, old server).
 */
class StreamClient(
    private val host: String,
    private val tcpPort: Int,
    private val udpPort: Int,
    private val kbps: Int,
    private val codec: Int,
    private val jitter: JitterBuffer,
    private val onTcpFrame: (ByteArray?) -> Unit,
    private val onState: (String) -> Unit,
    private val onTransport: (String) -> Unit
) {
    @Volatile private var running = true
    @Volatile private var socket: DatagramSocket? = null
    @Volatile private var tcp: Socket? = null
    private var worker: Thread? = null

    fun start() {
        worker = Thread({ loop() }, "openwire-net").also { it.start() }
    }

    fun stop() {
        running = false
        try {
            socket?.close()
        } catch (_: IOException) {
        }
        try {
            tcp?.close()
        } catch (_: IOException) {
        }
        worker?.interrupt()
    }

    private fun loop() {
        // The receive path is the one that decides how much buffer the queue
        // needs: a socket read that loses the CPU to a background service is a
        // late packet, and late packets are why the queue had to sit 80 ms deep.
        android.os.Process.setThreadPriority(android.os.Process.THREAD_PRIORITY_URGENT_AUDIO)
        var backoff = 400L
        while (running) {
            var connected = false

            try {
                connected = runUdp()
            } catch (_: Exception) {
                connected = false
            }
            if (!running) return

            if (!connected) {
                // UDP handshake never landed: blocked port, or an older server.
                onState("connecting")
                try {
                    connected = runTcp()
                } catch (_: Exception) {
                    connected = false
                }
                if (!running) return
            }

            backoff = if (connected) 400L else (backoff * 2).coerceAtMost(5000L)
            onState("reconnecting")
            try {
                Thread.sleep(backoff)
            } catch (_: InterruptedException) {
                return
            }
        }
        onState("idle")
    }

    // ---------------------------------------------------------------- udp

    private fun runUdp(): Boolean {
        val s = DatagramSocket()
        socket = s
        s.soTimeout = 600
        // Absorb a Wi-Fi burst at the kernel instead of dropping datagrams while
        // the receive loop is still awake. 1.5 Mbps of PCM is 50 pkt/s; a 40 ms
        // radio stall delivers two at once.
        try {
            s.receiveBufferSize = 512 * 1024
        } catch (_: Exception) {
        }

        val server = InetSocketAddress(InetAddress.getByName(host), udpPort)
        val hs = handshake()

        var acked = false
        for (attempt in 0 until 5) {
            if (!running) throw IOException("stopped")
            s.send(DatagramPacket(hs, hs.size, server))
            val ack = ByteArray(16)
            try {
                s.receive(DatagramPacket(ack, ack.size))
                if (String(ack, 0, 8, Charsets.US_ASCII) == "OWIRE2OK") {
                    acked = true
                    break
                }
            } catch (_: SocketTimeoutException) {
                // retry
            }
        }
        if (!acked) return false

        onTransport("udp")
        onState("connected")

        // Keepalive: the server drops a client it has not heard from in 6 s.
        val pinger = Thread({
            val ping = "PING".toByteArray(Charsets.US_ASCII)
            while (running && socket === s) {
                try {
                    s.send(DatagramPacket(ping, ping.size, server))
                } catch (_: Exception) {
                    return@Thread
                }
                try {
                    Thread.sleep(2000)
                } catch (_: InterruptedException) {
                    return@Thread
                }
            }
        }, "openwire-ping")
        pinger.isDaemon = true
        pinger.start()

        val buffer = ByteArray(8192)
        var lastPacket = System.currentTimeMillis()
        while (running) {
            val packet = DatagramPacket(buffer, buffer.size)
            try {
                s.receive(packet)
            } catch (_: SocketTimeoutException) {
                // No data for 1.5 s means the sender is gone. Without this the
                // UI sits on "connected" forever while the phone plays nothing.
                if (System.currentTimeMillis() - lastPacket > 1500) break
                continue
            }
            lastPacket = System.currentTimeMillis()
            if (packet.length < 12) continue

            val seq = read32(buffer, 0)
            val len = read16(buffer, 8)
            if (len <= 0 || len > packet.length - 12) continue

            val payload = ByteArray(len)
            System.arraycopy(buffer, 12, payload, 0, len)
            jitter.push(seq, payload)
        }
        s.close()
        return true
    }

    // ---------------------------------------------------------------- tcp

    private fun runTcp(): Boolean {
        val s = Socket()
        s.tcpNoDelay = true
        s.receiveBufferSize = 256 * 1024
        s.connect(InetSocketAddress(host, tcpPort), 4000)
        tcp = s
        onTransport("tcp")
        onState("connected")

        val out = s.getOutputStream()
        out.write(handshake())
        out.flush()

        val input = DataInputStream(BufferedInputStream(s.getInputStream(), 32 * 1024))
        val ack = ByteArray(16)
        input.readFully(ack)
        if (String(ack, 0, 8, Charsets.US_ASCII) != "OWIRE2OK") {
            throw IOException("bad ack")
        }

        val header = ByteArray(12)
        while (running) {
            input.readFully(header)
            val length = read16(header, 8)
            if (length <= 0 || length > 8192) throw IOException("bad frame $length")
            val payload = ByteArray(length)
            input.readFully(payload)
            onTcpFrame(payload)
        }
        return true
    }

    // ---------------------------------------------------------------- shared

    private fun handshake(): ByteArray {
        val b = ByteArray(24)
        "OWIRE2".toByteArray(Charsets.US_ASCII).copyInto(b, 0)
        b[8] = 0
        b[9] = 2                                   // version 2, big endian
        b[10] = codec.toByte()                     // 0 = opus, 1 = pcm s16le
        b[11] = CHANNELS.toByte()
        put32(b, 12, SAMPLE_RATE)
        put32(b, 16, kbps)
        put16(b, 20, FRAME_MS)
        return b
    }

    private fun read16(b: ByteArray, at: Int): Int =
        ((b[at].toInt() and 0xFF) shl 8) or (b[at + 1].toInt() and 0xFF)

    private fun read32(b: ByteArray, at: Int): Int =
        ((b[at].toInt() and 0xFF) shl 24) or
        ((b[at + 1].toInt() and 0xFF) shl 16) or
        ((b[at + 2].toInt() and 0xFF) shl 8) or
        (b[at + 3].toInt() and 0xFF)

    private fun put16(b: ByteArray, at: Int, v: Int) {
        b[at] = (v ushr 8).toByte()
        b[at + 1] = v.toByte()
    }

    private fun put32(b: ByteArray, at: Int, v: Int) {
        b[at] = (v ushr 24).toByte()
        b[at + 1] = (v ushr 16).toByte()
        b[at + 2] = (v ushr 8).toByte()
        b[at + 3] = v.toByte()
    }
}
