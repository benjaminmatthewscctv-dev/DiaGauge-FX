package com.cyberdeck.gaugelink

import android.Manifest
import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.content.pm.PackageManager
import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.graphics.ImageDecoder
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbManager
import android.media.projection.MediaProjectionManager
import android.net.Uri
import android.os.Build
import android.os.Bundle
import androidx.activity.ComponentActivity
import androidx.activity.compose.setContent
import androidx.activity.result.PickVisualMediaRequest
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.background
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.Card
import androidx.compose.material3.CardDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Slider
import androidx.compose.material3.Switch
import androidx.compose.material3.Text
import androidx.compose.material3.darkColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.mutableFloatStateOf
import androidx.compose.runtime.mutableStateListOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.core.content.ContextCompat
import androidx.lifecycle.lifecycleScope
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.text.SimpleDateFormat
import java.util.Date
import java.util.Locale

private val Bg = Color(0xFF0A0E14)
private val Panel = Color(0xFF151C26)
private val Accent = Color(0xFF3CC8BE)
private val Dim = Color(0xFF7A8A9A)
private val Ok = Color(0xFF46D26E)
private val Warn = Color(0xFFF0B432)
private val Bad = Color(0xFFE14646)

class MainActivity : ComponentActivity() {

    private val actionPermission get() = "$packageName.USB_PERMISSION"
    private lateinit var usb: UsbManager

    private val state = mutableStateOf("Looking for the display…")
    private val connected = mutableStateOf(false)
    private val vitals = mutableStateOf("")
    private val mirroring = mutableStateOf(false)
    private val mirrorStatus = mutableStateOf("")
    private val mirrorFps = mutableFloatStateOf(0f)
    private val rotate = mutableStateOf(false)
    private val fps = mutableFloatStateOf(6f)
    private val backlight = mutableFloatStateOf(3f)
    private val limitBrightness = mutableStateOf(true)
    private val cardText = mutableStateOf("Hello from my phone")
    private val command = mutableStateOf("")
    private val log = mutableStateListOf<String>()
    @Volatile private var connecting = false

