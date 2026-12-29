package com.arkepass.companion

import android.content.Intent
import android.graphics.Color as AndroidColor
import android.net.Uri
import android.os.Bundle
import android.provider.OpenableColumns
import android.util.Log
import androidx.activity.ComponentActivity
import androidx.activity.SystemBarStyle
import androidx.activity.compose.setContent
import androidx.activity.enableEdgeToEdge
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.runtime.SideEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.ui.graphics.toArgb
import androidx.compose.ui.platform.LocalView
import androidx.core.content.FileProvider
import androidx.core.view.WindowCompat
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.lifecycleScope
import com.arkepass.companion.data.AppPrefs
import com.arkepass.companion.data.ArkApiClient
import com.arkepass.companion.ui.ArkEpassApp
import com.arkepass.companion.ui.theme.ArkEpassTheme
import com.arkepass.companion.ui.theme.PrtsDarkColors
import com.arkepass.companion.ui.theme.RhineLightColors
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import java.io.File
import java.io.FileOutputStream

class MainActivity : ComponentActivity() {

    companion object {
        private const val TAG = "ArkEPassMain"
        private const val DOWNLOAD_CACHE_TTL_MS = 24L * 60L * 60L * 1000L
    }

    private lateinit var appPrefs: AppPrefs
    private lateinit var usbEpmManager: UsbEpmManager

    private val apiClientState = mutableStateOf<ArkApiClient?>(null)
    private val backendErrorState = mutableStateOf<String?>(null)
    private val fileRefreshSignal = mutableIntStateOf(0)
    private val themeRefreshSignal = mutableIntStateOf(0)
    private val toastFlow = MutableSharedFlow<String>(extraBufferCapacity = 16)

    private var pendingThemeApplyOnConnect: Boolean = false
    private var pendingUploadDir: String = "1:/"

    private val pickThemeZipLauncher = registerForActivityResult(
        ActivityResultContracts.OpenDocument()
    ) { uri: Uri? ->
        if (uri == null) return@registerForActivityResult
        importThemeZipFromUri(uri, pendingThemeApplyOnConnect)
    }

    private val pickUploadFileLauncher = registerForActivityResult(
        ActivityResultContracts.OpenDocument()
    ) { uri: Uri? ->
        if (uri == null) return@registerForActivityResult
        uploadFileFromUri(pendingUploadDir, uri)
    }

    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        // Read persisted theme synchronously BEFORE first frame to prevent any dark/light flash.
        appPrefs = AppPrefs(applicationContext)
        val initialDark = appPrefs.current.isDark
        enableEdgeToEdge(
            statusBarStyle = if (initialDark) {
                SystemBarStyle.dark(AndroidColor.TRANSPARENT)
            } else {
                SystemBarStyle.light(AndroidColor.TRANSPARENT, AndroidColor.TRANSPARENT)
            },
            navigationBarStyle = if (initialDark) {
                SystemBarStyle.dark(AndroidColor.TRANSPARENT)
            } else {
                SystemBarStyle.light(AndroidColor.TRANSPARENT, AndroidColor.TRANSPARENT)
            },
        )

        usbEpmManager = UsbEpmManager(this) {
            GoBackendBridge.triggerProbe()
        }
        usbEpmManager.register()
        usbEpmManager.handleUsbIntent(intent)

        startGoBackend()
        cleanupStaleDownloadCacheAsync()

