package com.cyberdeck.gaugelink

import android.annotation.SuppressLint
import android.bluetooth.BluetoothAdapter
import android.bluetooth.BluetoothGatt
import android.bluetooth.BluetoothGattCharacteristic
import android.bluetooth.BluetoothGattDescriptor
import android.bluetooth.BluetoothManager
import android.bluetooth.le.ScanCallback
import android.bluetooth.le.ScanFilter
import android.bluetooth.le.ScanResult
import android.bluetooth.le.ScanSettings
import android.content.Context
import android.os.Build
import android.os.ParcelUuid
import java.io.ByteArrayOutputStream
import java.util.UUID
import java.util.concurrent.LinkedBlockingQueue
import java.util.concurrent.SynchronousQueue
import java.util.concurrent.TimeUnit

/**
 * The display reached over Bluetooth LE, through the Nano ESP32 that lives inside it (link/gauge_link.ino). The Nano advertises the
 * Nordic UART Service as "Gauge Link"; whatever we write is relayed byte-for-byte to the display's J1 console, so we speak the same
 * APC protocol as the USB route (ESC _ <cmd> ESC \). This frees the display's USB-C port - the phone no longer fights the OBD
 * harness for it, so reading a car and controlling the gauge can happen at once.
 *
 * Pictures do not go this way: BLE carries a few KB/s, far short of mirroring. The Bluetooth route is for commands, OBD and live
 * data; mirroring and the second screen stay on USB or WiFi.
 *
 * One GATT operation is in flight at a time (Android's rule), so writes are serialised on `writeDone` and replies are collected from
 * `rxQueue`, which the notification callback fills.
 */
@SuppressLint("MissingPermission")   // every entry point runs after MainActivity has the scan/connect permissions
object BleLink {
    private val NUS_SERVICE = UUID.fromString("6E400001-B5A3-F393-E0A9-E50E24DCCA9E")
    private val NUS_RX      = UUID.fromString("6E400002-B5A3-F393-E0A9-E50E24DCCA9E")   // we write here
    private val NUS_TX      = UUID.fromString("6E400003-B5A3-F393-E0A9-E50E24DCCA9E")   // the Nano notifies here
    private val CCCD        = UUID.fromString("00002902-0000-1000-8000-00805F9B34FB")
    private const val ESC = 0x1b

    private val lock = Any()
    private var gatt: BluetoothGatt? = null
    private var rxChar: BluetoothGattCharacteristic? = null     // NUS_RX, what we write
    private var mtu = 23
    private val rxQueue = LinkedBlockingQueue<ByteArray>()      // notification payloads, filled by onCharacteristicChanged
    private val ready = SynchronousQueue<String>()              // "" = services discovered + notifications on; non-empty = an error (null can't go in a SynchronousQueue)
    private val writeDone = SynchronousQueue<Boolean>()         // one write ack, from onCharacteristicWrite

    @Volatile var isOpen = false; private set

