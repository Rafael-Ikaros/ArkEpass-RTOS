package com.arkepass.companion.ui.screens

import androidx.activity.compose.BackHandler
import androidx.compose.foundation.background
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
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
import com.arkepass.companion.data.AppPrefs
import com.arkepass.companion.data.AppPrefsState
import com.arkepass.companion.data.AppStateSnapshot
import com.arkepass.companion.data.ArkApiClient
import com.arkepass.companion.data.EpmFileEntry
import com.arkepass.companion.ui.components.ArkCard
import com.arkepass.companion.ui.components.ArkConfirmDialog
import com.arkepass.companion.ui.components.ArkOutlinedButton
import com.arkepass.companion.ui.components.ArkPreviewImage
import com.arkepass.companion.ui.components.ArkPrimaryButton
import com.arkepass.companion.ui.components.ArkPullToRefreshBox
import com.arkepass.companion.ui.components.ArkSectionHeader
import com.arkepass.companion.ui.components.ArkSegmentedBar
import com.arkepass.companion.ui.components.ArkStatusBadge
import com.arkepass.companion.ui.components.BadgeTone
import com.arkepass.companion.ui.components.formatBytes
import com.arkepass.companion.ui.theme.ArkTheme
import kotlinx.coroutines.launch

@OptIn(ExperimentalLayoutApi::class)
@Composable
fun FilesScreen(
    state: AppStateSnapshot,
    prefs: AppPrefsState,
    appPrefs: AppPrefs,
    api: ArkApiClient?,
    refreshSignal: Int = 0,
    onPickUploadFile: (targetDir: String) -> Unit,
    onDownloadFile: (devicePath: String, fileName: String) -> Unit,
    onToast: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val c = ArkTheme.colors
    val scope = rememberCoroutineScope()

    var curPath by remember { mutableStateOf(prefs.lastFilePath.ifBlank { AppPrefsState.DEFAULT_FILE_PATH }) }
    var drive by remember { mutableStateOf(if (curPath.startsWith("0:")) "0:" else "1:") }
    var sdMounted by remember { mutableStateOf(state.epm.sdMounted) }
    var entries by remember { mutableStateOf<List<EpmFileEntry>>(emptyList()) }
    var loading by remember { mutableStateOf(false) }

    var showMkdirDialog by remember { mutableStateOf(false) }
    var newDirName by remember { mutableStateOf("") }
    var pendingDelete by remember { mutableStateOf<EpmFileEntry?>(null) }

    suspend fun loadDir(targetPath: String) {
        if (api == null) return
        loading = true
        try {
            val res = api.listFiles(targetPath)
            if (res.error.isNotBlank()) {
                onToast(res.error)
                entries = emptyList()
                return
            }
            drive = res.drive.ifBlank { if (targetPath.startsWith("0:")) "0:" else "1:" }
            curPath = res.path.ifBlank { targetPath }
            sdMounted = res.sdMounted || state.epm.sdMounted
            entries = res.entries
            appPrefs.setLastFilePath(curPath)
        } catch (e: Throwable) {
            onToast("读取目录失败: ${e.message}")
        } finally {
            loading = false
        }
    }

    LaunchedEffect(api?.baseUrl, state.epm.connected, state.epm.sdMounted, state.epm.nandTotal, refreshSignal) {
        if (api != null && state.epm.connected) {
            val target = if (state.epm.sdMounted && state.epm.nandTotal == 0L && curPath.startsWith("1:")) {
                drive = "0:"
                curPath = "0:/"
                appPrefs.setLastFilePath("0:/")
                "0:/"
            } else {
                curPath
            }
            loadDir(target)
        }
    }

    fun goParent() {
        val clean = curPath.trimEnd('/')
        val prefix = "$drive/"
        if (clean.length <= prefix.length) return
        val idx = clean.lastIndexOf('/')
        val parent = if (idx <= 2) prefix else clean.substring(0, idx)
        scope.launch { loadDir(parent) }
    }

    val canGoUp = curPath.trimEnd('/').length > "$drive/".length

    // Navigate up one directory on system Back when inside a subdirectory;
    // when at drive root (1:/ or 0:/), fall through to ArkEpassApp's BackHandler.
    BackHandler(enabled = canGoUp) {
        goParent()
    }

    ArkPullToRefreshBox(
        isRefreshing = loading,
        onRefresh = {
            if (state.epm.connected) {
                scope.launch { loadDir(curPath) }
            }
        },
        modifier = modifier
            .fillMaxSize()
            .background(c.bg),
    ) {
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            contentPadding = PaddingValues(12.dp),
            verticalArrangement = Arrangement.spacedBy(8.dp),
        ) {
        item(key = "files_header") {
            ArkCard(accentTop = true) {
                ArkSectionHeader(
                    indexTag = "03 //",
                    title = "设备文件管理",
                    badgeText = curPath,
                    badgeTone = BadgeTone.Info,
                )

                val tfReady = sdMounted || state.epm.sdMounted
                ArkSegmentedBar(
                    items = listOf(
                        "1:" to "板载 Flash (1:/)",
                        "0:" to "TF 卡 (0:/)",
                    ),
                    selectedKey = drive,
                    disabledKeys = if (tfReady) emptySet() else setOf("0:"),
                    onSelect = { d ->
                        scope.launch { loadDir("$d/") }
                    },
                )

                // Quick Jump Shortcuts
                FlowRow(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    val shortcuts = listOf(
                        "根目录" to "",
                        "干员" to "assets",
                        "应用" to "apps",
                        "主题" to "themes",
                        "扩列图" to "dispimg",
                    )
                    shortcuts.forEach { (label, sub) ->
                        ArkOutlinedButton(
                            text = label,
                            compact = true,
                            enabled = state.epm.connected && !loading,
                            onClick = {
                                val next = if (sub.isEmpty()) "$drive/" else "$drive/$sub"
                                scope.launch { loadDir(next) }
                            },
                        )
                    }
                }

                // Toolbar
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    ArkOutlinedButton(
                        text = "上级 ..",
                        compact = true,
                        enabled = state.epm.connected && !loading && curPath.trimEnd('/').length > "$drive/".length,
                        modifier = Modifier.weight(1f),
                        onClick = { goParent() },
                    )
                    ArkOutlinedButton(
                        text = "刷新",
                        compact = true,
                        enabled = state.epm.connected && !loading,
                        modifier = Modifier.weight(1f),
                        onClick = { scope.launch { loadDir(curPath) } },
                    )
                    ArkOutlinedButton(
                        text = "新建目录",
                        compact = true,
                        enabled = state.epm.connected && !loading,
                        modifier = Modifier.weight(1.15f),
                        onClick = {
                            newDirName = ""
                            showMkdirDialog = true
                        },
                    )
                    ArkPrimaryButton(
                        text = "上传",
                        compact = true,
                        enabled = state.epm.connected && !loading,
                        modifier = Modifier.weight(1f),
                        onClick = { onPickUploadFile(curPath) },
                    )
                }
            }
        }

        if (!state.epm.connected) {
            item(key = "files_disconnected") {
                ArkCard {
                    Text(
                        text = "请先连接 EPM 设备后浏览设备文件（支持干员/应用/主题中文名与缩略图）。",
                        style = MaterialTheme.typography.bodySmall,
                        color = c.muted,
                    )
                }
            }
        } else if (loading && entries.isEmpty()) {
            item(key = "files_loading") {
                Text(
                    text = "正在读取目录与元数据…",
                    style = MaterialTheme.typography.bodySmall,
                    color = c.muted,
                    modifier = Modifier.padding(8.dp),
                )
            }
        } else if (entries.isEmpty()) {
            item(key = "files_empty") {
                Text(
                    text = "当前目录为空。",
                    style = MaterialTheme.typography.bodySmall,
                    color = c.muted,
                    modifier = Modifier.padding(8.dp),
                )
            }
        } else {
            items(entries, key = { it.path }) { entry ->
                FileEntryCard(
                    entry = entry,
                    api = api,
                    onOpenDir = { scope.launch { loadDir(entry.path) } },
                    onDownload = { onDownloadFile(entry.path, entry.name) },
                    onDelete = { pendingDelete = entry },
                )
            }
        }
        }
    }

    if (showMkdirDialog) {
        AlertDialog(
            onDismissRequest = { showMkdirDialog = false },
            shape = RoundedCornerShape(2.dp),
            containerColor = c.surface,
            title = { Text("新建文件夹", style = MaterialTheme.typography.titleMedium, color = c.text) },
            text = {
                OutlinedTextField(
                    value = newDirName,
                    onValueChange = { newDirName = it },
                    placeholder = { Text("输入文件夹名称") },
                    singleLine = true,
                    shape = RoundedCornerShape(2.dp),
                    colors = OutlinedTextFieldDefaults.colors(
                        focusedBorderColor = c.accent,
                        unfocusedBorderColor = c.borderStrong,
                        focusedTextColor = c.text,
                        unfocusedTextColor = c.text,
                    ),
                )
            },
            confirmButton = {
                Button(
                    onClick = {
                        val trimmed = newDirName.trim()
                        if (trimmed.isEmpty()) return@Button
                        showMkdirDialog = false
                        scope.launch {
                            try {
                                api?.createDir(curPath, trimmed)
                                onToast("已新建文件夹 $trimmed")
                                loadDir(curPath)
                            } catch (e: Throwable) {
                                onToast("新建失败: ${e.message}")
                            }
                        }
                    },
                    shape = RoundedCornerShape(2.dp),
                    colors = ButtonDefaults.buttonColors(containerColor = c.accent, contentColor = c.onAccent),
                ) {
                    Text("创建", fontWeight = FontWeight.SemiBold)
                }
            },
            dismissButton = {
                TextButton(onClick = { showMkdirDialog = false }) {
                    Text("取消", color = c.muted)
                }
            },
        )
    }

    pendingDelete?.let { entry ->
        val label = if (entry.displayName.isNotBlank()) "${entry.displayName} (${entry.name})" else entry.name
        ArkConfirmDialog(
            title = "删除设备文件",
            message = "确定删除「$label」吗？此操作无法撤销。",
            confirmLabel = "删除",
            isDanger = true,
            onConfirm = {
                pendingDelete = null
                scope.launch {
                    try {
                        api?.deleteFile(entry.path)
                        onToast("已删除 $label")
                        loadDir(curPath)
                    } catch (e: Throwable) {
                        onToast("删除失败: ${e.message}")
                    }
                }
            },
            onDismiss = { pendingDelete = null },
        )
    }
}

