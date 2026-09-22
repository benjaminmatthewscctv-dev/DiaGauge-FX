package com.cyberdeck.gaugelink

import android.app.Activity
import android.app.Notification
import android.app.NotificationChannel
import android.app.NotificationManager
import android.app.PendingIntent
import android.app.Service
import android.content.Context
import android.content.Intent
import android.content.pm.ServiceInfo
import android.graphics.Bitmap
import android.graphics.PixelFormat
import android.hardware.display.DisplayManager
import android.hardware.display.VirtualDisplay
import android.media.ImageReader
import android.media.projection.MediaProjection
import android.media.projection.MediaProjectionManager
import android.os.Build
import android.os.Handler
import android.os.HandlerThread
import android.os.IBinder
import android.util.DisplayMetrics
import android.view.WindowManager

/**
 * Mirrors the phone's screen onto the display: MediaProjection draws the screen into an ImageReader, each image is fitted to
 * 800x480, compressed and sent. One frame in flight, never more than 8 a second - past that the display wedges.
 *
 * Android requires this to be a foreground service of type mediaProjection that is already in the foreground before it asks for
 * the projection, so startForeground comes first in onStartCommand.
 */
class MirrorService : Service() {

    companion object {
        const val EXTRA_CODE = "code"
        const val EXTRA_DATA = "data"
        const val EXTRA_ROTATE = "rotate"
        const val EXTRA_FPS = "fps"
        const val EXTRA_QUALITY = "quality"
        private const val CHANNEL = "mirror"

        @Volatile var running = false; private set
        @Volatile var status = ""; private set
        @Volatile var fps = 0f; private set
        @Volatile var lastFrameMs = 0L; private set
        @Volatile var lastFrameBytes = 0; private set
    }

    private var projection: MediaProjection? = null
    private var display: VirtualDisplay? = null
    private var reader: ImageReader? = null
    private var worker: Thread? = null
    private var handlerThread: HandlerThread? = null

    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        if (intent == null || running) return START_NOT_STICKY
        startForegroundNow()
        val code = intent.getIntExtra(EXTRA_CODE, Activity.RESULT_CANCELED)
        @Suppress("DEPRECATION")
        val data: Intent? = if (Build.VERSION.SDK_INT >= 33) intent.getParcelableExtra(EXTRA_DATA, Intent::class.java)
                            else intent.getParcelableExtra(EXTRA_DATA)
        if (data == null) { status = "screen capture was not granted"; stopSelf(); return START_NOT_STICKY }
        val rotate = intent.getBooleanExtra(EXTRA_ROTATE, false)
        val targetFps = intent.getIntExtra(EXTRA_FPS, 6).coerceIn(1, GaugeLink.MAX_FPS)
        val quality = intent.getIntExtra(EXTRA_QUALITY, 65)

        val mpm = getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        val mp = mpm.getMediaProjection(code, data) ?: run { status = "screen capture unavailable"; stopSelf(); return START_NOT_STICKY }
        projection = mp
        val ht = HandlerThread("mirror-callbacks").also { it.start() }
        handlerThread = ht
        val handler = Handler(ht.looper)
        // Android 14 refuses createVirtualDisplay until a callback is registered
        mp.registerCallback(object : MediaProjection.Callback() {
            override fun onStop() { stopSelf() }
        }, handler)

        // capture at the size it will be shown at, keeping the screen's shape - no point copying a 1440p screen to shrink it
        val (sw, sh, dpi) = screenSize()
        val boxW = if (rotate) Frames.H else Frames.W
        val boxH = if (rotate) Frames.W else Frames.H
        val s = minOf(boxW / sw.toFloat(), boxH / sh.toFloat(), 1f)
        val cw = ((sw * s).toInt() / 2) * 2
        val ch = ((sh * s).toInt() / 2) * 2
        val ir = ImageReader.newInstance(cw, ch, PixelFormat.RGBA_8888, 2)
        reader = ir
        display = mp.createVirtualDisplay("gaugelink", cw, ch, dpi, DisplayManager.VIRTUAL_DISPLAY_FLAG_AUTO_MIRROR, ir.surface, null, handler)

