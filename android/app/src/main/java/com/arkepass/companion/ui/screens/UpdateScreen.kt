package com.arkepass.companion.ui.screens

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.arkepass.companion.data.AppStateSnapshot
import com.arkepass.companion.data.ArkApiClient
import com.arkepass.companion.ui.components.ArkCard
import com.arkepass.companion.ui.components.ArkConfirmDialog
import com.arkepass.companion.ui.components.ArkOutlinedButton
import com.arkepass.companion.ui.components.ArkPrimaryButton
import com.arkepass.companion.ui.components.ArkPullToRefreshBox
import com.arkepass.companion.ui.components.ArkSectionHeader
import com.arkepass.companion.ui.components.ArkStatusBadge
import com.arkepass.companion.ui.components.BadgeTone
import com.arkepass.companion.ui.theme.ArkTheme
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun UpdateScreen(
    state: AppStateSnapshot,
    api: ArkApiClient?,
    onRefreshState: () -> Unit,
    onToast: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val c = ArkTheme.colors
    val scope = rememberCoroutineScope()

    val upd = state.update
    var checking by remember { mutableStateOf(false) }
    var refreshing by remember { mutableStateOf(false) }
    var clearingCache by remember { mutableStateOf(false) }
    var showOtaDialog by remember { mutableStateOf(false) }
    var showConfirmSlotDialog by remember { mutableStateOf(false) }
    var showRollbackDialog by remember { mutableStateOf(false) }

    // Strictly Standard firmware ONLY on Android App (never show Lite options)
    val standardVariant = remember(upd?.firmwareVariants) {
        upd?.firmwareVariants?.firstOrNull { !it.id.equals("lite", ignoreCase = true) }
    }

    ArkPullToRefreshBox(
        isRefreshing = refreshing,
        onRefresh = {
            if (refreshing) return@ArkPullToRefreshBox
            scope.launch {
                refreshing = true
                try {
                    api?.checkUpdates()
                    onRefreshState()
                    delay(400L)
                } catch (e: Throwable) {
                    onToast("检查更新失败: ${e.message}")
                } finally {
                    refreshing = false
                }
            }
        },
        modifier = modifier
            .fillMaxSize()
            .background(c.bg),
    ) {
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            contentPadding = PaddingValues(12.dp),
            verticalArrangement = Arrangement.spacedBy(10.dp),
        ) {
            // Error banner whenever backend update check / download reported an error
            val lastErr = upd?.lastError?.trim().orEmpty()
            if (lastErr.isNotEmpty()) {
                item(key = "update_error_banner") {
                    Surface(
                        modifier = Modifier.fillMaxWidth(),
                        shape = RoundedCornerShape(2.dp),
                        color = c.dangerSoft,
                        border = BorderStroke(1.dp, c.danger.copy(alpha = 0.65f)),
                    ) {
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(horizontal = 12.dp, vertical = 9.dp),
                            verticalArrangement = Arrangement.spacedBy(3.dp),
                        ) {
                            Text(
                                text = "更新检查 / 下载异常",
                                style = MaterialTheme.typography.labelLarge,
                                color = c.danger,
                            )
                            Text(
                                text = lastErr,
                                style = MaterialTheme.typography.bodySmall,
                                color = c.text,
                            )
                        }
                    }
                }
            }
        // 1. Android Companion App Update Card
        item(key = "app_update") {
            val currentVer = upd?.appVersion?.ifBlank { state.appVersion }.orEmpty().ifBlank { "v1.5.1" }
            val latestVer = upd?.androidLatest?.version?.ifBlank { currentVer } ?: currentVer
            val hasAppUpdate = upd?.appUpdateAvailable == true || upd?.androidUpdateAvailable == true

            ArkCard(accentTop = true) {
                ArkSectionHeader(
                    indexTag = "04 //",
                    title = "Android 配套端更新",
                    badgeText = if (hasAppUpdate) "有新版本" else "已是最新",
                    badgeTone = if (hasAppUpdate) BadgeTone.Warn else BadgeTone.Ok,
                )

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    UpdateKvCell("当前版本", currentVer, Modifier.weight(1f))
                    UpdateKvCell("云端最新", latestVer, Modifier.weight(1f))
                }
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    UpdateKvCell("运行平台", "${state.platform} (native)", Modifier.weight(1f))
                    UpdateKvCell("上次检查", upd?.lastChecked?.ifBlank { "尚未检查" } ?: "尚未检查", Modifier.weight(1f))
                }

                if (upd?.androidCached == true && hasAppUpdate) {
                    Row(
                        modifier = Modifier
                            .fillMaxWidth()
                            .background(c.okSoft, RoundedCornerShape(2.dp))
                            .border(1.dp, c.ok.copy(alpha = 0.45f), RoundedCornerShape(2.dp))
                            .padding(horizontal = 9.dp, vertical = 6.dp),
                        verticalAlignment = Alignment.CenterVertically,
                        horizontalArrangement = Arrangement.SpaceBetween,
                    ) {
                        Text(
                            text = "新版 APK 已下载缓存，可直接安装",
                            style = MaterialTheme.typography.bodySmall,
                            color = c.ok,
                            fontWeight = FontWeight.SemiBold,
                        )
                        ArkStatusBadge(text = "CACHED", tone = BadgeTone.Ok)
                    }
                }

                if (upd?.downloading == true && upd.downloadTask == "android_apk") {
                    DownloadProgressBox(
                        stage = upd.downloadStage,
                        pct = upd.downloadPct,
                        speedKb = upd.downloadSpeedKb,
                    )
                }

                FlowRow(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                    verticalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    ArkOutlinedButton(
                        text = if (checking || upd?.checking == true) "检查中…" else "检查更新",
                        enabled = api != null && !checking && upd?.checking != true,
                        onClick = {
                            scope.launch {
                                checking = true
                                try {
                                    api?.checkUpdates()
                                    onToast("正在检查云端最新版本…")
                                    onRefreshState()
                                } catch (e: Throwable) {
                                    onToast("检查更新失败: ${e.message}")
                                } finally {
                                    checking = false
                                }
                            }
                        },
                    )
                    if (hasAppUpdate) {
                        val isCached = upd?.androidCached == true
                        ArkPrimaryButton(
                            text = if (isCached) "立即安装 $latestVer" else "下载并安装 $latestVer",
                            enabled = api != null && !state.busy && upd?.downloading != true,
                            onClick = {
                                scope.launch {
                                    try {
                                        val res = api?.downloadAndInstallAppUpdate(force = false)
                                        onToast(
                                            res?.message?.ifBlank {
                                                if (isCached) "正在校验缓存并拉起安装…" else "开始下载新版 APK…"
                                            } ?: "开始更新"
                                        )
                                        onRefreshState()
                                    } catch (e: Throwable) {
                                        onToast("更新失败: ${e.message}")
                                    }
                                }
                            },
                        )
                        if (isCached) {
                            ArkOutlinedButton(
                                text = "重新下载",
                                enabled = api != null && !state.busy && upd?.downloading != true,
                                onClick = {
                                    scope.launch {
                                        try {
                                            val res = api?.downloadAndInstallAppUpdate(force = true)
                                            onToast(res?.message?.ifBlank { "开始重新下载 APK…" } ?: "开始重新下载")
                                            onRefreshState()
                                        } catch (e: Throwable) {
                                            onToast("重新下载失败: ${e.message}")
                                        }
                                    }
                                },
                            )
                        }
                    }
                    ArkOutlinedButton(
                        text = "打开发布页",
                        enabled = api != null,
                        onClick = {
                            scope.launch {
                                try {
                                    api?.openReleasePage()
                                } catch (e: Throwable) {
                                    onToast("打开失败: ${e.message}")
                                }
                            }
                        },
                    )
                }
            }
        }

        // 2. Standard Firmware A/B OTA Card ONLY (no Lite firmware options)
        item(key = "fw_ota") {
            val devFw = upd?.deviceFirmware
            val fwBadge = when {
                devFw?.connected != true -> "设备未连接" to BadgeTone.Neutral
                devFw.updateAvailable -> "可升级" to BadgeTone.Warn
                else -> "设备已最新" to BadgeTone.Ok
            }

            ArkCard {
                ArkSectionHeader(
                    title = "标准版固件 A/B OTA",
                    badgeText = fwBadge.first,
                    badgeTone = fwBadge.second,
                )

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    UpdateKvCell(
                        "设备当前固件",
                        devFw?.currentVersion?.ifBlank { "—" } ?: "—",
                        Modifier.weight(1f),
                    )
                    UpdateKvCell(
                        "云端标准版",
                        standardVariant?.fwTag?.ifBlank { upd?.firmwareLatestVersion.orEmpty() }
                            ?.ifBlank { "—" } ?: "—",
                        Modifier.weight(1f),
                    )
                }
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    UpdateKvCell(
                        "运行槽位 / 确认槽位",
                        "${state.ota.bootedSlot.ifBlank { "—" }} / ${state.ota.confirmedSlot.ifBlank { "—" }}",
                        Modifier.weight(1f),
                    )
                    UpdateKvCell(
                        "已就绪升级包",
                        state.bundle.tag.ifBlank {
                            if (standardVariant?.epuCached == true) "已缓存 (Standard)" else "未加载"
                        },
                        Modifier.weight(1f),
                    )
                }

                if (upd?.downloading == true && upd.downloadTask != "android_apk") {
                    DownloadProgressBox(
                        stage = upd.downloadStage,
                        pct = upd.downloadPct,
                        speedKb = upd.downloadSpeedKb,
                    )
                }

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(8.dp),
                ) {
                    ArkOutlinedButton(
                        text = "下载标准版固件",
                        enabled = api != null && upd?.downloading != true,
                        modifier = Modifier.weight(1f),
                        onClick = {
                            scope.launch {
                                try {
                                    val res = api?.downloadFirmware(variant = "standard", part = "epu")
                                    onToast(res?.message?.ifBlank { "开始下载标准版固件…" } ?: "开始下载")
                                    onRefreshState()
                                } catch (e: Throwable) {
                                    onToast("下载固件失败: ${e.message}")
                                }
                            }
                        },
                    )
                    ArkPrimaryButton(
                        text = "免拆机 A/B OTA",
                        enabled = state.epm.connected && state.flash.hasFw && !state.busy,
                        modifier = Modifier.weight(1f),
                        onClick = { showOtaDialog = true },
                    )
                }

                // Slot confirm / rollback controls
                if (state.epm.connected && state.ota.available) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        ArkOutlinedButton(
                            text = if (state.ota.trialPending) "确认试启槽位" else "确认当前槽位",
                            compact = true,
                            tone = BadgeTone.Ok,
                            enabled = !state.busy,
                            modifier = Modifier.weight(1f),
                            onClick = { showConfirmSlotDialog = true },
                        )
                        ArkOutlinedButton(
                            text = "回滚上一槽位",
                            compact = true,
                            tone = BadgeTone.Warn,
                            enabled = !state.busy,
                            modifier = Modifier.weight(1f),
                            onClick = { showRollbackDialog = true },
                        )
                    }
                }
            }
        }

        // 3. Local Cache Maintenance Card
        item(key = "cache_maint") {
            ArkCard {
                ArkSectionHeader(
                    indexTag = "MAINT //",
                    title = "本地缓存管理",
                    badgeText = "存储维护",
                    badgeTone = BadgeTone.Neutral,
                )
                Text(
                    text = "清理手机本地已下载的干员压缩包缓存与预览缩略图内存缓存，释放存储空间（不会删除通行证设备内已安装的素材）。",
                    style = MaterialTheme.typography.bodySmall,
                    color = c.muted,
                )
                ArkOutlinedButton(
                    text = if (clearingCache) "正在清理缓存…" else "清理素材与缩略图缓存",
                    enabled = api != null && !clearingCache && !state.busy,
                    modifier = Modifier.fillMaxWidth(),
                    onClick = {
                        scope.launch {
                            clearingCache = true
                            try {
                                val res = api?.clearOperatorCache()
                                api?.clearBitmapCache()
                                val msg = res?.message?.ifBlank { "已清理素材与缩略图缓存" } ?: "已清理素材与缩略图缓存"
                                onToast(msg)
                                onRefreshState()
                            } catch (e: Throwable) {
                                onToast("清理缓存失败: ${e.message}")
                            } finally {
                                clearingCache = false
                            }
                        }
                    },
                )
            }
        }
        }
    }

    if (showOtaDialog) {
        ArkConfirmDialog(
            title = "执行标准版 A/B OTA",
            message = "确定将已就绪的标准版固件写入设备非活动槽位，并在完成后重启试启吗？",
            confirmLabel = "开始 OTA",
            onConfirm = {
                showOtaDialog = false
                scope.launch {
                    try {
                        val res = api?.startOtaUpgrade(autoReboot = true)
                        onToast(res?.message?.ifBlank { "开始 A/B OTA 升级…" } ?: "开始 OTA")
                        onRefreshState()
                    } catch (e: Throwable) {
                        onToast("OTA 升级失败: ${e.message}")
                    }
                }
            },
            onDismiss = { showOtaDialog = false },
        )
    }

    if (showConfirmSlotDialog) {
        ArkConfirmDialog(
            title = "确认当前启动槽位",
            message = "确定将当前运行的槽位（${state.ota.bootedSlot.ifBlank { "当前" }}）标记为稳定已确认吗？",
            confirmLabel = "确认槽位",
            onConfirm = {
                showConfirmSlotDialog = false
                scope.launch {
                    try {
                        val res = api?.confirmOta()
                        onToast(res?.message?.ifBlank { "已确认当前槽位" } ?: "已确认")
                        onRefreshState()
                    } catch (e: Throwable) {
                        onToast("确认槽位失败: ${e.message}")
                    }
                }
            },
            onDismiss = { showConfirmSlotDialog = false },
        )
    }

    if (showRollbackDialog) {
        ArkConfirmDialog(
            title = "回滚上一槽位",
            message = "确定切换回上一个可用槽位并重启设备吗？",
            confirmLabel = "回滚",
            isDanger = true,
            onConfirm = {
                showRollbackDialog = false
                scope.launch {
                    try {
                        val res = api?.rollbackOta()
                        onToast(res?.message?.ifBlank { "已发起槽位回滚" } ?: "已发起回滚")
                        onRefreshState()
                    } catch (e: Throwable) {
                        onToast("回滚失败: ${e.message}")
                    }
                }
            },
            onDismiss = { showRollbackDialog = false },
        )
    }
}

