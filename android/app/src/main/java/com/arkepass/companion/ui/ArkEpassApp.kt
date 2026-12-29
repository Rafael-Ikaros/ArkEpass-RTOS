package com.arkepass.companion.ui

import androidx.activity.compose.BackHandler
import androidx.compose.animation.Crossfade
import androidx.compose.animation.core.tween
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.WindowInsets
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.ime
import androidx.compose.foundation.layout.imePadding
import androidx.compose.foundation.layout.navigationBarsPadding
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.statusBarsPadding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.rounded.Refresh
import androidx.compose.material3.Icon
import androidx.compose.material3.IconButton
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Snackbar
import androidx.compose.material3.SnackbarDuration
import androidx.compose.material3.SnackbarHost
import androidx.compose.material3.SnackbarHostState
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableLongStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalDensity
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.lifecycle.Lifecycle
import androidx.lifecycle.compose.LocalLifecycleOwner
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import androidx.lifecycle.repeatOnLifecycle
import com.arkepass.companion.data.AppPrefs
import com.arkepass.companion.data.AppPrefsState
import com.arkepass.companion.data.AppStateSnapshot
import com.arkepass.companion.data.ArkApiClient
import com.arkepass.companion.data.ThemeListResponse
import com.arkepass.companion.ui.components.ArkCard
import com.arkepass.companion.ui.components.ArkOutlinedButton
import com.arkepass.companion.ui.components.ArkProgressBanner
import com.arkepass.companion.ui.screens.AssetsScreen
import com.arkepass.companion.ui.screens.FilesScreen
import com.arkepass.companion.ui.screens.OverviewScreen
import com.arkepass.companion.ui.screens.UpdateScreen
import com.arkepass.companion.ui.theme.ArkTheme
import kotlinx.coroutines.delay
import kotlinx.coroutines.flow.Flow
import kotlinx.coroutines.isActive
import kotlinx.coroutines.launch

private data class NavTabSpec(
    val id: String,
    val num: String,
    val label: String,
    val headerTitle: String,
)

private val NAV_TABS = listOf(
    NavTabSpec(AppPrefsState.TAB_OVERVIEW, "01", "概览", "设备概览"),
    NavTabSpec(AppPrefsState.TAB_ASSETS, "02", "素材", "素材中心"),
    NavTabSpec(AppPrefsState.TAB_FILES, "03", "文件", "设备文件"),
    NavTabSpec(AppPrefsState.TAB_UPDATE, "04", "升级", "更新与 OTA"),
)

