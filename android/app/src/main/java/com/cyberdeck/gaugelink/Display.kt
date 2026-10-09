package com.cyberdeck.gaugelink

import java.io.BufferedInputStream
import java.io.IOException
import java.io.OutputStream
import java.net.InetSocketAddress
import java.net.Socket

/**
 * Where pictures and commands go. Normally the display is the Pi's second screen and sits on deckhub's USB; the app can take it over
 * from there (the Deckhub route) or drive it directly when it is plugged into this phone (the USB route). Everything that shows
 * something - mirroring, the second screen, photos, text cards, display controls, notifications - goes through here, so both routes
 * behave the same. Firmware updates stay USB-only.
 */
object Display {
    // USB cable, the gauge on deckhub (the Pi) over WiFi, the display's own Nano bridge over WiFi, or that same bridge over Bluetooth.
    enum class Route { USB, DECKHUB, WIFI, BLE }

    @Volatile var route = Route.USB

    /** Pictures (mirroring, the second screen, photos, cards) have the bandwidth on every route except Bluetooth. */
    val pictures: Boolean get() = route != Route.BLE

    val isOpen: Boolean get() = when (route) {
        Route.USB -> GaugeLink.isOpen
        Route.DECKHUB -> Deckhub.isOpen
        Route.WIFI -> NanoWifi.isOpen
        Route.BLE -> BleLink.isOpen
    }

    fun sendFrame(jpeg: ByteArray): GaugeLink.FrameResult = when (route) {
        Route.USB -> GaugeLink.sendFrame(jpeg)
        Route.DECKHUB -> Deckhub.sendFrame(jpeg)
        Route.WIFI -> NanoWifi.sendFrame(jpeg)
        Route.BLE -> BleLink.sendFrame(jpeg)
    }

    fun command(cmd: String, maxMs: Long = 1500, quietMs: Long = 250): String? = when (route) {
        Route.USB -> GaugeLink.command(cmd, maxMs, quietMs)
        Route.DECKHUB -> Deckhub.command(cmd)
        Route.WIFI -> NanoWifi.command(cmd, maxMs, quietMs)
        Route.BLE -> BleLink.command(cmd, maxMs, quietMs)
    }
}

/**
 * The display on deckhub, through its gauge-display service (TCP 47830):
 *   HELLO,<deck token>\n        -> OK gauge-display <version>        (the gauge is ours; the Pi's desktop pauses)
 *   F<len>\n + JPEG             -> .  when it is on the gauge, !<reason> otherwise
 *   C<command>\n                -> the gauge's reply, one line
 *   R\n / closing the socket    -> the Pi's desktop gets the gauge back
 * Reached as "deckhub" (Tailscale or the deck's WiFi), deckhub.local, or its Tailscale address.
 */
object Deckhub {
    const val PORT = 47830
    val DEFAULT_HOSTS = listOf("deckhub", "deckhub.local", "100.100.233.56")

    private val lock = Any()
    private var sock: Socket? = null
    private var input: BufferedInputStream? = null
    private var out: OutputStream? = null
    @Volatile var host: String? = null; private set

    val isOpen: Boolean get() = sock.let { it != null && it.isConnected && !it.isClosed }

    /** Takes the gauge. Blocking: run it off the main thread. null = done, otherwise what went wrong, in words a user can act on. */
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
                val reply = readLine(i)
                if (reply != null && reply.startsWith("OK")) { sock = s; input = i; out = o; host = h; return null }
                runCatching { s.close() }
                return if (reply == "!token") "deckhub did not accept that token" else "deckhub answered: ${reply ?: "nothing"}"
            } catch (e: Exception) {
                last = "$h: ${e.message?.take(40) ?: e.javaClass.simpleName}"
            }
        }
        "could not reach deckhub ($last) - is this phone on the deck's WiFi or Tailscale?"
    }

    /** Gives the gauge back to the Pi's desktop. */
    fun release() = synchronized(lock) {
        runCatching { out?.write("R\n".toByteArray()); out?.flush() }
        closeLocked()
    }

    fun sendFrame(jpeg: ByteArray): GaugeLink.FrameResult = synchronized(lock) {
        val t0 = System.currentTimeMillis()
        val o = out ?: return GaugeLink.FrameResult(false, 0, "not connected to deckhub")
        try {
            o.write("F${jpeg.size}\n".toByteArray()); o.write(jpeg); o.flush()
            val r = readLine(input!!) ?: throw IOException("deckhub closed the connection")
            if (r == ".") GaugeLink.FrameResult(true, System.currentTimeMillis() - t0)
            else {
                if (r.startsWith("!link")) closeLocked()                    // another device took the gauge
                GaugeLink.FrameResult(false, System.currentTimeMillis() - t0, r.trimStart('!'))
            }
        } catch (e: Exception) {
            closeLocked()
            GaugeLink.FrameResult(false, System.currentTimeMillis() - t0, "deckhub: ${e.message?.take(50) ?: "connection lost"}")
        }
    }

    fun command(cmd: String): String? = synchronized(lock) {
        val o = out ?: return null
        try {
            o.write("C$cmd\n".toByteArray()); o.flush()
            readLine(input!!)?.replace(" | ", "\n")
        } catch (e: Exception) { closeLocked(); null }
    }

    private fun closeLocked() {
        runCatching { sock?.close() }
        sock = null; input = null; out = null; host = null
    }

    private fun readLine(i: BufferedInputStream): String? {
        val sb = StringBuilder()
        while (sb.length < 1024) {
            val b = i.read()
            if (b < 0) return if (sb.isEmpty()) null else sb.toString()
            if (b == '\n'.code) return sb.toString().trimEnd('\r')
            sb.append(b.toChar())
        }
        return sb.toString()
    }
}
