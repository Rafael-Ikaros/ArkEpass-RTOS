package com.arkepass.companion

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbDeviceConnection
import android.hardware.usb.UsbEndpoint
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager
import android.os.Build
import android.util.Log
import androidx.core.content.ContextCompat
import com.arkepass.arkepassmobile.BulkTransport
import org.json.JSONArray
import org.json.JSONObject
import java.io.IOException

/**
 * Android USB OTG Host manager implementing gomobile's [BulkTransport] interface.
 * Targets ArkEPass F1C200s WebUSB / EPM Vendor Bulk interface (VID=0x1D6B, PID=0x0203,
 * Bulk OUT 0x02 / Bulk IN 0x81).
 */
class UsbEpmManager(
    private val context: Context,
    private val onStateChanged: () -> Unit = {}
) : BulkTransport {

    companion object {
        private const val TAG = "UsbEpmManager"
        const val EPASS_VID = 0x1D6B // 7531
        const val EPASS_PID = 0x0203 // 515
        private const val EP_OUT_ADDR = 0x02
        private const val EP_IN_ADDR = 0x81
        private const val MAX_BULK_CHUNK = 16384
        private const val ACTION_USB_PERMISSION = "com.arkepass.companion.USB_PERMISSION"
        private const val PERMISSION_REQUEST_COOLDOWN_MS = 15_000L
    }

    private val usbManager: UsbManager =
        context.applicationContext.getSystemService(Context.USB_SERVICE) as UsbManager

    private val ioLock = Any()
    private var activeDevice: UsbDevice? = null
    private var connection: UsbDeviceConnection? = null
    private var claimedInterface: UsbInterface? = null
    private var epOut: UsbEndpoint? = null
    private var epIn: UsbEndpoint? = null

    @Volatile
    private var selectedDeviceKey: String = ""

    @Volatile
    private var permissionRequestedForDeviceId: Int = -1

    @Volatile
    private var permissionRequestedAtMs: Long = 0L

    @Volatile
    private var receiverRegistered: Boolean = false

    private val usbReceiver = object : BroadcastReceiver() {
        override fun onReceive(ctx: Context?, intent: Intent?) {
            if (intent == null) return
            when (intent.action) {
                ACTION_USB_PERMISSION -> {
                    val device = extractUsbDevice(intent)
                    val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
                    permissionRequestedForDeviceId = -1
                    permissionRequestedAtMs = 0L
                    Log.i(TAG, "USB permission result: granted=$granted device=${device?.deviceName}")
                    if (granted && device != null && isArkEPassDevice(device)) {
                        val target = resolveTargetDevice()
                        if (target == null || target.deviceId == device.deviceId) {
                            openDevice(device)
                        }
                    }
                    onStateChanged()
                }

                UsbManager.ACTION_USB_DEVICE_ATTACHED -> {
                    val device = extractUsbDevice(intent)
                    if (device != null && isArkEPassDevice(device)) {
                        Log.i(TAG, "ArkEPass USB attached: ${device.deviceName}")
                        if (!isConnected()) {
                            attachOrRequestPermission(device)
                        } else {
                            // Keep the currently active device uninterrupted; notify UI to refresh device list.
                            onStateChanged()
                        }
                    }
                }

                UsbManager.ACTION_USB_DEVICE_DETACHED -> {
                    val device = extractUsbDevice(intent)
                    if (device != null && isArkEPassDevice(device)) {
                        Log.i(TAG, "ArkEPass USB detached: ${device.deviceName}")
                        if (permissionRequestedForDeviceId == device.deviceId) {
                            permissionRequestedForDeviceId = -1
                            permissionRequestedAtMs = 0L
                        }
                        val wasActive = synchronized(ioLock) { activeDevice?.deviceId == device.deviceId }
                        if (wasActive) {
                            close()
                            if (matchesSelectedKey(device, selectedDeviceKey)) {
                                selectedDeviceKey = ""
                            }
                            scanAndConnect(requestPermissionIfNeeded = false)
                        }
                        onStateChanged()
                    }
                }
            }
        }
    }

    fun register() {
        if (receiverRegistered) return
        val filter = IntentFilter().apply {
            addAction(ACTION_USB_PERMISSION)
            addAction(UsbManager.ACTION_USB_DEVICE_ATTACHED)
            addAction(UsbManager.ACTION_USB_DEVICE_DETACHED)
        }
        ContextCompat.registerReceiver(
            context.applicationContext,
            usbReceiver,
            filter,
            ContextCompat.RECEIVER_EXPORTED
        )
        receiverRegistered = true
    }

    fun unregister() {
        if (!receiverRegistered) return
        try {
            context.applicationContext.unregisterReceiver(usbReceiver)
        } catch (_: IllegalArgumentException) {
            // Receiver was already unregistered
        }
        receiverRegistered = false
    }

    fun handleUsbIntent(intent: Intent?) {
        val device = intent?.let { extractUsbDevice(it) }
        if (device != null && isArkEPassDevice(device)) {
            attachOrRequestPermission(device)
        } else {
            scanAndConnect(requestPermissionIfNeeded = true)
        }
    }

    fun scanAndConnect(requestPermissionIfNeeded: Boolean) {
        val dev = findConnectedArkEPassDevice() ?: run {
            // No ArkEPass device attached: clear any stale pending permission state.
            permissionRequestedForDeviceId = -1
            permissionRequestedAtMs = 0L
            return
        }
        if (usbManager.hasPermission(dev)) {
            if (permissionRequestedForDeviceId == dev.deviceId) {
                permissionRequestedForDeviceId = -1
                permissionRequestedAtMs = 0L
            }
            if (openDevice(dev)) {
                onStateChanged()
            }
        } else if (requestPermissionIfNeeded) {
            requestPermission(dev)
        }
    }

    /**
     * Explicit user-triggered retry (e.g. tapping "探测设备" / "重新连接") that resets
     * any cooldown from a previously dismissed USB permission dialog.
     */
    fun retryPermissionAndConnect() {
        permissionRequestedForDeviceId = -1
        permissionRequestedAtMs = 0L
        scanAndConnect(requestPermissionIfNeeded = true)
    }

    private fun attachOrRequestPermission(device: UsbDevice) {
        if (usbManager.hasPermission(device)) {
            if (permissionRequestedForDeviceId == device.deviceId) {
                permissionRequestedForDeviceId = -1
                permissionRequestedAtMs = 0L
            }
            openDevice(device)
            onStateChanged()
        } else {
            requestPermission(device)
        }
    }

    private fun requestPermission(device: UsbDevice) {
        val now = System.currentTimeMillis()
        if (permissionRequestedForDeviceId == device.deviceId &&
            (now - permissionRequestedAtMs) < PERMISSION_REQUEST_COOLDOWN_MS
        ) {
            return
        }
        permissionRequestedForDeviceId = device.deviceId
        permissionRequestedAtMs = now
        val intent = Intent(ACTION_USB_PERMISSION).apply {
            setPackage(context.packageName)
        }
        val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE
        } else {
            PendingIntent.FLAG_UPDATE_CURRENT
        }
        val pendingIntent = PendingIntent.getBroadcast(context.applicationContext, 0, intent, flags)
        usbManager.requestPermission(device, pendingIntent)
    }

    private fun isArkEPassDevice(device: UsbDevice): Boolean {
        return device.vendorId == EPASS_VID && device.productId == EPASS_PID
    }

    private fun findAllArkEPassDevices(): List<UsbDevice> {
        return usbManager.deviceList.values
            .filter { isArkEPassDevice(it) }
            .sortedBy { it.deviceName }
    }

    private fun safeSerialNumber(device: UsbDevice): String {
        if (!usbManager.hasPermission(device)) return ""
        return try {
            device.serialNumber?.trim()?.uppercase().orEmpty()
        } catch (_: SecurityException) {
            ""
        } catch (_: Throwable) {
            ""
        }
    }

    private fun deviceKey(device: UsbDevice): String {
        val ser = safeSerialNumber(device)
        return if (ser.isNotEmpty()) ser else device.deviceName
    }

    private fun matchesSelectedKey(device: UsbDevice, key: String): Boolean {
        val k = key.trim()
        if (k.isEmpty()) return false
        val ser = safeSerialNumber(device)
        return deviceKey(device).equals(k, ignoreCase = true) ||
            (ser.isNotEmpty() && ser.equals(k, ignoreCase = true)) ||
            device.deviceName.equals(k, ignoreCase = true) ||
            device.deviceId.toString() == k
    }

    private fun resolveTargetDevice(): UsbDevice? {
        val devices = findAllArkEPassDevices()
        if (devices.isEmpty()) return null
        val key = selectedDeviceKey.trim()
        if (key.isNotEmpty()) {
            devices.firstOrNull { matchesSelectedKey(it, key) }?.let { return it }
            // Previously selected device is no longer connected -> auto-fallback
            selectedDeviceKey = ""
        }
        return devices.firstOrNull { usbManager.hasPermission(it) } ?: devices.first()
    }

    private fun findConnectedArkEPassDevice(): UsbDevice? {
        return resolveTargetDevice()
    }

    private data class EpmEndpoints(
        val intf: UsbInterface,
        val outEp: UsbEndpoint,
        val inEp: UsbEndpoint
    )

    private fun findEpmEndpoints(device: UsbDevice): EpmEndpoints? {
        // Pass 1: Prefer Vendor-Specific interface (class 0xFF) with exact 0x02 / 0x81 or any Bulk pair
        for (i in 0 until device.interfaceCount) {
            val intf = device.getInterface(i)
            if (intf.interfaceClass != UsbConstants.USB_CLASS_VENDOR_SPEC) continue
            matchBulkPair(intf)?.let { return it }
        }
        // Pass 2: Fallback to any interface exposing Bulk OUT 0x02 + Bulk IN 0x81
        for (i in 0 until device.interfaceCount) {
            val intf = device.getInterface(i)
            val pair = matchBulkPair(intf)
            if (pair != null && pair.outEp.address == EP_OUT_ADDR && pair.inEp.address == EP_IN_ADDR) {
                return pair
            }
        }
        return null
    }

    private fun matchBulkPair(intf: UsbInterface): EpmEndpoints? {
        var exactOut: UsbEndpoint? = null
        var exactIn: UsbEndpoint? = null
        var anyOut: UsbEndpoint? = null
        var anyIn: UsbEndpoint? = null

        for (j in 0 until intf.endpointCount) {
            val ep = intf.getEndpoint(j)
            if (ep.type != UsbConstants.USB_ENDPOINT_XFER_BULK) continue
            if (ep.direction == UsbConstants.USB_DIR_OUT) {
                if (ep.address == EP_OUT_ADDR) exactOut = ep
                if (anyOut == null) anyOut = ep
            } else if (ep.direction == UsbConstants.USB_DIR_IN) {
                if (ep.address == EP_IN_ADDR) exactIn = ep
                if (anyIn == null) anyIn = ep
            }
        }
        val outEp = exactOut ?: anyOut
        val inEp = exactIn ?: anyIn
        return if (outEp != null && inEp != null) EpmEndpoints(intf, outEp, inEp) else null
    }

    private fun openDevice(device: UsbDevice): Boolean = synchronized(ioLock) {
        if (connection != null && activeDevice?.deviceId == device.deviceId && epOut != null && epIn != null) {
            return true
        }
        closeLocked()

        val eps = findEpmEndpoints(device)
        if (eps == null) {
            Log.w(TAG, "No EPM bulk endpoints found on ${device.deviceName}")
            return false
        }
        val conn = usbManager.openDevice(device)
        if (conn == null) {
            Log.w(TAG, "usbManager.openDevice returned null for ${device.deviceName}")
            return false
        }
        if (!conn.claimInterface(eps.intf, true)) {
            Log.w(TAG, "claimInterface failed for interface ${eps.intf.id}")
            conn.close()
            return false
        }
        activeDevice = device
        connection = conn
        claimedInterface = eps.intf
        epOut = eps.outEp
        epIn = eps.inEp
        if (permissionRequestedForDeviceId == device.deviceId) {
            permissionRequestedForDeviceId = -1
            permissionRequestedAtMs = 0L
        }
        Log.i(
            TAG,
            "Opened ArkEPass EPM interface #${eps.intf.id} (OUT=0x${eps.outEp.address.toString(16)}, IN=0x${eps.inEp.address.toString(16)})"
        )
        return true
    }

    private fun closeLocked() {
        val conn = connection
        val intf = claimedInterface
        connection = null
        claimedInterface = null
        epOut = null
        epIn = null
        activeDevice = null
        if (conn != null) {
            try {
                if (intf != null) {
                    conn.releaseInterface(intf)
                }
            } catch (_: Throwable) {
            }
            try {
                conn.close()
            } catch (_: Throwable) {
            }
        }
    }

    @Suppress("DEPRECATION")
    private fun extractUsbDevice(intent: Intent): UsbDevice? {
        return if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
            intent.getParcelableExtra(UsbManager.EXTRA_DEVICE, UsbDevice::class.java)
        } else {
            intent.getParcelableExtra(UsbManager.EXTRA_DEVICE)
        }
    }

    // ---- gomobile BulkTransport implementation ----

    override fun isConnected(): Boolean = synchronized(ioLock) {
        connection != null && epOut != null && epIn != null
    }

    override fun open(): Boolean {
        val dev = findConnectedArkEPassDevice() ?: return false
        if (!usbManager.hasPermission(dev)) {
            requestPermission(dev)
            return false
        }
        return openDevice(dev)
    }

    override fun close() = synchronized(ioLock) {
        closeLocked()
    }

    override fun listDevicesJSON(): String {
        val devices = findAllArkEPassDevices()
        val arr = JSONArray()
        val curActiveId = synchronized(ioLock) { activeDevice?.deviceId ?: -1 }
        val target = resolveTargetDevice()
        for (dev in devices) {
            val ser = safeSerialNumber(dev)
            val id = if (ser.isNotEmpty()) ser else dev.deviceName
            val prod = try {
                dev.productName?.trim().orEmpty()
            } catch (_: Throwable) {
                ""
            }
            val label = when {
                ser.isNotEmpty() -> ser
                prod.isNotEmpty() -> "$prod (#${dev.deviceId})"
                else -> "ArkEPass #${dev.deviceId}"
            }
            val isAct = if (curActiveId != -1) {
                dev.deviceId == curActiveId
            } else {
                target != null && target.deviceId == dev.deviceId
            }
            val obj = JSONObject().apply {
                put("id", id)
                put("serial", ser)
                put("path", dev.deviceName)
                put("label", label)
                if (prod.isNotEmpty()) put("model", prod)
                put("active", isAct)
            }
            arr.put(obj)
        }
        return arr.toString()
    }

    override fun selectDevice(deviceID: String?): Boolean {
        val key = deviceID?.trim().orEmpty()
        val devices = findAllArkEPassDevices()
        if (key.isEmpty()) {
            synchronized(ioLock) {
                selectedDeviceKey = ""
            }
            return true
        }
        val target = devices.firstOrNull { matchesSelectedKey(it, key) } ?: return false
        synchronized(ioLock) {
            selectedDeviceKey = deviceKey(target)
            if (activeDevice?.deviceId != target.deviceId) {
                closeLocked()
            }
        }
        if (usbManager.hasPermission(target)) {
            openDevice(target)
        } else {
            requestPermission(target)
        }
        return true
    }

    @Throws(Exception::class)
    override fun writeBulk(data: ByteArray?, timeoutMs: Int): Int = synchronized(ioLock) {
        if (data == null || data.isEmpty()) return 0
        val conn = connection ?: throw IOException("USB EPM connection not open")
        val out = epOut ?: throw IOException("USB EPM bulk OUT endpoint missing")
        val timeout = if (timeoutMs > 0) timeoutMs else 5000

        var offset = 0
        while (offset < data.size) {
            val chunkLen = minOf(MAX_BULK_CHUNK, data.size - offset)
            val sent = if (offset == 0 && chunkLen == data.size) {
                conn.bulkTransfer(out, data, chunkLen, timeout)
            } else {
                val slice = data.copyOfRange(offset, offset + chunkLen)
                conn.bulkTransfer(out, slice, chunkLen, timeout)
            }
            if (sent < 0) {
                closeLocked()
                throw IOException("USB bulk OUT failed at offset $offset/${data.size} (ret=$sent)")
            }
            if (sent == 0) {
                throw IOException("USB bulk OUT zero-length transfer at offset $offset/${data.size}")
            }
            offset += sent
        }
        offset
    }

    @Throws(Exception::class)
    override fun readBulk(maxLen: Int, timeoutMs: Int): ByteArray = synchronized(ioLock) {
        val conn = connection ?: throw IOException("USB EPM connection not open")
        val inEp = epIn ?: throw IOException("USB EPM bulk IN endpoint missing")
        val want = maxLen.coerceIn(1, MAX_BULK_CHUNK)
        val timeout = if (timeoutMs > 0) timeoutMs else 20000

        val buf = ByteArray(want)
        val n = conn.bulkTransfer(inEp, buf, want, timeout)
        if (n < 0) {
            throw IOException("USB bulk IN timeout or I/O error (ret=$n)")
        }
        if (n == want) buf else buf.copyOf(n)
    }
}