        running = true
        status = "mirroring"
        worker = Thread({ loop(ir, rotate, targetFps, quality) }, "mirror").also { it.start() }
        return START_NOT_STICKY
    }

    private fun loop(ir: ImageReader, rotate: Boolean, targetFps: Int, quality: Int) {
        val period = 1000L / targetFps
        var tight: ByteArray? = null
        var shot: Bitmap? = null
        var frame: Bitmap? = null
        var fails = 0
        val stamps = ArrayDeque<Long>()
        while (running) {
            val t0 = System.currentTimeMillis()
            val img = try { ir.acquireLatestImage() } catch (e: Exception) { null }
            if (img == null) { Thread.sleep(15); continue }            // nothing changed on screen: the display keeps the last frame
            val r: GaugeLink.FrameResult
            val jpg: ByteArray
            try {
                try {
                    // Copy row by row: rows are often padded wider than the image, and on many phones the last row's padding is
                    // missing from the buffer, so a straight copyPixelsFromBuffer of the padded size throws.
                    val plane = img.planes[0]
                    val w = img.width; val h = img.height; val rowBytes = w * plane.pixelStride
                    if (tight == null || tight!!.size != rowBytes * h) tight = ByteArray(rowBytes * h)
                    val buf = plane.buffer
                    for (y in 0 until h) { buf.position(y * plane.rowStride); buf.get(tight!!, y * rowBytes, rowBytes) }
                    if (shot == null || shot!!.width != w || shot!!.height != h) shot = Bitmap.createBitmap(w, h, Bitmap.Config.ARGB_8888)
                    shot!!.copyPixelsFromBuffer(java.nio.ByteBuffer.wrap(tight!!))
                } finally { img.close() }
                frame = Frames.fit(shot!!, rotate, frame)
                jpg = Frames.jpeg(frame!!, quality)
                r = GaugeLink.sendFrame(jpg)
            } catch (e: Exception) {
                // one bad frame must not end mirroring: report it and keep going
                status = "capture error: ${e.message?.take(60)}"; Thread.sleep(200); continue
            }
            if (r.ok) {
                fails = 0; lastFrameMs = r.millis; lastFrameBytes = jpg.size; status = "mirroring"
                stamps.addLast(System.currentTimeMillis()); while (stamps.size > 12) stamps.removeFirst()
                if (stamps.size > 1) fps = (stamps.size - 1) * 1000f / (stamps.last() - stamps.first()).coerceAtLeast(1)
            } else {
                fails++
                status = if (!GaugeLink.isOpen) "display disconnected"
                         else if (fails >= 4) "display not responding - power-cycle it (unplug for a few seconds)"
                         else "frame failed: ${r.error}"
                // a wedged display cannot recover while it is being hammered; back off instead
                Thread.sleep(if (fails >= 4) 3000 else 300)
                continue
            }
            val wait = period - (System.currentTimeMillis() - t0)
            if (wait > 0) Thread.sleep(wait)
        }
    }

    @Suppress("DEPRECATION")
    private fun screenSize(): Triple<Int, Int, Int> {
        val wm = getSystemService(Context.WINDOW_SERVICE) as WindowManager
        val dpi = resources.displayMetrics.densityDpi
        return if (Build.VERSION.SDK_INT >= 30) {
            val b = wm.maximumWindowMetrics.bounds
            Triple(b.width(), b.height(), dpi)
        } else {
            val m = DisplayMetrics(); wm.defaultDisplay.getRealMetrics(m)
            Triple(m.widthPixels, m.heightPixels, dpi)
        }
    }

    private fun startForegroundNow() {
        val nm = getSystemService(Context.NOTIFICATION_SERVICE) as NotificationManager
        if (Build.VERSION.SDK_INT >= 26) nm.createNotificationChannel(NotificationChannel(CHANNEL, "Screen mirroring", NotificationManager.IMPORTANCE_LOW))
        val open = PendingIntent.getActivity(this, 0, Intent(this, MainActivity::class.java), PendingIntent.FLAG_IMMUTABLE)
        val n: Notification = Notification.Builder(this, CHANNEL)
            .setContentTitle("Mirroring to the display")
            .setContentText("Your screen is being sent to the DiaGauge display")
            .setSmallIcon(R.drawable.ic_mirror)
            .setContentIntent(open)
            .setOngoing(true)
            .build()
        if (Build.VERSION.SDK_INT >= 29) startForeground(1, n, ServiceInfo.FOREGROUND_SERVICE_TYPE_MEDIA_PROJECTION)
        else startForeground(1, n)
    }

    override fun onDestroy() {
        running = false
        runCatching { worker?.join(1500) }
        runCatching { display?.release() }
        runCatching { reader?.close() }
        runCatching { projection?.stop() }
        runCatching { handlerThread?.quitSafely() }
        fps = 0f
        if (status == "mirroring") status = "stopped"
        super.onDestroy()
    }
}