        setContent {
            val prefs by appPrefs.state.collectAsStateWithLifecycle()
            val isDark = prefs.isDark
            val view = LocalView.current

            SideEffect {
                val bgArgb = if (isDark) PrtsDarkColors.bg.toArgb() else RhineLightColors.bg.toArgb()
                window.decorView.setBackgroundColor(bgArgb)
                WindowCompat.getInsetsController(window, view).apply {
                    isAppearanceLightStatusBars = !isDark
                    isAppearanceLightNavigationBars = !isDark
                }
            }

            ArkEpassTheme(isDark = isDark) {
                ArkEpassApp(
                    appPrefs = appPrefs,
                    api = apiClientState.value,
                    backendError = backendErrorState.value,
                    fileRefreshSignal = fileRefreshSignal.intValue,
                    themeRefreshSignal = themeRefreshSignal.intValue,
                    externalMessages = toastFlow,
                    onRetryBackend = { startGoBackend() },
                    onRetryUsb = { usbEpmManager.retryPermissionAndConnect() },
                    onPickThemeZip = { applyOnConnect ->
                        pendingThemeApplyOnConnect = applyOnConnect
                        pickThemeZipLauncher.launch(arrayOf("application/zip", "application/octet-stream", "*/*"))
                    },
                    onPickUploadFile = { targetDir ->
                        pendingUploadDir = targetDir
                        pickUploadFileLauncher.launch(arrayOf("*/*"))
                    },
                    onDownloadFile = { devicePath, fileName ->
                        downloadAndShareDeviceFile(devicePath, fileName)
                    },
                    onExitApp = { finish() },
                )
            }
        }
    }

    private fun startGoBackend() {
        backendErrorState.value = null
        lifecycleScope.launch(Dispatchers.IO) {
            try {
                val url = GoBackendBridge.start(applicationContext, usbEpmManager)
                val client = ArkApiClient(url)
                withContext(Dispatchers.Main) {
                    if (!isDestroyed && !isFinishing) {
                        apiClientState.value = client
                        GoBackendBridge.triggerProbe()
                    }
                }
            } catch (e: Throwable) {
                Log.e(TAG, "Failed to start Go backend", e)
                withContext(Dispatchers.Main) {
                    if (!isDestroyed && !isFinishing) {
                        backendErrorState.value = e.message ?: e.javaClass.simpleName
                    }
                }
            }
        }
    }

    private fun resolveDisplayName(uri: Uri, fallback: String): String {
        return try {
            contentResolver.query(uri, arrayOf(OpenableColumns.DISPLAY_NAME), null, null, null)?.use { cursor ->
                if (cursor.moveToFirst()) {
                    val idx = cursor.getColumnIndex(OpenableColumns.DISPLAY_NAME)
                    if (idx >= 0) {
                        cursor.getString(idx)?.trim()?.takeIf { it.isNotEmpty() }
                    } else null
                } else null
            } ?: fallback
        } catch (_: Throwable) {
            fallback
        }
    }

    private fun importThemeZipFromUri(uri: Uri, applyOnConnect: Boolean) {
        val api = apiClientState.value
        if (api == null) {
            toastFlow.tryEmit("后端服务尚未就绪")
            return
        }
        val fileName = resolveDisplayName(uri, "custom_theme.zip")
        toastFlow.tryEmit("正在导入主题包 $fileName…")
        lifecycleScope.launch(Dispatchers.IO) {
            try {
                val input = contentResolver.openInputStream(uri)
                    ?: throw IllegalStateException("无法读取所选文件")
                val res = input.use { stream ->
                    api.importThemeZip(
                        fileName = fileName,
                        inputStream = stream,
                        apply = applyOnConnect,
                        selectForFlash = !applyOnConnect,
                    )
                }
                withContext(Dispatchers.Main) {
                    themeRefreshSignal.intValue += 1
                    toastFlow.tryEmit(res.message.ifBlank { "已导入自定义主题 $fileName" })
                }
            } catch (e: Throwable) {
                Log.w(TAG, "importThemeZip failed", e)
                toastFlow.tryEmit("导入主题包失败: ${e.message ?: "未知错误"}")
            }
        }
    }

    private fun uploadFileFromUri(targetDir: String, uri: Uri) {
        val api = apiClientState.value
        if (api == null) {
            toastFlow.tryEmit("后端服务尚未就绪")
            return
        }
        val fileName = resolveDisplayName(uri, "upload.bin")
        toastFlow.tryEmit("正在上传 $fileName…")
        lifecycleScope.launch(Dispatchers.IO) {
            try {
                val input = contentResolver.openInputStream(uri)
                    ?: throw IllegalStateException("无法读取所选文件")
                val res = input.use { stream ->
                    api.uploadFile(targetDir, fileName, stream)
                }
                withContext(Dispatchers.Main) {
                    fileRefreshSignal.intValue += 1
                    toastFlow.tryEmit(res.message.ifBlank { "已上传 $fileName" })
                }
            } catch (e: Throwable) {
                Log.w(TAG, "uploadFile failed", e)
                toastFlow.tryEmit("上传失败: ${e.message ?: "未知错误"}")
            }
        }
    }

    private fun downloadAndShareDeviceFile(devicePath: String, fileName: String) {
        val api = apiClientState.value
        if (api == null) {
            toastFlow.tryEmit("后端服务尚未就绪")
            return
        }
        val safeName = fileName.replace(Regex("[\\\\/:*?\"<>|]"), "_").ifBlank { "download.bin" }
        toastFlow.tryEmit("正在下载 $safeName…")
        lifecycleScope.launch(Dispatchers.IO) {
            try {
                val dlDir = File(cacheDir, "downloads").apply { mkdirs() }
                val outFile = File(dlDir, safeName)
                FileOutputStream(outFile).use { fos ->
                    api.downloadFileToStream(devicePath, fos)
                }
                val contentUri = FileProvider.getUriForFile(
                    applicationContext,
                    "${applicationContext.packageName}.fileprovider",
                    outFile,
                )
                val mime = contentResolver.getType(contentUri) ?: "application/octet-stream"
                val shareIntent = Intent(Intent.ACTION_SEND).apply {
                    type = mime
                    putExtra(Intent.EXTRA_STREAM, contentUri)
                    addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION)
                }
                withContext(Dispatchers.Main) {
                    if (!isDestroyed && !isFinishing) {
                        toastFlow.tryEmit("已下载 $safeName")
                        startActivity(Intent.createChooser(shareIntent, "分享或保存 $safeName"))
                    }
                }
            } catch (e: Throwable) {
                Log.w(TAG, "downloadAndShareDeviceFile failed", e)
                toastFlow.tryEmit("下载失败: ${e.message ?: "未知错误"}")
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        usbEpmManager.handleUsbIntent(intent)
    }

    override fun onResume() {
        super.onResume()
        usbEpmManager.scanAndConnect(requestPermissionIfNeeded = false)
        if (GoBackendBridge.isRunning()) {
            GoBackendBridge.triggerProbe()
        }
    }

    private fun cleanupStaleDownloadCacheAsync() {
        lifecycleScope.launch(Dispatchers.IO) {
            cleanupStaleDownloadCache()
        }
    }

    private fun cleanupStaleDownloadCache() {
        try {
            val dlDir = File(cacheDir, "downloads")
            if (!dlDir.isDirectory) return
            val cutoff = System.currentTimeMillis() - DOWNLOAD_CACHE_TTL_MS
            dlDir.listFiles()?.forEach { f ->
                if (f.isFile && f.lastModified() < cutoff) {
                    f.delete()
                }
            }
        } catch (e: Throwable) {
            Log.w(TAG, "cleanupStaleDownloadCache failed", e)
        }
    }

    override fun onDestroy() {
        usbEpmManager.unregister()
        if (isFinishing) {
            cleanupStaleDownloadCache()
            usbEpmManager.close()
            GoBackendBridge.stop()
        }
        super.onDestroy()
    }
}
