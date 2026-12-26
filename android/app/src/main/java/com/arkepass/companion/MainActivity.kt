package com.arkepass.companion

import android.annotation.SuppressLint
import android.app.Activity
import android.content.ContentValues
import android.content.Intent
import android.graphics.Color
import android.net.Uri
import android.os.Build
import android.os.Bundle
import android.os.Environment
import android.provider.MediaStore
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
import android.webkit.URLUtil
import android.webkit.ValueCallback
import android.webkit.WebChromeClient
import android.webkit.WebResourceRequest
import android.webkit.WebSettings
import android.webkit.WebView
import android.webkit.WebViewClient
import android.widget.FrameLayout
import android.widget.TextView
import android.widget.Toast
import androidx.activity.OnBackPressedCallback
import androidx.activity.result.contract.ActivityResultContracts
import androidx.appcompat.app.AppCompatActivity
import androidx.core.view.ViewCompat
import androidx.core.view.WindowCompat
import androidx.core.view.WindowInsetsCompat
import androidx.core.view.WindowInsetsControllerCompat
import java.io.File
import java.io.FileOutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLDecoder
import java.util.concurrent.Executors

class MainActivity : AppCompatActivity() {

    companion object {
        private const val TAG = "ArkEPassMain"
    }

    private lateinit var rootContainer: FrameLayout
    private lateinit var webView: WebView
    private lateinit var statusOverlay: TextView
    private lateinit var usbEpmManager: UsbEpmManager
    private lateinit var usbFelManager: UsbFelManager

    private val ioExecutor = Executors.newSingleThreadExecutor()
    private val downloadExecutor = Executors.newSingleThreadExecutor()
    private var filePathCallback: ValueCallback<Array<Uri>>? = null
    private var lastBackPressMs: Long = 0L

    private val fileChooserLauncher = registerForActivityResult(
        ActivityResultContracts.StartActivityForResult()
    ) { result ->
        val callback = filePathCallback
        filePathCallback = null
        if (callback == null) return@registerForActivityResult

        if (result.resultCode != Activity.RESULT_OK || result.data == null) {
            callback.onReceiveValue(null)
            return@registerForActivityResult
        }

        val data = result.data!!
        val uris = mutableListOf<Uri>()
        data.clipData?.let { clip ->
            for (i in 0 until clip.itemCount) {
                clip.getItemAt(i).uri?.let { uris.add(it) }
            }
        }
        if (uris.isEmpty()) {
            data.data?.let { uris.add(it) }
        }
        callback.onReceiveValue(if (uris.isEmpty()) null else uris.toTypedArray())
    }

