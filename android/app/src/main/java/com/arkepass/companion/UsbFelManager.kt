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
import com.arkepass.arkepassmobile.FELTransport
import java.io.IOException

/**
 * Android USB OTG Host manager implementing gomobile's [FELTransport] interface.
 * Targets Allwinner BROM FEL USB Bulk interface (VID=0x1F3A / 7994, PID=0xEFE8 / 61416)
 * for zero-PC RFJ1 50 MHz high-speed SPI-NAND flashing and unbricking.
 */
class UsbFelManager(
    private val context: Context,
    private val onStateChanged: () -> Unit = {}
) : FELTransport {

    companion object {
        private const val TAG = "UsbFelManager"
        const val ALLWINNER_FEL_VID = 0x1F3A // 7994
        const val ALLWINNER_FEL_PID = 0xEFE8 // 61416
        private const val MAX_BULK_CHUNK = 16384
        private const val ACTION_USB_FEL_PERMISSION = "com.arkepass.companion.USB_FEL_PERMISSION"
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
    private var permissionRequestedForDeviceId: Int = -1

    @Volatile
    private var receiverRegistered: Boolean = false

    private val usbReceiver = object : BroadcastReceiver() {
        override fun onReceive(ctx: Context?, intent: Intent?) {
            if (intent == null) return
            when (intent.action) {
                ACTION_USB_FEL_PERMISSION -> {
                    val device = extractUsbDevice(intent)
                    val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
                    permissionRequestedForDeviceId = -1
                    Log.i(TAG, "USB FEL permission result: granted=$granted device=${device?.deviceName}")
                    if (granted && device != null && isAllwinnerFelDevice(device)) {
                        openDevice(device)
                    }
                    onStateChanged()
                }

                UsbManager.ACTION_USB_DEVICE_ATTACHED -> {
                    val device = extractUsbDevice(intent)
                    if (device != null && isAllwinnerFelDevice(device)) {
                        Log.i(TAG, "Allwinner FEL USB attached: ${device.deviceName}")
                        attachOrRequestPermission(device)
                    }
                }

                UsbManager.ACTION_USB_DEVICE_DETACHED -> {
                    val device = extractUsbDevice(intent)
                    if (device != null && isAllwinnerFelDevice(device)) {
                        Log.i(TAG, "Allwinner FEL USB detached: ${device.deviceName}")
                        close()
                        onStateChanged()
                    }
                }
            }
        }
    }

    fun register() {
        if (receiverRegistered) return
        val filter = IntentFilter().apply {
            addAction(ACTION_USB_FEL_PERMISSION)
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
        }
        receiverRegistered = false
    }

    fun handleUsbIntent(intent: Intent?) {
        val device = intent?.let { extractUsbDevice(it) }
        if (device != null && isAllwinnerFelDevice(device)) {
            attachOrRequestPermission(device)
        } else {
            scanAndConnect(requestPermissionIfNeeded = false)
        }
    }

    fun scanAndConnect(requestPermissionIfNeeded: Boolean) {
        val dev = findFelDevice() ?: return
        if (usbManager.hasPermission(dev)) {
            if (openDevice(dev)) {
                onStateChanged()
            }
        } else if (requestPermissionIfNeeded) {
            requestPermission(dev)
        }
    }

    private fun attachOrRequestPermission(device: UsbDevice) {
        if (usbManager.hasPermission(device)) {
            openDevice(device)
            onStateChanged()
        } else {
            requestPermission(device)
        }
    }

    private fun requestPermission(device: UsbDevice) {
        if (permissionRequestedForDeviceId == device.deviceId) {
            return
        }
        permissionRequestedForDeviceId = device.deviceId
        val intent = Intent(ACTION_USB_FEL_PERMISSION).apply {
            setPackage(context.packageName)
        }
        val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE
        } else {
            PendingIntent.FLAG_UPDATE_CURRENT
        }
        val pendingIntent = PendingIntent.getBroadcast(context.applicationContext, 1, intent, flags)
        usbManager.requestPermission(device, pendingIntent)
    }

    private fun isAllwinnerFelDevice(device: UsbDevice): Boolean {
        return device.vendorId == ALLWINNER_FEL_VID && device.productId == ALLWINNER_FEL_PID
    }

    private fun findFelDevice(): UsbDevice? {
        return usbManager.deviceList.values.firstOrNull { isAllwinnerFelDevice(it) }
    }

    private data class FelEndpoints(
        val intf: UsbInterface,
        val outEp: UsbEndpoint,
        val inEp: UsbEndpoint
    )

    private fun findFelEndpoints(device: UsbDevice): FelEndpoints? {
        for (i in 0 until device.interfaceCount) {
            val intf = device.getInterface(i)
            var outEp: UsbEndpoint? = null
            var inEp: UsbEndpoint? = null
            for (j in 0 until intf.endpointCount) {
                val ep = intf.getEndpoint(j)
                if (ep.type != UsbConstants.USB_ENDPOINT_XFER_BULK) continue
                if (ep.direction == UsbConstants.USB_DIR_OUT && outEp == null) {
                    outEp = ep
                } else if (ep.direction == UsbConstants.USB_DIR_IN && inEp == null) {
                    inEp = ep
                }
            }
            if (outEp != null && inEp != null) {
                return FelEndpoints(intf, outEp, inEp)
            }
        }
        return null
    }

    private fun openDevice(device: UsbDevice): Boolean = synchronized(ioLock) {
        if (connection != null && activeDevice?.deviceId == device.deviceId && epOut != null && epIn != null) {
            return true
        }
        closeLocked()

        val eps = findFelEndpoints(device)
        if (eps == null) {
            Log.w(TAG, "No bulk endpoints found on FEL device ${device.deviceName}")
            return false
        }
        val conn = usbManager.openDevice(device)
        if (conn == null) {
            Log.w(TAG, "usbManager.openDevice returned null for FEL ${device.deviceName}")
            return false
        }
        if (!conn.claimInterface(eps.intf, true)) {
            Log.w(TAG, "claimInterface failed for FEL interface ${eps.intf.id}")
            conn.close()
            return false
        }
        activeDevice = device
        connection = conn
        claimedInterface = eps.intf
        epOut = eps.outEp
        epIn = eps.inEp
        Log.i(
            TAG,
            "Opened Allwinner FEL interface #${eps.intf.id} (OUT=0x${eps.outEp.address.toString(16)}, IN=0x${eps.inEp.address.toString(16)})"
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

    // ---- gomobile FELTransport implementation ----

    override fun hasDevice(): Boolean {
        return findFelDevice() != null
    }

    override fun isConnected(): Boolean = synchronized(ioLock) {
        connection != null && epOut != null && epIn != null
    }

    override fun open(): Boolean {
        val dev = findFelDevice() ?: return false
        if (!usbManager.hasPermission(dev)) {
            requestPermission(dev)
            return false
        }
        return openDevice(dev)
    }

    override fun close() = synchronized(ioLock) {
        closeLocked()
    }

    @Throws(Exception::class)
    override fun writeBulk(data: ByteArray?, timeoutMs: Int): Int = synchronized(ioLock) {
        if (data == null || data.isEmpty()) return 0
        val conn = connection ?: throw IOException("USB FEL connection not open")
        val out = epOut ?: throw IOException("USB FEL bulk OUT endpoint missing")
        val timeout = if (timeoutMs > 0) timeoutMs else 10000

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
                throw IOException("USB FEL bulk OUT failed at offset $offset/${data.size} (ret=$sent)")
            }
            if (sent == 0) {
                throw IOException("USB FEL bulk OUT zero-length transfer at offset $offset/${data.size}")
            }
            offset += sent
        }
        offset
    }

    @Throws(Exception::class)
    override fun readBulk(maxLen: Int, timeoutMs: Int): ByteArray = synchronized(ioLock) {
        val conn = connection ?: throw IOException("USB FEL connection not open")
        val inEp = epIn ?: throw IOException("USB FEL bulk IN endpoint missing")
        val want = maxLen.coerceIn(1, MAX_BULK_CHUNK)
        val timeout = if (timeoutMs > 0) timeoutMs else 10000

        val buf = ByteArray(want)
        val n = conn.bulkTransfer(inEp, buf, want, timeout)
        if (n < 0) {
            throw IOException("USB FEL bulk IN timeout or I/O error (ret=$n)")
        }
        if (n == want) buf else buf.copyOf(n)
    }
}