    private val projection = registerForActivityResult(ActivityResultContracts.StartActivityForResult()) { r ->
        val data = r.data
        if (r.resultCode == RESULT_OK && data != null) startMirror(r.resultCode, data) else note("Screen capture was not allowed")
    }
    private val photo = registerForActivityResult(ActivityResultContracts.PickVisualMedia()) { uri -> uri?.let { sendPhoto(it) } }
    private val notifications = registerForActivityResult(ActivityResultContracts.RequestPermission()) { }

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(context: Context, intent: Intent) {
            when (intent.action) {
                actionPermission ->
                    if (intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)) connect()
                    else setState("USB permission was declined - tap Connect to ask again")
                UsbManager.ACTION_USB_DEVICE_DETACHED -> {
                    val dev = usbDevice(intent)
                    if (dev == null || (dev.vendorId == GaugeLink.VID && dev.productId == GaugeLink.PID)) {
                        stopMirror(); GaugeLink.close(); connected.value = false; vitals.value = ""
                        setState("Display unplugged")
                    }
                }
            }
        }
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        usb = getSystemService(Context.USB_SERVICE) as UsbManager
        val filter = IntentFilter().apply { addAction(actionPermission); addAction(UsbManager.ACTION_USB_DEVICE_DETACHED) }
        ContextCompat.registerReceiver(this, receiver, filter, ContextCompat.RECEIVER_NOT_EXPORTED)
        setContent { Screen() }
        connect()
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        if (intent.action == UsbManager.ACTION_USB_DEVICE_ATTACHED) connect()   // plugged in while the app was open
    }

    override fun onResume() {
        super.onResume()
        if (!connected.value) connect()
    }

    override fun onDestroy() {
        runCatching { unregisterReceiver(receiver) }
        super.onDestroy()
    }

    // ---------------------------------------------------------------- connection

    @Suppress("DEPRECATION")
    private fun usbDevice(i: Intent): UsbDevice? =
        if (Build.VERSION.SDK_INT >= 33) i.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java) else i.getParcelableExtra(UsbManager.EXTRA_DEVICE)

    private fun setState(s: String) { state.value = s }
    private fun note(s: String) {
        val t = SimpleDateFormat("HH:mm:ss", Locale.getDefault()).format(Date())
        log.add(0, "$t  $s"); while (log.size > 60) log.removeAt(log.size - 1)
    }

    private fun connect() {
        if (GaugeLink.isOpen) { connected.value = true; return }
        if (connecting) return                                  // onCreate and onResume both land here on launch
        val dev = GaugeLink.find(usb)
        if (dev == null) { connected.value = false; setState("Display not found - connect it to this phone with a USB-C OTG cable"); return }
        if (!usb.hasPermission(dev)) {
            val flags = if (Build.VERSION.SDK_INT >= 31) PendingIntent.FLAG_MUTABLE else 0
            val pi = PendingIntent.getBroadcast(this, 0, Intent(actionPermission).setPackage(packageName), flags)
            usb.requestPermission(dev, pi)
            setState("Allow USB access to the display…")
            return
        }
        setState("Connecting…")
        connecting = true
        lifecycleScope.launch(Dispatchers.IO) {
            val err = try { GaugeLink.open(usb, dev) } finally { connecting = false }
            // A phone supplies less power than a hub, and this panel drops off USB near full brightness.
            val dimmed = err == null && limitBrightness.value && GaugeLink.command("b3") != null
            withContext(Dispatchers.Main) {
                if (err != null) { connected.value = false; setState(err); return@withContext }
                connected.value = true; setState("Connected to the display")
                if (dimmed) backlight.floatValue = 3f
                note("connected")
                refreshVitals()
            }
        }
    }

    private fun sendCommand(cmd: String, label: String = cmd, then: ((String) -> Unit)? = null) {
        lifecycleScope.launch(Dispatchers.IO) {
            val reply = GaugeLink.command(cmd)
            withContext(Dispatchers.Main) {
                when {
                    reply == null -> { note("$label: no reply - is the display still connected?"); if (!GaugeLink.isOpen) connected.value = false }
                    else -> { note(if (reply.isEmpty()) "$label: ok" else "$label: ${reply.lines().first().take(120)}"); then?.invoke(reply) }
                }
            }
        }
    }

    private fun refreshVitals() = sendCommand("m", "vitals") { vitals.value = it.lines().firstOrNull { l -> l.startsWith("vitals") }?.removePrefix("vitals:")?.trim() ?: it.take(160) }

    // ---------------------------------------------------------------- pictures

    private fun sendBitmap(label: String, make: () -> Bitmap) {
        if (mirroring.value) { note("Stop mirroring first - it would cover this straight away"); return }
        lifecycleScope.launch(Dispatchers.IO) {
            val frame = Frames.fit(make())
            val jpg = Frames.jpeg(frame, 82)
            val r = GaugeLink.sendFrame(jpg)
            withContext(Dispatchers.Main) {
                note(if (r.ok) "$label shown (${jpg.size / 1024} KB, ${r.millis} ms)" else "$label failed: ${r.error}")
            }
        }
    }

    private fun sendPhoto(uri: Uri) = sendBitmap("photo") { decode(uri) }

    private fun decode(uri: Uri): Bitmap =
        if (Build.VERSION.SDK_INT >= 28) {
            // ImageDecoder applies the photo's EXIF rotation; software allocation so it can be drawn onto our canvas
            ImageDecoder.decodeBitmap(ImageDecoder.createSource(contentResolver, uri)) { dec, info, _ ->
                val s = maxOf(1, maxOf(info.size.width, info.size.height) / 1600)
                dec.setTargetSize(info.size.width / s, info.size.height / s)
                dec.allocator = ImageDecoder.ALLOCATOR_SOFTWARE
            }
        } else {
            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            contentResolver.openInputStream(uri)?.use { BitmapFactory.decodeStream(it, null, bounds) }
            val opts = BitmapFactory.Options().apply { inSampleSize = maxOf(1, maxOf(bounds.outWidth, bounds.outHeight) / 1600) }
            contentResolver.openInputStream(uri)!!.use { BitmapFactory.decodeStream(it, null, opts)!! }
        }

    // ---------------------------------------------------------------- mirroring

    private fun askToMirror() {
        if (!connected.value) { note("Connect the display first"); return }
        if (Build.VERSION.SDK_INT >= 33 && ContextCompat.checkSelfPermission(this, Manifest.permission.POST_NOTIFICATIONS) != PackageManager.PERMISSION_GRANTED) {
            notifications.launch(Manifest.permission.POST_NOTIFICATIONS)
        }
        val mpm = getSystemService(Context.MEDIA_PROJECTION_SERVICE) as MediaProjectionManager
        projection.launch(mpm.createScreenCaptureIntent())
    }

    private fun startMirror(code: Int, data: Intent) {
        val i = Intent(this, MirrorService::class.java)
            .putExtra(MirrorService.EXTRA_CODE, code)
            .putExtra(MirrorService.EXTRA_DATA, data)
            .putExtra(MirrorService.EXTRA_ROTATE, rotate.value)
            .putExtra(MirrorService.EXTRA_FPS, fps.floatValue.toInt())
            .putExtra(MirrorService.EXTRA_QUALITY, 65)
        ContextCompat.startForegroundService(this, i)
        mirroring.value = true
        note("mirroring started at up to ${fps.floatValue.toInt()} fps")
    }

    private fun stopMirror() {
        if (!mirroring.value && !MirrorService.running) return
        stopService(Intent(this, MirrorService::class.java))
        mirroring.value = false
        note("mirroring stopped")
    }

    // ---------------------------------------------------------------- UI

    @Composable
    private fun Screen() {
        LaunchedEffect(Unit) {
            while (true) {
                mirrorStatus.value = MirrorService.status
                mirrorFps.floatValue = MirrorService.fps
                if (mirroring.value && !MirrorService.running) mirroring.value = false
                delay(500)
            }
        }
        MaterialTheme(colorScheme = darkColorScheme(primary = Accent, background = Bg, surface = Panel)) {
            Column(
                Modifier.fillMaxSize().background(Bg).verticalScroll(rememberScrollState()).padding(16.dp),
                verticalArrangement = Arrangement.spacedBy(14.dp)
            ) {
                Text("Gauge Link", color = Accent, fontSize = 26.sp, fontWeight = FontWeight.Bold)
                ConnectionCard()
                MirrorCard()
                SendCard()
                DisplayCard()
                TerminalCard()
                Spacer(Modifier.height(24.dp))
            }
        }
    }

    @Composable
    private fun Section(title: String, content: @Composable () -> Unit) {
        Card(colors = CardDefaults.cardColors(containerColor = Panel), shape = RoundedCornerShape(14.dp), modifier = Modifier.fillMaxWidth()) {
            Column(Modifier.padding(16.dp), verticalArrangement = Arrangement.spacedBy(10.dp)) {
                Text(title.uppercase(), color = Dim, fontSize = 12.sp, fontWeight = FontWeight.Bold, letterSpacing = 1.sp)
                content()
            }
        }
    }

    @Composable
    private fun ConnectionCard() = Section("Display") {
        Row(verticalAlignment = Alignment.CenterVertically) {
            Box(Modifier.size(12.dp).clip(CircleShape).background(if (connected.value) Ok else Bad))
            Spacer(Modifier.width(10.dp))
            Text(state.value, color = Color.White, fontSize = 15.sp)
        }
        if (vitals.value.isNotEmpty()) Text(vitals.value, color = Dim, fontSize = 12.sp, fontFamily = FontFamily.Monospace)
        Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            Button(onClick = { connect() }, enabled = !connected.value) { Text("Connect") }
            OutlinedButton(onClick = { refreshVitals() }, enabled = connected.value) { Text("Refresh") }
        }
    }

    @Composable
    private fun MirrorCard() = Section("Mirror this screen") {
        Text("Sends what is on your screen to the display. The display tops out at 8 frames a second - past that it stops " +
             "responding until it is power-cycled, so the limit is enforced.", color = Dim, fontSize = 13.sp)
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("Frames per second: ${fps.floatValue.toInt()}", color = Color.White, modifier = Modifier.width(170.dp))
            Slider(value = fps.floatValue, onValueChange = { fps.floatValue = it }, valueRange = 1f..GaugeLink.MAX_FPS.toFloat(),
                   steps = GaugeLink.MAX_FPS - 2, enabled = !mirroring.value, modifier = Modifier.weight(1f))
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Switch(checked = rotate.value, onCheckedChange = { rotate.value = it }, enabled = !mirroring.value)
            Spacer(Modifier.width(10.dp))
            Text("Turn sideways (a portrait phone fills more of the screen)", color = Color.White, fontSize = 14.sp)
        }
        if (mirroring.value) {
            Text("${mirrorStatus.value}  ·  ${"%.1f".format(mirrorFps.floatValue)} fps", fontSize = 13.sp,
                 color = if (mirrorStatus.value.startsWith("mirroring")) Ok else Warn)
            Button(onClick = { stopMirror() }, colors = ButtonDefaults.buttonColors(containerColor = Bad)) { Text("Stop mirroring") }
        } else {
            Button(onClick = { askToMirror() }, enabled = connected.value) { Text("Start mirroring") }
        }
    }

    @Composable
    private fun SendCard() = Section("Send to the display") {
        Button(onClick = { photo.launch(PickVisualMediaRequest(ActivityResultContracts.PickVisualMedia.ImageOnly)) },
               enabled = connected.value && !mirroring.value) { Text("Choose a photo") }
        OutlinedTextField(value = cardText.value, onValueChange = { cardText.value = it }, label = { Text("Text card") },
                          modifier = Modifier.fillMaxWidth(), minLines = 2)
        Button(onClick = { val t = cardText.value; sendBitmap("text card") { Frames.textCard(t) } },
               enabled = connected.value && !mirroring.value && cardText.value.isNotBlank()) { Text("Show text") }
    }

    @OptIn(ExperimentalLayoutApi::class)
    @Composable
    private fun DisplayCard() = Section("Display controls") {
        Text("The display's own pages", color = Dim, fontSize = 13.sp)
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            listOf("Dash" to 0, "Terminal" to 1, "Images" to 2, "Clock" to 3, "CAN" to 4, "Canvas" to 5, "About" to 6).forEach { (n, i) ->
                OutlinedButton(onClick = { sendCommand("j", "leave frame mode"); sendCommand("G$i", "page $n") }, enabled = connected.value && !mirroring.value) { Text(n) }
            }
        }
        Row(verticalAlignment = Alignment.CenterVertically) {
            Text("Backlight: ${backlight.floatValue.toInt()}", color = Color.White, modifier = Modifier.width(120.dp))
            Slider(value = backlight.floatValue, onValueChange = { backlight.floatValue = it }, valueRange = 0f..7f, steps = 6,
                   onValueChangeFinished = { sendCommand("b${backlight.floatValue.toInt()}", "backlight") }, enabled = connected.value,
                   modifier = Modifier.weight(1f))
        }
        if (backlight.floatValue > 4f) Text("High brightness can make the display drop off USB on phone power.", color = Warn, fontSize = 12.sp)
        Row(verticalAlignment = Alignment.CenterVertically) {
            Switch(checked = limitBrightness.value, onCheckedChange = { limitBrightness.value = it })
            Spacer(Modifier.width(10.dp))
            Text("Set a safe brightness when connecting", color = Color.White, fontSize = 14.sp)
        }
        FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(6.dp)) {
            OutlinedButton(onClick = { sendCommand("k" + SimpleDateFormat("yyyyMMddHHmmss", Locale.US).format(Date()), "set clock") }, enabled = connected.value) { Text("Set clock") }
            OutlinedButton(onClick = { sendCommand("S", "stats") }, enabled = connected.value) { Text("Link stats") }
            OutlinedButton(onClick = { sendCommand("x", "save settings") }, enabled = connected.value) { Text("Save settings") }
        }
    }

    @Composable
    private fun TerminalCard() = Section("Terminal") {
        Row(verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
            OutlinedTextField(value = command.value, onValueChange = { command.value = it }, label = { Text("Command (? lists them)") },
                              singleLine = true, modifier = Modifier.weight(1f),
                              keyboardOptions = KeyboardOptions(imeAction = ImeAction.Send),
                              keyboardActions = KeyboardActions(onSend = { if (command.value.isNotBlank()) sendCommand(command.value.trim()) }))
            Button(onClick = { if (command.value.isNotBlank()) sendCommand(command.value.trim()) }, enabled = connected.value) { Text("Send") }
        }
        Column(Modifier.fillMaxWidth().background(Bg, RoundedCornerShape(8.dp)).padding(10.dp)) {
            if (log.isEmpty()) Text("Replies from the display appear here.", color = Dim, fontSize = 12.sp)
            log.take(20).forEach { Text(it, color = Color(0xFFB8C4D0), fontSize = 12.sp, fontFamily = FontFamily.Monospace) }
        }
    }
}