    @SuppressLint("SetJavaScriptEnabled")
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)

        // Enable consistent edge-to-edge across Android 8–15 & OEM ROMs so system bar insets
        // are applied exactly once by rootContainer and never double-padded by WebView.
        WindowCompat.setDecorFitsSystemWindows(window, false)
        WindowInsetsControllerCompat(window, window.decorView).apply {
            isAppearanceLightStatusBars = false
            isAppearanceLightNavigationBars = false
        }

        rootContainer = FrameLayout(this).apply {
            setBackgroundColor(Color.parseColor("#111827"))
            layoutParams = ViewGroup.LayoutParams(
                ViewGroup.LayoutParams.MATCH_PARENT,
                ViewGroup.LayoutParams.MATCH_PARENT
            )
        }

        // Consume system bars, display cutouts (notch/punch-hole) & IME insets once here
        // so WebView content is never obscured and safe-area-inset-* stays 0.
        ViewCompat.setOnApplyWindowInsetsListener(rootContainer) { view, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or
                    WindowInsetsCompat.Type.displayCutout() or
                    WindowInsetsCompat.Type.ime()
            )
            view.setPadding(bars.left, bars.top, bars.right, bars.bottom)
            WindowInsetsCompat.CONSUMED
        }

        webView = WebView(this).apply {
            setBackgroundColor(Color.parseColor("#0B0F17"))
            isVerticalScrollBarEnabled = false
            isHorizontalScrollBarEnabled = false
            overScrollMode = View.OVER_SCROLL_NEVER
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
            settings.apply {
                javaScriptEnabled = true
                domStorageEnabled = true
                allowFileAccess = true
                allowContentAccess = true
                useWideViewPort = true
                loadWithOverviewMode = true
                builtInZoomControls = false
                displayZoomControls = false
                cacheMode = WebSettings.LOAD_DEFAULT
            }
            webViewClient = object : WebViewClient() {
                override fun shouldOverrideUrlLoading(
                    view: WebView?,
                    request: WebResourceRequest?
                ): Boolean {
                    val uri = request?.url ?: return false
                    val host = uri.host.orEmpty()
                    if (host == "127.0.0.1" || host == "localhost") {
                        return false
                    }
                    try {
                        startActivity(Intent(Intent.ACTION_VIEW, uri))
                    } catch (e: Throwable) {
                        Log.w(TAG, "Cannot open external URI: $uri", e)
                    }
                    return true
                }

                override fun onPageFinished(view: WebView?, url: String?) {
                    super.onPageFinished(view, url)
                    statusOverlay.visibility = View.GONE
                }
            }
            webChromeClient = object : WebChromeClient() {
                override fun onShowFileChooser(
                    webView: WebView?,
                    filePathCallback: ValueCallback<Array<Uri>>?,
                    fileChooserParams: FileChooserParams?
                ): Boolean {
                    this@MainActivity.filePathCallback?.onReceiveValue(null)
                    this@MainActivity.filePathCallback = filePathCallback

                    val pickerIntent = try {
                        fileChooserParams?.createIntent()?.apply {
                            addCategory(Intent.CATEGORY_OPENABLE)
                        } ?: Intent(Intent.ACTION_GET_CONTENT).apply {
                            addCategory(Intent.CATEGORY_OPENABLE)
                            type = "*/*"
                        }
                    } catch (_: Throwable) {
                        Intent(Intent.ACTION_GET_CONTENT).apply {
                            addCategory(Intent.CATEGORY_OPENABLE)
                            type = "*/*"
                        }
                    }

                    return try {
                        fileChooserLauncher.launch(pickerIntent)
                        true
                    } catch (e: Throwable) {
                        Log.e(TAG, "Failed to launch file chooser", e)
                        this@MainActivity.filePathCallback = null
                        false
                    }
                }
            }
            setDownloadListener { url, _, contentDisposition, mimeType, _ ->
                if (url.isNullOrBlank()) return@setDownloadListener
                downloadToSystemDownloads(url, contentDisposition, mimeType)
            }
        }

        statusOverlay = TextView(this).apply {
            text = "正在启动 EP设备管理器..."
            setTextColor(Color.parseColor("#C9D1D9"))
            textSize = 15f
            gravity = Gravity.CENTER
            setBackgroundColor(Color.parseColor("#0B0F17"))
            layoutParams = FrameLayout.LayoutParams(
                FrameLayout.LayoutParams.MATCH_PARENT,
                FrameLayout.LayoutParams.MATCH_PARENT
            )
        }

        rootContainer.addView(webView)
        rootContainer.addView(statusOverlay)
        setContentView(rootContainer)

        usbEpmManager = UsbEpmManager(this) {
            GoBackendBridge.triggerProbe()
        }
        usbFelManager = UsbFelManager(this) {
            GoBackendBridge.triggerProbe()
        }
        usbEpmManager.register()
        usbFelManager.register()
        usbEpmManager.handleUsbIntent(intent)
        usbFelManager.handleUsbIntent(intent)

        onBackPressedDispatcher.addCallback(this, object : OnBackPressedCallback(true) {
            override fun handleOnBackPressed() {
                if (statusOverlay.visibility == View.VISIBLE) {
                    finish()
                    return
                }
                webView.evaluateJavascript(
                    "(function(){try{return window.__epHandleBack?window.__epHandleBack():'none';}catch(e){return 'none';}})()"
                ) { raw ->
                    val action = raw?.trim()?.trim('"') ?: "none"
                    when (action) {
                        "handled" -> Unit
                        "exit" -> finish()
                        else -> {
                            if (webView.canGoBack()) {
                                webView.goBack()
                            } else {
                                val now = System.currentTimeMillis()
                                if (now - lastBackPressMs < 2000L) {
                                    finish()
                                } else {
                                    lastBackPressMs = now
                                    Toast.makeText(
                                        this@MainActivity,
                                        "再按一次退出 EP设备管理器",
                                        Toast.LENGTH_SHORT
                                    ).show()
                                }
                            }
                        }
                    }
                }
            }
        })

        startGoBackendAndLoad()
    }

    private fun startGoBackendAndLoad() {
        ioExecutor.execute {
            try {
                val url = GoBackendBridge.start(applicationContext, usbEpmManager, usbFelManager)
                runOnUiThread {
                    if (!isDestroyed && !isFinishing) {
                        webView.loadUrl(url)
                        GoBackendBridge.triggerProbe()
                    }
                }
            } catch (e: Throwable) {
                Log.e(TAG, "Failed to start Go backend", e)
                runOnUiThread {
                    statusOverlay.visibility = View.VISIBLE
                    statusOverlay.text = "EP设备管理器 后端启动失败:\n${e.message ?: e.javaClass.simpleName}"
                }
            }
        }
    }

    private fun resolveDownloadFileName(url: String, contentDisposition: String?, mimeType: String?): String {
        if (!contentDisposition.isNullOrBlank()) {
            val utf8Match = Regex("filename\\*=UTF-8''([^;\\r\\n]+)", RegexOption.IGNORE_CASE)
                .find(contentDisposition)
            if (utf8Match != null) {
                try {
                    val decoded = URLDecoder.decode(utf8Match.groupValues[1].trim(), "UTF-8")
                    if (decoded.isNotBlank()) return decoded
                } catch (_: Throwable) {
                }
            }
        }
        val queryPath = Uri.parse(url).getQueryParameter("path")
        if (!queryPath.isNullOrBlank()) {
            val base = queryPath.replace('\\', '/').substringAfterLast('/').trim()
            if (base.isNotBlank()) return base
        }
        val guessed = URLUtil.guessFileName(url, contentDisposition, mimeType)
        return guessed.ifBlank { "arkepass_download.bin" }
    }

    private fun downloadToSystemDownloads(url: String, contentDisposition: String?, mimeType: String?) {
        val fileName = resolveDownloadFileName(url, contentDisposition, mimeType)
        val safeMime = if (!mimeType.isNullOrBlank()) mimeType else "application/octet-stream"
        runOnUiThread {
            Toast.makeText(this, "正在下载: $fileName", Toast.LENGTH_SHORT).show()
        }
        downloadExecutor.execute {
            var conn: HttpURLConnection? = null
            try {
                conn = (URL(url).openConnection() as HttpURLConnection).apply {
                    connectTimeout = 10000
                    readTimeout = 30000
                    instanceFollowRedirects = true
                }
                val code = conn.responseCode
                if (code !in 200..299) {
                    throw IllegalStateException("HTTP $code")
                }
                val input = conn.inputStream
                val savedDesc: String
                if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.Q) {
                    val resolver = applicationContext.contentResolver
                    val values = ContentValues().apply {
                        put(MediaStore.Downloads.DISPLAY_NAME, fileName)
                        put(MediaStore.Downloads.MIME_TYPE, safeMime)
                        put(MediaStore.Downloads.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS)
                        put(MediaStore.Downloads.IS_PENDING, 1)
                    }
                    val itemUri = resolver.insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, values)
                        ?: throw IllegalStateException("无法创建下载目录文件")
                    try {
                        resolver.openOutputStream(itemUri)?.use { out ->
                            input.copyTo(out)
                        } ?: throw IllegalStateException("无法写入下载文件")
                        values.clear()
                        values.put(MediaStore.Downloads.IS_PENDING, 0)
                        resolver.update(itemUri, values, null, null)
                    } catch (e: Throwable) {
                        resolver.delete(itemUri, null, null)
                        throw e
                    }
                    savedDesc = "Downloads/$fileName"
                } else {
                    @Suppress("DEPRECATION")
                    val dir = Environment.getExternalStoragePublicDirectory(Environment.DIRECTORY_DOWNLOADS)
                    dir.mkdirs()
                    val outFile = File(dir, fileName)
                    FileOutputStream(outFile).use { out ->
                        input.copyTo(out)
                    }
                    savedDesc = outFile.absolutePath
                }
                Log.i(TAG, "Saved downloaded file to $savedDesc")
                runOnUiThread {
                    if (!isDestroyed && !isFinishing) {
                        Toast.makeText(this, "已保存到下载目录: $fileName", Toast.LENGTH_LONG).show()
                    }
                }
            } catch (e: Throwable) {
                Log.w(TAG, "WebView download failed for $url", e)
                runOnUiThread {
                    if (!isDestroyed && !isFinishing) {
                        Toast.makeText(
                            this,
                            "下载失败 ($fileName): ${e.message ?: e.javaClass.simpleName}",
                            Toast.LENGTH_LONG
                        ).show()
                    }
                }
            } finally {
                conn?.disconnect()
            }
        }
    }

    override fun onNewIntent(intent: Intent) {
        super.onNewIntent(intent)
        setIntent(intent)
        usbEpmManager.handleUsbIntent(intent)
        usbFelManager.handleUsbIntent(intent)
    }

    override fun onResume() {
        super.onResume()
        usbEpmManager.scanAndConnect(requestPermissionIfNeeded = false)
        usbFelManager.scanAndConnect(requestPermissionIfNeeded = false)
        if (GoBackendBridge.isRunning()) {
            GoBackendBridge.triggerProbe()
        }
    }

    override fun onDestroy() {
        filePathCallback?.onReceiveValue(null)
        filePathCallback = null
        usbEpmManager.unregister()
        usbFelManager.unregister()
        if (isFinishing) {
            usbEpmManager.close()
            usbFelManager.close()
            GoBackendBridge.stop()
        }
        webView.destroy()
        ioExecutor.shutdownNow()
        downloadExecutor.shutdownNow()
        super.onDestroy()
    }
}