@Composable
fun ArkEpassApp(
    appPrefs: AppPrefs,
    api: ArkApiClient?,
    backendError: String?,
    fileRefreshSignal: Int,
    themeRefreshSignal: Int,
    externalMessages: Flow<String>,
    onRetryBackend: () -> Unit,
    onRetryUsb: () -> Unit,
    onPickThemeZip: (applyOnConnect: Boolean) -> Unit,
    onPickUploadFile: (targetDir: String) -> Unit,
    onDownloadFile: (devicePath: String, fileName: String) -> Unit,
    onExitApp: () -> Unit,
) {
    val c = ArkTheme.colors
    val prefs by appPrefs.state.collectAsStateWithLifecycle()
    val scope = rememberCoroutineScope()
    val lifecycleOwner = LocalLifecycleOwner.current
    val snackbarHostState = remember { SnackbarHostState() }

    var appState by remember { mutableStateOf(AppStateSnapshot()) }
    var themesResponse by remember { mutableStateOf<ThemeListResponse?>(null) }
    var lastLogSeq by remember { mutableIntStateOf(0) }
    var lastBackPressMs by remember { mutableLongStateOf(0L) }
    var restoredSelectedDevice by remember { mutableStateOf(false) }
    var syncedAppsToSdForSession by remember { mutableStateOf(false) }
    var mirrorOverrideUntilMs by remember { mutableLongStateOf(0L) }

    val density = LocalDensity.current
    val imeVisible = WindowInsets.ime.getBottom(density) > 0

    fun showToast(msg: String) {
        val text = msg.trim()
        if (text.isEmpty()) return
        scope.launch {
            snackbarHostState.currentSnackbarData?.dismiss()
            snackbarHostState.showSnackbar(
                message = text,
                duration = SnackbarDuration.Short,
            )
        }
    }

    suspend fun pollOnce() {
        val client = api ?: return
        try {
            val snap = client.getState(lastLogSeq)
            appState = snap
            if (snap.logs.isNotEmpty()) {
                lastLogSeq = maxOf(lastLogSeq, snap.logs.maxOf { it.seq })
            }
            // Keep backend mirror_prefix as source of truth outside the optimistic override window
            val nowMs = System.currentTimeMillis()
            if (nowMs > mirrorOverrideUntilMs) {
                snap.update?.config?.mirrorPrefix?.let { backendMirror ->
                    if (backendMirror != appPrefs.current.mirrorPrefix) {
                        appPrefs.setMirrorPrefix(backendMirror)
                    }
                }
            }
            // Restore persisted selectedDeviceId once on first server-ready poll
            if (!restoredSelectedDevice && snap.epm.devices.isNotEmpty()) {
                restoredSelectedDevice = true
                val savedDevId = appPrefs.current.selectedDeviceId
                if (savedDevId.isNotBlank() &&
                    savedDevId != snap.epm.selectedId &&
                    snap.epm.devices.any { it.id == savedDevId }
                ) {
                    try {
                        client.selectDevice(savedDevId)
                    } catch (_: Throwable) {
                    }
                }
            }
            // Sync persisted installToSd to Go backend /api/apps/target once per connect/mount
            if (!snap.epm.connected || !snap.epm.sdMounted) {
                syncedAppsToSdForSession = false
            } else if (!syncedAppsToSdForSession) {
                syncedAppsToSdForSession = true
                val wantSd = appPrefs.current.installToSd
                if (wantSd != snap.apps.toSd) {
                    try {
                        client.setAppsTargetSd(wantSd)
                    } catch (_: Throwable) {
                    }
                }
            }
        } catch (_: Throwable) {
            // Ignore transient loopback poll errors
        }
    }

    suspend fun refreshThemesOnce() {
        val client = api ?: return
        try {
            themesResponse = client.listThemes()
        } catch (_: Throwable) {
        }
    }

    // Collect external toast/feedback messages emitted by MainActivity (SAF uploads/downloads)
    LaunchedEffect(externalMessages) {
        externalMessages.collect { msg ->
            showToast(msg)
        }
    }

    // Lifecycle-aware 1.5s state polling: runs ONLY while Activity is RESUMED
    LaunchedEffect(lifecycleOwner, api) {
        if (api == null) return@LaunchedEffect
        lifecycleOwner.lifecycle.repeatOnLifecycle(Lifecycle.State.RESUMED) {
            while (isActive) {
                pollOnce()
                delay(1500L)
            }
        }
    }

    // Load themes on server ready or after custom theme zip import
    LaunchedEffect(api?.baseUrl, themeRefreshSignal) {
        if (api != null) {
            refreshThemesOnce()
        }
    }

    // Double-press back to exit; non-overview tabs return to Overview first
    BackHandler {
        if (prefs.lastTab != AppPrefsState.TAB_OVERVIEW) {
            appPrefs.setLastTab(AppPrefsState.TAB_OVERVIEW)
        } else {
            val now = System.currentTimeMillis()
            if (now - lastBackPressMs < 2000L) {
                onExitApp()
            } else {
                lastBackPressMs = now
                showToast("再按一次退出 EP设备管理器")
            }
        }
    }

    val activeTabSpec = remember(prefs.lastTab) {
        NAV_TABS.firstOrNull { it.id == prefs.lastTab } ?: NAV_TABS.first()
    }

    Scaffold(
        modifier = Modifier
            .fillMaxSize()
            .background(c.bg),
        containerColor = c.bg,
        contentWindowInsets = WindowInsets(0, 0, 0, 0),
        snackbarHost = {
            SnackbarHost(
                hostState = snackbarHostState,
                modifier = Modifier
                    .imePadding()
                    .padding(horizontal = 12.dp, vertical = 8.dp),
            ) { data ->
                Snackbar(
                    shape = RoundedCornerShape(2.dp),
                    containerColor = c.termBg,
                    contentColor = c.termText,
                    modifier = Modifier.border(1.dp, c.accent, RoundedCornerShape(2.dp)),
                ) {
                    Text(
                        text = data.visuals.message,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 12.sp,
                        color = c.termText,
                    )
                }
            }
        },
        topBar = {
            ArkTopBar(
                tabNum = activeTabSpec.num,
                tabTitle = activeTabSpec.headerTitle,
                isDark = prefs.isDark,
                connected = appState.isConnected,
                onToggleTheme = {
                    val next = appPrefs.toggleUiTheme()
                    showToast(if (next == AppPrefsState.THEME_PRTS) "已切换 PRTS 深色主题" else "已切换莱茵浅色主题")
                },
                onProbe = {
                    onRetryUsb()
                    scope.launch {
                        try {
                            api?.probeAll()
                            showToast("正在重新探测设备…")
                            pollOnce()
                        } catch (e: Throwable) {
                            showToast("探测失败: ${e.message}")
                        }
                    }
                },
            )
        },
        bottomBar = {
            if (!imeVisible) {
                ArkBottomNavBar(
                    activeTab = prefs.lastTab,
                    onSelectTab = { appPrefs.setLastTab(it) },
                )
            }
        },
    ) { innerPadding ->
        Column(
            modifier = Modifier
                .fillMaxSize()
                .padding(innerPadding)
                .imePadding(),
        ) {
            if (backendError != null) {
                Box(modifier = Modifier.padding(12.dp)) {
                    ArkCard(accentTop = true) {
                        Text(
                            text = "本地核心服务启动失败",
                            style = MaterialTheme.typography.titleMedium,
                            color = c.danger,
                        )
                        Text(
                            text = backendError,
                            style = MaterialTheme.typography.bodySmall,
                            color = c.muted,
                        )
                        ArkOutlinedButton(
                            text = "重试启动",
                            onClick = onRetryBackend,
                        )
                    }
                }
            } else if (api == null) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 12.dp, vertical = 6.dp),
                ) {
                    ArkProgressBanner(pct = 20, stage = "正在初始化本地核心服务…")
                }
            }

            if (appState.busy) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(horizontal = 12.dp, vertical = 6.dp),
                ) {
                    ArkProgressBanner(
                        pct = appState.progress.pct,
                        stage = appState.progress.stage,
                    )
                }
            }

            Crossfade(
                targetState = prefs.lastTab,
                animationSpec = tween(durationMillis = 150),
                modifier = Modifier.weight(1f),
                label = "arkTabCrossfade",
            ) { tab ->
                when (tab) {
                    AppPrefsState.TAB_ASSETS -> AssetsScreen(
                        state = appState,
                        prefs = prefs,
                        appPrefs = appPrefs,
                        api = api,
                        themesResponse = themesResponse,
                        onRefreshState = { scope.launch { pollOnce() } },
                        onRefreshThemes = { scope.launch { refreshThemesOnce() } },
                        onPickThemeZip = { onPickThemeZip(appState.epm.connected) },
                        onToast = ::showToast,
                    )

                    AppPrefsState.TAB_FILES -> FilesScreen(
                        state = appState,
                        prefs = prefs,
                        appPrefs = appPrefs,
                        api = api,
                        refreshSignal = fileRefreshSignal,
                        onPickUploadFile = onPickUploadFile,
                        onDownloadFile = onDownloadFile,
                        onToast = ::showToast,
                    )

                    AppPrefsState.TAB_UPDATE -> UpdateScreen(
                        state = appState,
                        prefs = prefs,
                        appPrefs = appPrefs,
                        api = api,
                        onMirrorChanged = { prefix ->
                            mirrorOverrideUntilMs = System.currentTimeMillis() + 4_000L
                            appPrefs.setMirrorPrefix(prefix)
                        },
                        onRefreshState = { scope.launch { pollOnce() } },
                        onToast = ::showToast,
                    )

                    else -> OverviewScreen(
                        state = appState,
                        appPrefs = appPrefs,
                        api = api,
                        onRefreshState = { scope.launch { pollOnce() } },
                        onRetryUsb = onRetryUsb,
                        onToast = ::showToast,
                    )
                }
            }
        }
    }
}

