package com.arkepass.companion

import android.annotation.SuppressLint
import android.app.Activity
import android.content.Intent
import android.graphics.Color
import android.net.Uri
import android.os.Bundle
import android.util.Log
import android.view.Gravity
import android.view.View
import android.view.ViewGroup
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
import java.util.concurrent.Executors

class MainActivity : AppCompatActivity() {

    companion object {
        private const val TAG = "ArkEPassMain"
    }

    private lateinit var rootContainer: FrameLayout
    private lateinit var webView: WebView
    private lateinit var statusOverlay: TextView
    private lateinit var usbEpmManager: UsbEpmManager

    private val ioExecutor = Executors.newSingleThreadExecutor()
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

        // Consume system bars & IME insets once here so WebView safe-area-inset-* stays 0
        ViewCompat.setOnApplyWindowInsetsListener(rootContainer) { view, insets ->
            val bars = insets.getInsets(
                WindowInsetsCompat.Type.systemBars() or WindowInsetsCompat.Type.ime()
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
        usbEpmManager.register()
        usbEpmManager.handleUsbIntent(intent)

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
                val url = GoBackendBridge.start(applicationContext, usbEpmManager)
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

    override fun onDestroy() {
        filePathCallback?.onReceiveValue(null)
        filePathCallback = null
        usbEpmManager.unregister()
        if (isFinishing) {
            usbEpmManager.close()
            GoBackendBridge.stop()
        }
        webView.destroy()
        ioExecutor.shutdownNow()
        super.onDestroy()
    }
}
