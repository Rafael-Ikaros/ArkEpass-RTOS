package com.arkepass.companion

import android.content.Context
import android.content.Intent
import android.net.Uri
import android.util.Log
import com.arkepass.arkepassmobile.Arkepassmobile
import com.arkepass.arkepassmobile.URLOpener
import java.io.File

/**
 * Thin lifecycle wrapper around the gomobile-compiled Go backend (`arkepass_mobile.aar`).
 */
object GoBackendBridge {
    private const val TAG = "GoBackendBridge"

    @Throws(Exception::class)
    fun start(context: Context, transport: UsbEpmManager): String {
        val appCtx = context.applicationContext
        Arkepassmobile.setURLOpener(URLOpener { rawUrl ->
            if (rawUrl.isNullOrBlank()) return@URLOpener
            try {
                val intent = Intent(Intent.ACTION_VIEW, Uri.parse(rawUrl)).apply {
                    addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                }
                appCtx.startActivity(intent)
            } catch (e: Throwable) {
                Log.w(TAG, "Failed to open external URL: $rawUrl", e)
            }
        })

        val dataDir = File(appCtx.filesDir, "arkepass_data").apply { mkdirs() }.absolutePath
        val url = Arkepassmobile.startServer(dataDir, transport)
        Log.i(TAG, "Embedded Go WebUI server started at $url")
        return url
    }

    fun triggerProbe() {
        try {
            Arkepassmobile.triggerProbe()
        } catch (e: Throwable) {
            Log.w(TAG, "triggerProbe failed", e)
        }
    }

    fun stop() {
        try {
            Arkepassmobile.stopServer()
        } catch (e: Throwable) {
            Log.w(TAG, "stopServer failed", e)
        }
    }

    fun isRunning(): Boolean {
        return try {
            Arkepassmobile.isRunning()
        } catch (_: Throwable) {
            false
        }
    }
}
