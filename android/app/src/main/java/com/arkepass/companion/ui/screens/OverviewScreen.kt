package com.arkepass.companion.ui.screens

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.aspectRatio
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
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
import androidx.compose.ui.draw.clip
import androidx.compose.ui.hapticfeedback.HapticFeedbackType
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalHapticFeedback
import androidx.compose.ui.platform.LocalUriHandler
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import com.arkepass.companion.R
import com.arkepass.companion.data.AppPrefs
import com.arkepass.companion.data.AppStateSnapshot
import com.arkepass.companion.data.ArkApiClient
import com.arkepass.companion.ui.components.ArkCard
import com.arkepass.companion.ui.components.ArkConfirmDialog
import com.arkepass.companion.ui.components.ArkOutlinedButton
import com.arkepass.companion.ui.components.ArkPrimaryButton
import com.arkepass.companion.ui.components.ArkPullToRefreshBox
import com.arkepass.companion.ui.components.ArkSectionHeader
import com.arkepass.companion.ui.components.BadgeTone
import com.arkepass.companion.ui.components.formatBytes
import com.arkepass.companion.ui.theme.ArkTheme
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun OverviewScreen(
    state: AppStateSnapshot,
    appPrefs: AppPrefs,
    api: ArkApiClient?,
    onRefreshState: () -> Unit,
    onRetryUsb: () -> Unit,
    onToast: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val c = ArkTheme.colors
    val scope = rememberCoroutineScope()
    val haptic = LocalHapticFeedback.current
    val uriHandler = LocalUriHandler.current

    var rebootBusy by remember { mutableStateOf(false) }
    var showRebootDialog by remember { mutableStateOf(false) }
    var showQrDialog by remember { mutableStateOf(false) }
    var refreshing by remember { mutableStateOf(false) }

    fun openExternalLink(url: String) {
        runCatching { uriHandler.openUri(url) }
            .onFailure { onToast("无法打开链接: ${it.message ?: url}") }
    }

    val connected = state.isConnected

    ArkPullToRefreshBox(
        isRefreshing = refreshing,
        onRefresh = {
            if (refreshing) return@ArkPullToRefreshBox
            scope.launch {
                refreshing = true
                try {
                    onRetryUsb()
                    api?.probeAll()
                    onRefreshState()
                    delay(350L)
                } catch (e: Throwable) {
                    onToast("探测失败: ${e.message}")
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
            item(key = "device_status") {
                ArkCard(accentTop = true) {
                    ArkSectionHeader(
                        indexTag = "01 //",
                        title = "当前设备状态",
                        badgeText = if (connected) "已连接" else "未连接",
                        badgeTone = if (connected) BadgeTone.Ok else BadgeTone.Neutral,
                    )

                    // Multi-device selector when 2+ EPM devices are attached
                    if (state.epm.devices.size > 1) {
                        FlowRow(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                            verticalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            state.epm.devices.forEach { dev ->
                                val isSelected = dev.active || dev.id == state.epm.selectedId
                                Surface(
                                    shape = RoundedCornerShape(2.dp),
                                    color = if (isSelected) c.accentSoft else c.surfaceSub,
                                    border = BorderStroke(1.dp, if (isSelected) c.accent else c.border),
                                    modifier = Modifier.clickable(enabled = api != null) {
                                        scope.launch {
                                            try {
                                                api?.selectDevice(dev.id)
                                                appPrefs.setSelectedDeviceId(dev.id)
                                                onToast("已切换设备: ${dev.label.ifBlank { dev.id }}")
                                                onRefreshState()
                                            } catch (e: Throwable) {
                                                onToast("切换设备失败: ${e.message}")
                                            }
                                        }
                                    },
                                ) {
                                Text(
                                    text = dev.label.ifBlank { dev.serial.ifBlank { dev.id } },
                                    modifier = Modifier.padding(horizontal = 8.dp, vertical = 5.dp),
                                    style = MaterialTheme.typography.labelMedium,
                                    color = if (isSelected) c.accent else c.text,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                )
                            }
                        }
                    }
                }

                // 2-Column Compact Telemetry Grid
                val modelScreen = buildString {
                    append(state.epm.model.ifBlank { "—" })
                    if (state.epm.screen.isNotBlank()) {
                        append(" · ")
                        append(state.epm.screen)
                    }
                }
                val flashUsage = if (state.epm.nandTotal > 0L) {
                    "${formatBytes(state.epm.nandFree)} / ${formatBytes(state.epm.nandTotal)}"
                } else {
                    "—"
                }

                Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        TelemetryCell(
                            label = "SERIAL",
                            value = state.epm.serial.ifBlank { "—" },
                            modifier = Modifier.weight(1f),
                        )
                        TelemetryCell(
                            label = "MODEL / SCREEN",
                            value = modelScreen,
                            modifier = Modifier.weight(1f),
                        )
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        TelemetryCell(
                            label = "ONBOARD FLASH",
                            value = flashUsage,
                            modifier = Modifier.weight(1f),
                        )
                        TelemetryCell(
                            label = "TF CARD",
                            value = if (state.epm.sdMounted) "已挂载 (0:/)" else "未插入",
                            modifier = Modifier.weight(1f),
                        )
                    }
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        TelemetryCell(
                            label = "ACTIVE SLOT",
                            value = state.ota.bootedSlot.ifBlank { "—" },
                            modifier = Modifier.weight(1f),
                        )
                        TelemetryCell(
                            label = "TIME SYNC",
                            value = state.timeSync.syncedAt.ifBlank { "未同步" },
                            modifier = Modifier.weight(1f),
                        )
                    }
                }

                // Clean Onboard Flash usage bar when connected & capacity reported
                if (state.epm.nandTotal > 0L) {
                    val usedBytes = (state.epm.nandTotal - state.epm.nandFree).coerceAtLeast(0L)
                    val usedRatio = (usedBytes.toFloat() / state.epm.nandTotal.toFloat()).coerceIn(0f, 1f)
                    val usedPct = (usedRatio * 100f).toInt()
                    val barColor = when {
                        usedRatio >= 0.9f -> c.danger
                        usedRatio >= 0.75f -> c.warn
                        else -> c.accent
                    }
                    Column(
                        modifier = Modifier
                            .fillMaxWidth()
                            .background(c.surfaceSub, RoundedCornerShape(2.dp))
                            .border(1.dp, c.border, RoundedCornerShape(2.dp))
                            .padding(horizontal = 9.dp, vertical = 7.dp),
                        verticalArrangement = Arrangement.spacedBy(5.dp),
                    ) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.SpaceBetween,
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Text(
                                text = "FLASH STORAGE USAGE",
                                fontFamily = FontFamily.Monospace,
                                fontSize = 10.sp,
                                color = c.dim,
                            )
                            Text(
                                text = "已用 ${formatBytes(usedBytes)} ($usedPct%) · 剩余 ${formatBytes(state.epm.nandFree)}",
                                fontFamily = FontFamily.Monospace,
                                fontSize = 10.5.sp,
                                fontWeight = FontWeight.SemiBold,
                                color = c.text,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                        LinearProgressIndicator(
                            progress = { usedRatio },
                            modifier = Modifier
                                .fillMaxWidth()
                                .height(4.dp),
                            color = barColor,
                            trackColor = c.border,
                        )
                    }
                }

                    // Action Row (global re-probe lives in TopAppBar & pull-to-refresh)
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        ArkPrimaryButton(
                            text = "一键同步时间",
                            enabled = connected && api != null,
                            modifier = Modifier.weight(1f),
                            onClick = {
                                haptic.performHapticFeedback(HapticFeedbackType.TextHandleMove)
                                scope.launch {
                                    try {
                                        val res = api?.syncTime()
                                        onToast(res?.message?.ifBlank { "已同步设备时间" } ?: "已同步设备时间")
                                        onRefreshState()
                                    } catch (e: Throwable) {
                                        onToast("同步时间失败: ${e.message}")
                                    }
                                }
                            },
                        )
                        ArkOutlinedButton(
                            text = "重启设备",
                            tone = BadgeTone.Danger,
                            enabled = connected && api != null && !rebootBusy,
                            modifier = Modifier.weight(1f),
                            onClick = {
                                haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                                showRebootDialog = true
                            },
                        )
                    }
                }
            }

            item(key = "about_project") {
                ArkCard {
                    ArkSectionHeader(
                        indexTag = "ABOUT //",
                        title = "关于 ArkEPass",
                        badgeText = state.appVersion.ifBlank { "v1.5.1" },
                        badgeTone = BadgeTone.Info,
                    )

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(10.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Image(
                            painter = painterResource(id = R.drawable.brand_logo),
                            contentDescription = "ArkEPass Logo",
                            contentScale = ContentScale.Crop,
                            modifier = Modifier
                                .size(40.dp)
                                .clip(RoundedCornerShape(4.dp))
                                .border(1.dp, c.border, RoundedCornerShape(4.dp)),
                        )
                        Column(
                            modifier = Modifier.weight(1f),
                            verticalArrangement = Arrangement.spacedBy(3.dp),
                        ) {
                            Text(
                                text = "ArkEPass RTOS · EP设备管理器",
                                style = MaterialTheme.typography.titleSmall,
                                color = c.text,
                                fontWeight = FontWeight.Bold,
                            )
                            Text(
                                text = "开源 F1C200s 电子通行证随身管理端，支持 60FPS 硬解干员库、动态 .epapp 应用、6 套主题外观、免拆机 A/B OTA 与文件管理。",
                                style = MaterialTheme.typography.bodySmall,
                                color = c.muted,
                            )
                        }
                    }

                    Column(verticalArrangement = Arrangement.spacedBy(6.dp)) {
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            TelemetryCell(
                                label = "AUTHOR",
                                value = "Rafael-Ikaros",
                                modifier = Modifier.weight(1f),
                            )
                            TelemetryCell(
                                label = "OFFICIAL HUB",
                                value = "ep.ikarosr.top",
                                modifier = Modifier.weight(1f),
                            )
                        }
                        Row(
                            modifier = Modifier.fillMaxWidth(),
                            horizontalArrangement = Arrangement.spacedBy(6.dp),
                        ) {
                            TelemetryCell(
                                label = "QQ GROUP",
                                value = "754652150（Ikaros 的小基地）",
                                modifier = Modifier.weight(1f),
                            )
                            TelemetryCell(
                                label = "LICENSE / STACK",
                                value = "开源免费 · Kotlin + Go",
                                modifier = Modifier.weight(1f),
                            )
                        }
                    }

                    FlowRow(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(8.dp),
                        verticalArrangement = Arrangement.spacedBy(8.dp),
                    ) {
                        ArkOutlinedButton(
                            text = "官方文档 Wiki ↗",
                            compact = true,
                            onClick = { openExternalLink("https://ep.ikarosr.top/wiki/") },
                        )
                        ArkOutlinedButton(
                            text = "网页端 / 投稿 ↗",
                            compact = true,
                            onClick = { openExternalLink("https://ep.ikarosr.top") },
                        )
                        ArkOutlinedButton(
                            text = "GitHub 仓库 ↗",
                            compact = true,
                            onClick = { openExternalLink("https://github.com/Rafael-Ikaros/ArkEpass-RTOS") },
                        )
                    }

                    Surface(
                        shape = RoundedCornerShape(2.dp),
                        color = c.surfaceSub,
                        border = BorderStroke(1.dp, c.border),
                        modifier = Modifier
                            .fillMaxWidth()
                            .clickable { showQrDialog = true },
                    ) {
                        Row(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(10.dp),
                            horizontalArrangement = Arrangement.spacedBy(12.dp),
                            verticalAlignment = Alignment.CenterVertically,
                        ) {
                            Image(
                                painter = painterResource(id = R.drawable.qq_group_qr),
                                contentDescription = "QQ 交流群二维码",
                                contentScale = ContentScale.Crop,
                                modifier = Modifier
                                    .size(72.dp)
                                    .clip(RoundedCornerShape(2.dp))
                                    .border(1.dp, c.borderStrong, RoundedCornerShape(2.dp)),
                            )
                            Column(
                                modifier = Modifier.weight(1f),
                                verticalArrangement = Arrangement.spacedBy(4.dp),
                            ) {
                                Text(
                                    text = "QQ 交流群 · 754652150",
                                    style = MaterialTheme.typography.titleSmall,
                                    color = c.text,
                                    fontWeight = FontWeight.SemiBold,
                                )
                                Text(
                                    text = "点击放大扫码加群，反馈问题、获取最新固件与社区投稿公告。",
                                    style = MaterialTheme.typography.bodySmall,
                                    color = c.muted,
                                )
                            }
                        }
                    }
                }
            }
        }
    }

    if (showQrDialog) {
        Dialog(onDismissRequest = { showQrDialog = false }) {
            Surface(
                shape = RoundedCornerShape(2.dp),
                color = c.surface,
                border = BorderStroke(1.dp, c.borderStrong),
                modifier = Modifier.fillMaxWidth(),
            ) {
                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .padding(16.dp),
                    verticalArrangement = Arrangement.spacedBy(12.dp),
                    horizontalAlignment = Alignment.CenterHorizontally,
                ) {
                    ArkSectionHeader(
                        indexTag = "QQ //",
                        title = "Ikaros 的小基地",
                        badgeText = "754652150",
                        badgeTone = BadgeTone.Info,
                    )
                    Image(
                        painter = painterResource(id = R.drawable.qq_group_qr),
                        contentDescription = "QQ 交流群二维码大图",
                        contentScale = ContentScale.Fit,
                        modifier = Modifier
                            .fillMaxWidth()
                            .aspectRatio(1f)
                            .background(c.surfaceSub, RoundedCornerShape(2.dp))
                            .border(1.dp, c.border, RoundedCornerShape(2.dp))
                            .padding(8.dp),
                    )
                    Text(
                        text = "使用手机 QQ 扫描二维码加入交流群",
                        style = MaterialTheme.typography.bodySmall,
                        color = c.muted,
                    )
                    ArkPrimaryButton(
                        text = "关闭",
                        modifier = Modifier.fillMaxWidth(),
                        onClick = { showQrDialog = false },
                    )
                }
            }
        }
    }

    if (showRebootDialog) {
        ArkConfirmDialog(
            title = "安全重启设备",
            message = "确定要立即重启已连接的 ArkEPass 通行证吗？",
            confirmLabel = "重启",
            isDanger = true,
            onConfirm = {
                showRebootDialog = false
                if (api == null || !connected || rebootBusy) return@ArkConfirmDialog
                haptic.performHapticFeedback(HapticFeedbackType.LongPress)
                scope.launch {
                    rebootBusy = true
                    try {
                        val res = api.sendRemoteCmd("reboot")
                        val msg = (res.output.ifBlank { res.message }).trim().ifBlank { "已发送重启指令" }
                        onToast(msg.take(80))
                        onRefreshState()
                    } catch (e: Throwable) {
                        onToast("重启失败: ${e.message ?: "未知错误"}")
                    } finally {
                        rebootBusy = false
                    }
                }
            },
            onDismiss = { showRebootDialog = false },
        )
    }
}

@Composable
private fun TelemetryCell(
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