@Composable
private fun FileEntryCard(
    entry: EpmFileEntry,
    api: ArkApiClient?,
    onOpenDir: () -> Unit,
    onDownload: () -> Unit,
    onDelete: () -> Unit,
) {
    val c = ArkTheme.colors
    val tag = when (entry.kind) {
        "operator" -> "OP"
        "app" -> "APP"
        "theme" -> "THM"
        "image" -> "IMG"
        "video" -> "VID"
        else -> if (entry.isDir) "DIR" else "FILE"
    }

    ArkCard(contentPadding = 10.dp) {
        Row(
            modifier = Modifier
                .fillMaxWidth()
                .clickable(enabled = entry.isDir) { onOpenDir() },
            horizontalArrangement = Arrangement.spacedBy(10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            ArkPreviewImage(
                api = api,
                pathOrUrl = entry.thumbUrl,
                placeholderLabel = tag,
                modifier = Modifier.size(44.dp),
            )
            Column(
                modifier = Modifier.weight(1f),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                Text(
                    text = entry.displayName.ifBlank { entry.name },
                    style = MaterialTheme.typography.titleSmall,
                    color = c.text,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                val sub = entry.subtitle.ifBlank {
                    when {
                        entry.displayName.isNotBlank() && entry.displayName != entry.name -> entry.name
                        entry.isDir -> "目录"
                        else -> formatBytes(entry.size)
                    }
                }
                Text(
                    text = sub,
                    fontFamily = FontFamily.Monospace,
                    fontSize = 11.sp,
                    color = c.muted,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            if (entry.protected) {
                ArkStatusBadge(text = "受保护", tone = BadgeTone.Warn)
            }
        }

        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.End,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (entry.isDir) {
                ArkOutlinedButton(
                    text = "打开",
                    compact = true,
                    onClick = onOpenDir,
                )
            } else {
                ArkOutlinedButton(
                    text = "下载",
                    compact = true,
                    onClick = onDownload,
                )
            }
            Spacer(modifier = Modifier.width(6.dp))
            ArkOutlinedButton(
                text = "删除",
                compact = true,
                tone = BadgeTone.Danger,
                enabled = !entry.protected,
                onClick = onDelete,
            )
        }
    }
}