@Composable
private fun UpdateKvCell(
    label: String,
    value: String,
    modifier: Modifier = Modifier,
) {
    val c = ArkTheme.colors
    Column(
        modifier = modifier
            .background(c.surfaceSub, RoundedCornerShape(2.dp))
            .border(1.dp, c.border, RoundedCornerShape(2.dp))
            .padding(horizontal = 9.dp, vertical = 7.dp),
    ) {
        Text(
            text = label,
            fontFamily = FontFamily.Monospace,
            fontSize = 10.sp,
            color = c.dim,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
        Spacer(modifier = Modifier.height(2.dp))
        Text(
            text = value,
            fontFamily = FontFamily.Monospace,
            fontSize = 12.sp,
            fontWeight = FontWeight.SemiBold,
            color = c.text,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

@Composable
private fun DownloadProgressBox(
    stage: String,
    pct: Int,
    speedKb: Int,
) {
    val c = ArkTheme.colors
    val clamped = pct.coerceIn(0, 100)
    Column(
        modifier = Modifier
            .fillMaxWidth()
            .background(c.surfaceSub, RoundedCornerShape(2.dp))
            .border(1.dp, c.accent, RoundedCornerShape(2.dp))
            .padding(horizontal = 10.dp, vertical = 8.dp),
        verticalArrangement = Arrangement.spacedBy(5.dp),
    ) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            Text(
                text = stage.ifBlank { "正在下载…" },
                style = MaterialTheme.typography.bodySmall,
                color = c.text,
                modifier = Modifier.weight(1f),
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            Text(
                text = if (speedKb > 0) "$clamped% · ${speedKb} KB/s" else "$clamped%",
                style = MaterialTheme.typography.labelMedium,
                color = c.accent,
            )
        }
        LinearProgressIndicator(
            progress = { clamped.coerceAtLeast(2) / 100f },
            modifier = Modifier
                .fillMaxWidth()
                .height(4.dp),
            color = c.accent,
            trackColor = c.border,
        )
    }
}
