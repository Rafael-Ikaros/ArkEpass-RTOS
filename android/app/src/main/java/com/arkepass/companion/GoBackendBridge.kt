package com.arkepass.companion

import android.content.Context
import android.content.Intent
import android.content.pm.PackageManager
import android.net.Uri
import android.os.Build
import android.provider.Settings
import android.util.Log
import androidx.core.content.FileProvider
import com.arkepass.arkepassmobile.APKInstaller
import com.arkepass.arkepassmobile.Arkepassmobile
import com.arkepass.arkepassmobile.URLOpener
import java.io.File

/**
 * Thin lifecycle wrapper around the gomobile-compiled Go backend (`arkepass_mobile.aar`).
 */
object GoBackendBridge {
    private const val TAG = "GoBackendBridge"

    @Throws(Exception::class)
    fun start(
        context: Context,
        transport: UsbEpmManager
    ): String {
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

        Arkepassmobile.setAPKInstaller(APKInstaller { apkPath ->
            if (apkPath.isNullOrBlank()) {
                throw IllegalArgumentException("APK 文件路径为空")
            }
            val apkFile = File(apkPath)
            if (!apkFile.isFile) {
                throw IllegalStateException("未找到已下载的 APK 文件: ${apkFile.name}")
            }
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.O &&
                !appCtx.packageManager.canRequestPackageInstalls()
            ) {
                var openedSettings = false
                try {
                    val settingsIntent = Intent(
                        Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES,
                        Uri.parse("package:${appCtx.packageName}")
                    ).apply {
                        addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                    }
                    appCtx.startActivity(settingsIntent)
                    openedSettings = true
                } catch (e: Throwable) {
                    Log.w(TAG, "Failed to open unknown app sources settings", e)
                }
                if (openedSettings) {
                    throw IllegalStateException("请先在系统设置中允许「安装未知应用」，返回后再次点击即可直接安装")
                }
            }

            val contentUri = FileProvider.getUriForFile(
                appCtx,
                "${appCtx.packageName}.fileprovider",
                apkFile
            )
            val installIntent = Intent(Intent.ACTION_VIEW).apply {
                setDataAndType(contentUri, "application/vnd.android.package-archive")
                addFlags(Intent.FLAG_ACTIVITY_NEW_TASK)
                addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
            }
            appCtx.startActivity(installIntent)
        })

        try {
            val pkgInfo = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.TIRAMISU) {
                appCtx.packageManager.getPackageInfo(
                    appCtx.packageName,
                    PackageManager.PackageInfoFlags.of(0)
                )
            } else {
                @Suppress("DEPRECATION")
                appCtx.packageManager.getPackageInfo(appCtx.packageName, 0)
            }
            val rawVer = pkgInfo.versionName?.trim().orEmpty()
            if (rawVer.isNotEmpty()) {
                val normalizedVer = if (rawVer.startsWith("v", ignoreCase = true)) {
                    "v" + rawVer.substring(1)
                } else {
                    "v$rawVer"
                }
                Arkepassmobile.setAppVersion(normalizedVer)
            }
        } catch (e: Throwable) {
            Log.w(TAG, "Failed to inject installed APK version into Go backend", e)
        }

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