    private val cb = object : android.bluetooth.BluetoothGattCallback() {
        override fun onConnectionStateChange(g: BluetoothGatt, status: Int, newState: Int) {
            if (newState == BluetoothGatt.STATE_CONNECTED) g.requestMtu(247)
            else if (newState == BluetoothGatt.STATE_DISCONNECTED) { isOpen = false; offer(ready, "the display's Bluetooth link dropped") }
        }
        override fun onMtuChanged(g: BluetoothGatt, m: Int, status: Int) { mtu = if (m in 24..517) m else 23; g.discoverServices() }
        override fun onServicesDiscovered(g: BluetoothGatt, status: Int) {
            val svc = g.getService(NUS_SERVICE)
            val tx = svc?.getCharacteristic(NUS_TX)
            rxChar = svc?.getCharacteristic(NUS_RX)
            if (svc == null || tx == null || rxChar == null) { offer(ready, "this device isn't a Gauge Link bridge (no UART service)"); return }
            g.setCharacteristicNotification(tx, true)
            val d = tx.getDescriptor(CCCD)
            if (d == null) { offer(ready, "the Gauge Link bridge won't enable notifications"); return }
            if (Build.VERSION.SDK_INT >= 33) g.writeDescriptor(d, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE)
            else { @Suppress("DEPRECATION") run { d.value = BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE; g.writeDescriptor(d) } }
        }
        override fun onDescriptorWrite(g: BluetoothGatt, d: BluetoothGattDescriptor, status: Int) {
            offer(ready, if (status == BluetoothGatt.GATT_SUCCESS) "" else "the Gauge Link bridge wouldn't turn on notifications")
        }
        override fun onCharacteristicWrite(g: BluetoothGatt, c: BluetoothGattCharacteristic, status: Int) {
            offer(writeDone, status == BluetoothGatt.GATT_SUCCESS)
        }
        @Deprecated("Deprecated in Java")
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic) {
            @Suppress("DEPRECATION") c.value?.let { if (it.isNotEmpty()) rxQueue.add(it.copyOf()) }
        }
        override fun onCharacteristicChanged(g: BluetoothGatt, c: BluetoothGattCharacteristic, value: ByteArray) {
            if (value.isNotEmpty()) rxQueue.add(value.copyOf())    // API 33+ delivers the value here instead
        }
    }

    private fun <T> offer(q: SynchronousQueue<T>, v: T) { q.offer(v, 2, TimeUnit.SECONDS) }

    /**
     * Finds the Gauge Link bridge, connects, and proves the whole path by asking the display to identify itself through it.
     * Blocking: run it off the main thread. Returns null on success, otherwise what went wrong in words a user can act on.
     */
    fun connect(ctx: Context, token: String): String? = synchronized(lock) {
        closeLocked()
        if (token.isBlank()) return "enter the deck token first"
        val mgr = ctx.getSystemService(Context.BLUETOOTH_SERVICE) as? BluetoothManager
        val adapter = mgr?.adapter ?: return "this phone has no Bluetooth"
        if (!adapter.isEnabled) return "turn Bluetooth on first"

        val dev = scan(adapter) ?: return "couldn't find the display's \"Gauge Link\" over Bluetooth - is it powered (OBD or USB) and in range?"
        rxQueue.clear(); ready.clear()
        gatt = dev.connectGatt(ctx, false, cb, android.bluetooth.BluetoothDevice.TRANSPORT_LE)
        val setup = ready.poll(12, TimeUnit.SECONDS) ?: run { closeLocked(); return "the display's Bluetooth didn't finish connecting" }
        if (setup.isNotEmpty()) { closeLocked(); return setup }

        // The Nano consumes the first line as the gate; a bad token draws "!token" and a hang-up, a good one just starts bridging.
        rxQueue.clear()
        if (!writeRaw("HELLO,$token\n".toByteArray(Charsets.ISO_8859_1))) { closeLocked(); return "couldn't send the token over Bluetooth" }
        val gate = readQuiet(600, 250)
        if (gate.startsWith("!token")) { closeLocked(); return "the Gauge Link bridge didn't accept that token" }
        if (gate.startsWith("!")) { closeLocked(); return "the bridge answered: ${gate.trim().trimStart('!').take(60)}" }

        // Prove it end to end: this reply comes from the display itself, back through the Nano.
        isOpen = true
        val id = command("H", 2000, 300)
        if (id == null || !id.contains("DiaGauge")) { closeLocked(); return "connected to the bridge but the display didn't answer - is its J1 cable seated?" }
        null
    }

    private fun scan(adapter: BluetoothAdapter): android.bluetooth.BluetoothDevice? {
        val scanner = adapter.bluetoothLeScanner ?: return null
        val found = SynchronousQueue<android.bluetooth.BluetoothDevice>()
        val filter = ScanFilter.Builder().setServiceUuid(ParcelUuid(NUS_SERVICE)).build()
        val settings = ScanSettings.Builder().setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY).build()
        val sc = object : ScanCallback() {
            override fun onScanResult(type: Int, result: ScanResult) { result.device?.let { found.offer(it) } }
        }
        scanner.startScan(listOf(filter), settings, sc)
        return try { found.poll(8, TimeUnit.SECONDS) } finally { runCatching { scanner.stopScan(sc) } }
    }

    fun close() = synchronized(lock) { closeLocked() }

    private fun closeLocked() {
        isOpen = false
        runCatching { gatt?.disconnect() }
        runCatching { gatt?.close() }
        gatt = null; rxChar = null; mtu = 23; rxQueue.clear()
    }

    private fun apc(cmd: String): ByteArray {
        val body = cmd.toByteArray(Charsets.ISO_8859_1)
        return byteArrayOf(ESC.toByte(), '_'.code.toByte()) + body + byteArrayOf(ESC.toByte(), '\\'.code.toByte())
    }

    /** Writes bytes to the Nano in MTU-sized pieces, waiting for each to be acknowledged (one GATT op at a time). */
    private fun writeRaw(data: ByteArray): Boolean {
        val g = gatt ?: return false
        val c = rxChar ?: return false
        val chunk = (mtu - 3).coerceIn(20, 244)
        var off = 0
        while (off < data.size) {
            val n = minOf(chunk, data.size - off)
            val piece = data.copyOfRange(off, off + n)
            writeDone.clear()
            val started = if (Build.VERSION.SDK_INT >= 33)
                g.writeCharacteristic(c, piece, BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT) == BluetoothGatt.GATT_SUCCESS
            else { @Suppress("DEPRECATION") run { c.value = piece; c.writeType = BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT; g.writeCharacteristic(c) } }
            if (!started) return false
            if (writeDone.poll(3, TimeUnit.SECONDS) != true) return false
            off += n
        }
        return true
    }

    /** Collects notification bytes until the display has been quiet for `quietMs`, or `maxMs` has passed. */
    private fun readQuiet(maxMs: Long, quietMs: Long): String {
        val out = ByteArrayOutputStream()
        val t0 = System.currentTimeMillis()
        var last = t0
        while (System.currentTimeMillis() - t0 < maxMs) {
            val part = rxQueue.poll(50, TimeUnit.MILLISECONDS)
            val now = System.currentTimeMillis()
            if (part != null) { out.write(part); last = now }
            else if (out.size() > 0 && now - last > quietMs) break
        }
        return out.toString(Charsets.ISO_8859_1.name())
    }

    /** One command and its reply, matching GaugeLink.command so the UI treats both routes the same. */
    fun command(cmd: String, maxMs: Long = 1500, quietMs: Long = 250): String? = synchronized(lock) {
        if (!isOpen) return null
        rxQueue.clear()
        if (!writeRaw(apc(cmd))) { closeLocked(); return null }
        readQuiet(maxMs, quietMs).trim()
    }

    /** Pictures do not fit over BLE; callers gate on Display.pictures, but guard here too. */
    fun sendFrame(jpeg: ByteArray): GaugeLink.FrameResult =
        GaugeLink.FrameResult(false, 0, "mirroring needs the USB or WiFi route, not Bluetooth")
}