@Composable
private fun ArkTopBar(
    tabNum: String,
    tabTitle: String,
    isDark: Boolean,
    connected: Boolean,
    onToggleTheme: () -> Unit,
    onProbe: () -> Unit,
) {
    val c = ArkTheme.colors
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .background(c.surface)
            .statusBarsPadding(),
    ) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .height(50.dp)
                .padding(horizontal = 12.dp),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.SpaceBetween,
        ) {
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(7.dp),
                modifier = Modifier.weight(1f),
            ) {
                Box(
                    modifier = Modifier
                        .size(26.dp)
                        .background(c.accent, RoundedCornerShape(2.dp)),
                    contentAlignment = Alignment.Center,
                ) {
                    Text(
                        text = "EP",
                        fontFamily = FontFamily.Monospace,
                        fontWeight = FontWeight.ExtraBold,
                        fontSize = 11.sp,
                        color = c.onAccent,
                    )
                }
                Text(
                    text = "$tabNum //",
                    fontFamily = FontFamily.Monospace,
                    fontWeight = FontWeight.Bold,
                    fontSize = 12.sp,
                    color = c.accent,
                    maxLines = 1,
                )
                Text(
                    text = tabTitle,
                    style = MaterialTheme.typography.titleMedium,
                    color = c.text,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }

            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                // Instant Rhine Light / PRTS Dark Toggle
                Surface(
                    shape = RoundedCornerShape(2.dp),
                    color = c.surfaceSub,
                    border = BorderStroke(1.dp, c.borderStrong),
                    modifier = Modifier.clickable { onToggleTheme() },
                ) {
                    Text(
                        text = if (isDark) "PRTS 深色" else "莱茵浅色",
                        modifier = Modifier.padding(horizontal = 8.dp, vertical = 5.dp),
                        fontSize = 11.5.sp,
                        fontWeight = FontWeight.SemiBold,
                        color = c.text,
                    )
                }

                // Live Connection Pill
                Row(
                    modifier = Modifier
                        .background(if (connected) c.okSoft else c.surfaceSub, RoundedCornerShape(2.dp))
                        .border(
                            1.dp,
                            if (connected) c.ok.copy(alpha = 0.5f) else c.border,
                            RoundedCornerShape(2.dp),
                        )
                        .padding(horizontal = 7.dp, vertical = 5.dp),
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(4.dp),
                ) {
                    Box(
                        modifier = Modifier
                            .size(6.dp)
                            .clip(CircleShape)
                            .background(if (connected) c.ok else c.dim)
                    )
                    Text(
                        text = if (connected) "EPM" else "离线",
                        fontFamily = FontFamily.Monospace,
                        fontSize = 10.5.sp,
                        fontWeight = FontWeight.SemiBold,
                        color = if (connected) c.ok else c.muted,
                    )
                }

                IconButton(
                    onClick = onProbe,
                    modifier = Modifier.size(34.dp),
                ) {
                    Icon(
                        imageVector = Icons.Rounded.Refresh,
                        contentDescription = "重新探测",
                        tint = c.muted,
                        modifier = Modifier.size(19.dp),
                    )
                }
            }
        }
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(1.dp)
                .background(c.border)
        )
    }
}

