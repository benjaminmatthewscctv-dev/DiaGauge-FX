package com.cyberdeck.gaugelink

import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket

/**
 * The display reached over WiFi, straight to the Nano ESP32 inside it (link/gauge_link.ino), which runs a raw console bridge on
 * TCP 47820: send "HELLO,<deck token>\n", then the bytes are relayed to the display's J1 console exactly as over USB. So this speaks
 * the same APC protocol as the USB route (ESC _ <cmd> ESC \) - commands, OBD, live data, and (unlike Bluetooth) enough bandwidth
 * for mirroring and the second screen.
 *
 * This is the "Display WiFi" route: it skips both the contested USB-C port and the Pi. Reach the Nano on the network it joined -
 * gauge-link.local, or its IP when the phone's hotspot doesn't resolve .local names.
 */
object NanoWifi {
    const val PORT = 47820
    val DEFAULT_HOSTS = listOf("gauge-link.local", "gauge-link", "GaugeLink.local")

    private val lock = Any()
    private var sock: Socket? = null
    private var input: BufferedInputStream? = null
    private var out: OutputStream? = null
    @Volatile var host: String? = null; private set

    private const val ESC = 0x1b

    val isOpen: Boolean get() = sock.let { it != null && it.isConnected && !it.isClosed }

    /** Connects and proves the path by asking the display to identify itself. Blocking: run off the main thread. null = ok, else why. */
    fun connect(hosts: List<String>, token: String): String? = synchronized(lock) {
        closeLocked()
        if (token.isBlank()) return "enter the deck token first"
        var last = ""
        for (h in hosts) {
            try {
                val s = Socket(); s.tcpNoDelay = true
                s.connect(InetSocketAddress(h, PORT), 4000); s.soTimeout = 6000
                val i = BufferedInputStream(s.getInputStream()); val o = s.getOutputStream()
                o.write("HELLO,$token\n".toByteArray()); o.flush()
                sock = s; input = i; out = o; host = h
                // A good token just starts bridging (no OK line); a bad one draws "!token" then a close. Confirm end to end with H.
                val id = command("H", 2500, 350)
                if (id != null && id.contains("DiaGauge")) return null
                if (id != null && id.contains("!token")) { closeLocked(); return "the Gauge Link bridge didn't accept that token" }
                closeLocked()
                return "reached the bridge at $h but the display didn't answer - is its J1 cable seated?"
            } catch (e: Exception) {
                last = "$h: ${e.message?.take(40) ?: e.javaClass.simpleName}"
            }
        }
        "couldn't reach the display's WiFi bridge ($last) - is the Nano on this phone's hotspot, and the address right?"
    }

    fun close() = synchronized(lock) { closeLocked() }

    private fun apc(cmd: String): ByteArray {
        val body = cmd.toByteArray(Charsets.ISO_8859_1)
        return byteArrayOf(ESC.toByte(), '_'.code.toByte()) + body + byteArrayOf(ESC.toByte(), '\\'.code.toByte())
    }

    fun command(cmd: String, maxMs: Long = 1500, quietMs: Long = 250): String? = synchronized(lock) {
        val o = out ?: return null
        val i = input ?: return null
        try {
            drain(i)
            o.write(apc(cmd)); o.flush()
            readQuiet(i, maxMs, quietMs).trim()
        } catch (e: Exception) { closeLocked(); null }
    }

    fun sendFrame(jpeg: ByteArray): GaugeLink.FrameResult = synchronized(lock) {
        val t0 = System.currentTimeMillis()
        val o = out ?: return GaugeLink.FrameResult(false, 0, "not connected to the display's WiFi")
        val i = input ?: return GaugeLink.FrameResult(false, 0, "not connected to the display's WiFi")
        try {
            drain(i)
            o.write(apc("J${jpeg.size}")); o.write(jpeg); o.flush()
            val msg = StringBuilder()
            val deadline = t0 + 3000
            while (System.currentTimeMillis() < deadline) {
                val b = i.read()
                if (b < 0) throw java.io.IOException("the bridge closed the connection")
                if (b == '.'.code && msg.isEmpty()) return GaugeLink.FrameResult(true, System.currentTimeMillis() - t0)
                msg.append(b.toChar())
                if (b == '\n'.code) {
                    val r = msg.toString().trim().trimStart('!')
                    if (r.startsWith("link")) closeLocked()
                    return GaugeLink.FrameResult(false, System.currentTimeMillis() - t0, r)
                }
            }
            GaugeLink.FrameResult(false, System.currentTimeMillis() - t0, "no acknowledgement")
        } catch (e: Exception) {
            closeLocked()
            GaugeLink.FrameResult(false, System.currentTimeMillis() - t0, "WiFi: ${e.message?.take(50) ?: "connection lost"}")
        }
    }

    private fun closeLocked() {
        runCatching { sock?.close() }
        sock = null; input = null; out = null; host = null
    }

    /** Drop anything still waiting (a late reply) so it can't be read as this command's answer. */
    private fun drain(i: BufferedInputStream) { while (i.available() > 0 && i.read() >= 0) { /* discard */ } }

    private fun readQuiet(i: BufferedInputStream, maxMs: Long, quietMs: Long): String {
        val out = ByteArrayOutputStream()
        val t0 = System.currentTimeMillis()
        var last = t0
        while (System.currentTimeMillis() - t0 < maxMs) {
            if (i.available() > 0) { out.write(i.read()); last = System.currentTimeMillis() }
            else if (out.size() > 0 && System.currentTimeMillis() - last > quietMs) break
            else Thread.sleep(10)
        }
        return out.toString(Charsets.ISO_8859_1.name())
    }
}