@Composable
private fun ArkBottomNavBar(
    activeTab: String,
    onSelectTab: (String) -> Unit,
) {
    val c = ArkTheme.colors
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .background(c.surface)
            .navigationBarsPadding(),
    ) {
        Box(
            modifier = Modifier
                .fillMaxWidth()
                .height(1.dp)
                .background(c.borderStrong)
        )
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .height(56.dp),
        ) {
            NAV_TABS.forEach { tab ->
                val selected = tab.id == activeTab
                Column(
                    modifier = Modifier
                        .weight(1f)
                        .fillMaxSize()
                        .background(if (selected) c.surfaceSub else Color.Transparent)
                        .clickable { onSelectTab(tab.id) },
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    Box(
                        modifier = Modifier
                            .fillMaxWidth()
                            .height(2.dp)
                            .background(if (selected) c.accent else Color.Transparent)
                    )
                    Spacer(modifier = Modifier.weight(1f))
                    Text(
                        text = tab.num,
                        fontFamily = FontFamily.Monospace,
                        fontSize = 10.5.sp,
                        fontWeight = FontWeight.Bold,
                        color = if (selected) c.accent else c.dim,
                    )
                    Text(
                        text = tab.label,
                        fontSize = 11.5.sp,
                        fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
                        color = if (selected) c.accent else c.muted,
                    )
                    Spacer(modifier = Modifier.weight(1f))
                }
            }
        }
    }
}
