package com.arkepass.companion.ui.screens

import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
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
import androidx.compose.foundation.layout.size
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.lazy.LazyRow
import androidx.compose.foundation.lazy.items
import androidx.compose.foundation.lazy.itemsIndexed
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.KeyboardActions
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.material3.Checkbox
import androidx.compose.material3.CheckboxDefaults
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.OutlinedTextFieldDefaults
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableIntStateOf
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.platform.LocalSoftwareKeyboardController
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.input.ImeAction
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import androidx.compose.ui.window.Dialog
import androidx.compose.ui.window.DialogProperties
import com.arkepass.companion.data.AppCatalogItem
import com.arkepass.companion.data.AppPrefs
import com.arkepass.companion.data.AppPrefsState
import com.arkepass.companion.data.AppStateSnapshot
import com.arkepass.companion.data.ArkApiClient
import com.arkepass.companion.data.CloudOperatorEntry
import com.arkepass.companion.data.CloudOperatorPage
import com.arkepass.companion.data.ThemeListResponse
import com.arkepass.companion.data.ThemePackStatus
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
import com.arkepass.companion.ui.components.parseHexColor
import com.arkepass.companion.ui.theme.ArkTheme
import kotlinx.coroutines.delay
import kotlinx.coroutines.launch

private val OFFICIAL_THEME_IDS = setOf("rhine", "prts", "endfield", "starrail", "zzz", "genshin", "eva")

private enum class OpInstallPhase { Running, Success, Error }

private data class OpInstallDialogState(
    val op: CloudOperatorEntry,
    val toSd: Boolean,
    val phase: OpInstallPhase = OpInstallPhase.Running,
    val pct: Int = 2,
    val stage: String = "正在准备推送任务…",
    val errorMsg: String = "",
    val sawBusy: Boolean = false,
)

@Composable
fun AssetsScreen(
    state: AppStateSnapshot,
    prefs: AppPrefsState,
    appPrefs: AppPrefs,
    api: ArkApiClient?,
    themesResponse: ThemeListResponse?,
    onRefreshState: () -> Unit,
    onRefreshThemes: () -> Unit,
    onPickThemeZip: () -> Unit,
    onToast: (String) -> Unit,
    modifier: Modifier = Modifier,
) {
    val c = ArkTheme.colors
    val subTab = prefs.lastAssetsSubTab

    Column(
        modifier = modifier
            .fillMaxSize()
            .background(c.bg)
            .padding(horizontal = 12.dp, vertical = 10.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp),
    ) {
        ArkSegmentedBar(
            items = listOf(
                AppPrefsState.ASSETS_OPERATORS to "干员",
                AppPrefsState.ASSETS_APPS to "应用",
                AppPrefsState.ASSETS_THEMES to "主题",
            ),
            selectedKey = subTab,
            onSelect = { appPrefs.setLastAssetsSubTab(it) },
        )

        Box(modifier = Modifier.weight(1f)) {
            when (subTab) {
                AppPrefsState.ASSETS_APPS -> AppsPane(
                    state = state,
                    prefs = prefs,
                    appPrefs = appPrefs,
                    api = api,
                    onRefreshState = onRefreshState,
                    onToast = onToast,
                )

                AppPrefsState.ASSETS_THEMES -> ThemesPane(
                    state = state,
                    api = api,
                    themesResponse = themesResponse,
                    onRefreshState = onRefreshState,
                    onRefreshThemes = onRefreshThemes,
                    onPickThemeZip = onPickThemeZip,
                    onToast = onToast,
                )

                else -> OperatorsPane(
                    state = state,
                    prefs = prefs,
                    appPrefs = appPrefs,
                    api = api,
                    onRefreshState = onRefreshState,
                    onToast = onToast,
                )
            }
        }
    }
}

@Composable
private fun OperatorsPane(
    state: AppStateSnapshot,
    prefs: AppPrefsState,
    appPrefs: AppPrefs,
    api: ArkApiClient?,
    onRefreshState: () -> Unit,
    onToast: (String) -> Unit,
) {
    val c = ArkTheme.colors
    val scope = rememberCoroutineScope()
    val focusManager = LocalFocusManager.current
    val keyboardController = LocalSoftwareKeyboardController.current

    var searchQuery by remember { mutableStateOf(prefs.operatorSearch) }
    var selectedFaction by remember { mutableStateOf("") }
    var page by remember { mutableIntStateOf(1) }
    var loading by remember { mutableStateOf(false) }
    var pageData by remember { mutableStateOf(CloudOperatorPage()) }
    var pendingUninstall by remember { mutableStateOf<CloudOperatorEntry?>(null) }
    var installDialog by remember { mutableStateOf<OpInstallDialogState?>(null) }

    val toSd = prefs.installToSd && state.epm.sdMounted

    suspend fun loadOperators(targetPage: Int, factionOverride: String = selectedFaction) {
        if (api == null) return
        loading = true
        try {
            val res = api.getOperatorsPage(
                page = targetPage,
                pageSize = 24,
                query = searchQuery,
                faction = factionOverride,
            )
            pageData = res
            page = res.page
        } catch (e: Throwable) {
            onToast("加载干员库失败: ${e.message}")
        } finally {
            loading = false
        }
    }

    LaunchedEffect(api?.baseUrl) {
        if (api != null) {
            loadOperators(1)
        }
    }

    // Actively refresh state while operator install progress dialog is running
    LaunchedEffect(installDialog?.op?.id, installDialog?.phase) {
        val cur = installDialog
        if (cur != null && cur.phase == OpInstallPhase.Running) {
            while (installDialog?.phase == OpInstallPhase.Running) {
                delay(450L)
                onRefreshState()
            }
        }
    }

    // Track backend progress & busy transitions for the active operator install dialog
    LaunchedEffect(state.busy, state.progress.pct, state.progress.stage, installDialog?.phase) {
        val cur = installDialog ?: return@LaunchedEffect
        if (cur.phase != OpInstallPhase.Running) return@LaunchedEffect

        val stageText = state.progress.stage.trim()
        val rawPct = state.progress.pct.coerceIn(0, 100)
        val isErr = stageText.contains("失败") || stageText.contains("错误")
        val nextSawBusy = cur.sawBusy || state.busy || (rawPct in 5..98)

        when {
            isErr -> {
                installDialog = cur.copy(
                    phase = OpInstallPhase.Error,
                    pct = rawPct,
                    stage = stageText.ifBlank { "推送失败" },
                    errorMsg = stageText.ifBlank { "干员素材推送失败" },
                    sawBusy = nextSawBusy,
                )
            }
            rawPct >= 99 || (nextSawBusy && !state.busy) -> {
                installDialog = cur.copy(
                    phase = OpInstallPhase.Success,
                    pct = 100,
                    stage = stageText.ifBlank { "干员「${cur.op.name}」已推送并热刷新" },
                    sawBusy = true,
                )
            }
            else -> {
                installDialog = cur.copy(
                    pct = maxOf(cur.pct, rawPct),
                    stage = stageText.ifBlank { cur.stage },
                    sawBusy = nextSawBusy,
                )
            }
        }
    }

    ArkPullToRefreshBox(
        isRefreshing = loading,
        onRefresh = { scope.launch { loadOperators(page) } },
        modifier = Modifier.fillMaxSize(),
    ) {
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            verticalArrangement = Arrangement.spacedBy(8.dp),
            contentPadding = PaddingValues(bottom = 12.dp),
        ) {
        item(key = "op_controls") {
            ArkCard(accentTop = true) {
                ArkSectionHeader(
                    title = "云端干员素材",
                    badgeText = "${pageData.total} 名",
                    badgeTone = BadgeTone.Info,
                    trailing = {
                        ArkOutlinedButton(
                            text = "同步云端",
                            compact = true,
                            enabled = api != null && !loading,
                            onClick = {
                                scope.launch {
                                    try {
                                        val res = api?.refreshCloudStore("operators")
                                        onToast(res?.message?.ifBlank { "正在刷新干员库…" } ?: "正在刷新干员库…")
                                        loadOperators(1)
                                    } catch (e: Throwable) {
                                        onToast("刷新失败: ${e.message}")
                                    }
                                }
                            },
                        )
                    },
                )

                ArkSegmentedBar(
                    items = listOf(
                        "flash" to "板载 Flash (1:/assets)",
                        "sd" to "TF 卡 (0:/assets)",
                    ),
                    selectedKey = if (toSd) "sd" else "flash",
                    disabledKeys = if (state.epm.sdMounted) emptySet() else setOf("sd"),
                    onSelect = { key -> appPrefs.setInstallToSd(key == "sd") },
                )

                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    OutlinedTextField(
                        value = searchQuery,
                        onValueChange = {
                            searchQuery = it
                            appPrefs.setOperatorSearch(it)
                        },
                        placeholder = { Text("搜索中文名 / 代号 / 作者…", fontSize = 12.sp) },
                        singleLine = true,
                        keyboardOptions = KeyboardOptions(imeAction = ImeAction.Search),
                        keyboardActions = KeyboardActions(
                            onSearch = {
                                focusManager.clearFocus()
                                keyboardController?.hide()
                                scope.launch { loadOperators(1) }
                            }
                        ),
                        modifier = Modifier.weight(1f),
                        shape = RoundedCornerShape(2.dp),
                        colors = OutlinedTextFieldDefaults.colors(
                            focusedBorderColor = c.accent,
                            unfocusedBorderColor = c.borderStrong,
                            focusedTextColor = c.text,
                            unfocusedTextColor = c.text,
                            focusedContainerColor = c.surfaceSub,
                            unfocusedContainerColor = c.surfaceSub,
                        ),
                    )
                    ArkPrimaryButton(
                        text = "筛选",
                        enabled = api != null && !loading,
                        onClick = {
                            focusManager.clearFocus()
                            keyboardController?.hide()
                            scope.launch { loadOperators(1) }
                        },
                    )
                }

                // Horizontal scrollable faction filter chips when factions are available
                if (pageData.factions.isNotEmpty()) {
                    LazyRow(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(6.dp),
                    ) {
                        item(key = "faction_all") {
                            val selected = selectedFaction.isEmpty()
                            Surface(
                                shape = RoundedCornerShape(2.dp),
                                color = if (selected) c.accentSoft else c.surfaceSub,
                                border = BorderStroke(1.dp, if (selected) c.accent else c.border),
                                modifier = Modifier.clickable(enabled = !loading) {
                                    if (selectedFaction.isNotEmpty()) {
                                        selectedFaction = ""
                                        scope.launch { loadOperators(1, "") }
                                    }
                                },
                            ) {
                                Text(
                                    text = "全部阵营",
                                    modifier = Modifier.padding(horizontal = 8.dp, vertical = 5.dp),
                                    fontSize = 11.5.sp,
                                    fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
                                    color = if (selected) c.accent else c.text,
                                )
                            }
                        }
                        items(pageData.factions, key = { it }) { fac ->
                            val selected = selectedFaction == fac
                            Surface(
                                shape = RoundedCornerShape(2.dp),
                                color = if (selected) c.accentSoft else c.surfaceSub,
                                border = BorderStroke(1.dp, if (selected) c.accent else c.border),
                                modifier = Modifier.clickable(enabled = !loading) {
                                    val next = if (selected) "" else fac
                                    selectedFaction = next
                                    scope.launch { loadOperators(1, next) }
                                },
                            ) {
                                Text(
                                    text = fac,
                                    modifier = Modifier.padding(horizontal = 8.dp, vertical = 5.dp),
                                    fontSize = 11.5.sp,
                                    fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
                                    color = if (selected) c.accent else c.text,
                                )
                            }
                        }
                    }
                }
            }
        }

        if (loading && pageData.items.isEmpty()) {
            item(key = "op_loading") {
                Text(
                    text = "正在加载干员分页数据…",
                    style = MaterialTheme.typography.bodySmall,
                    color = c.muted,
                    modifier = Modifier.padding(8.dp),
                )
            }
        } else if (pageData.items.isEmpty()) {
            item(key = "op_empty") {
                Text(
                    text = "暂无干员数据，可点击「同步云端」拉取最新目录。",
                    style = MaterialTheme.typography.bodySmall,
                    color = c.muted,
                    modifier = Modifier.padding(8.dp),
                )
            }
        } else {
            items(pageData.items, key = { it.id }) { op ->
                ArkCard(contentPadding = 10.dp) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.spacedBy(10.dp),
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        ArkPreviewImage(
                            api = api,
                            pathOrUrl = api?.operatorPreviewUrl(op.id).orEmpty(),
                            placeholderLabel = "OP",
                            modifier = Modifier.size(52.dp),
                        )
                        Column(
                            modifier = Modifier.weight(1f),
                            verticalArrangement = Arrangement.spacedBy(2.dp),
                        ) {
                            Row(
                                verticalAlignment = Alignment.CenterVertically,
                                horizontalArrangement = Arrangement.spacedBy(6.dp),
                            ) {
                                Text(
                                    text = op.name,
                                    style = MaterialTheme.typography.titleSmall,
                                    color = c.text,
                                    maxLines = 1,
                                    overflow = TextOverflow.Ellipsis,
                                    modifier = Modifier.weight(1f, fill = false),
                                )
                                ArkStatusBadge(
                                    text = if (op.cached) "已缓存" else "云端",
                                    tone = if (op.cached) BadgeTone.Info else BadgeTone.Neutral,
                                )
                            }
                            Text(
                                text = listOfNotNull(
                                    op.faction.ifBlank { op.codeName.ifBlank { op.id } },
                                    op.author.takeIf { it.isNotBlank() },
                                    formatBytes(op.size),
                                ).joinToString(" · "),
                                fontFamily = FontFamily.Monospace,
                                fontSize = 11.sp,
                                color = c.muted,
                                maxLines = 1,
                                overflow = TextOverflow.Ellipsis,
                            )
                        }
                    }

                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.End,
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        if (!op.cached) {
                            ArkOutlinedButton(
                                text = "缓存",
                                compact = true,
                                enabled = api != null && !state.busy,
                                onClick = {
                                    scope.launch {
                                        try {
                                            val res = api?.downloadOperator(op.id)
                                            onToast(res?.message?.ifBlank { "开始下载 ${op.name}" } ?: "开始下载")
                                        } catch (e: Throwable) {
                                            onToast("下载失败: ${e.message}")
                                        }
                                    }
                                },
                            )
                            Spacer(modifier = Modifier.width(6.dp))
                        }
                        ArkPrimaryButton(
                            text = "安装",
                            compact = true,
                            enabled = state.epm.connected && api != null && !state.busy && installDialog == null,
                            onClick = {
                                val targetToSd = toSd
                                installDialog = OpInstallDialogState(
                                    op = op,
                                    toSd = targetToSd,
                                    phase = OpInstallPhase.Running,
                                    pct = 2,
                                    stage = "正在提交干员「${op.name}」推送任务…",
                                )
                                scope.launch {
                                    try {
                                        val res = api?.installOperator(op.id, targetToSd)
                                        if (res == null || !res.ok) {
                                            val errText = res?.message?.ifBlank { "启动安装失败" } ?: "后端接口未就绪"
                                            installDialog = installDialog?.copy(
                                                phase = OpInstallPhase.Error,
                                                pct = 0,
                                                stage = "启动推送失败",
                                                errorMsg = errText,
                                            )
                                        } else {
                                            onRefreshState()
                                        }
                                    } catch (e: Throwable) {
                                        installDialog = installDialog?.copy(
                                            phase = OpInstallPhase.Error,
                                            pct = 0,
                                            stage = "启动推送失败",
                                            errorMsg = e.message ?: "未知错误",
                                        )
                                    }
                                }
                            },
                        )
                        if (op.isInstalled) {
                            Spacer(modifier = Modifier.width(6.dp))
                            ArkOutlinedButton(
                                text = "卸载",
                                compact = true,
                                tone = BadgeTone.Danger,
                                enabled = state.epm.connected && api != null && !state.busy,
                                onClick = { pendingUninstall = op },
                            )
                        }
                    }
                }
            }
        }

        // Pagination footer
        item(key = "op_pagination") {
            Row(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(top = 4.dp),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = "第 $page / ${pageData.totalPages} 页",
                    style = MaterialTheme.typography.labelMedium,
                    color = c.muted,
                )
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    ArkOutlinedButton(
                        text = "上一页",
                        compact = true,
                        enabled = page > 1 && !loading,
                        onClick = { scope.launch { loadOperators(page - 1) } },
                    )
                    ArkOutlinedButton(
                        text = "下一页",
                        compact = true,
                        enabled = page < pageData.totalPages && !loading,
                        onClick = { scope.launch { loadOperators(page + 1) } },
                    )
                }
            }
        }
        }
    }

    installDialog?.let { dlg ->
        OperatorInstallDialog(
            dlg = dlg,
            api = api,
            onClose = {
                installDialog = null
                onRefreshState()
                scope.launch { loadOperators(page) }
            },
        )
    }

    pendingUninstall?.let { op ->
        ArkConfirmDialog(
            title = "卸载干员素材",
            message = "确定从设备卸载干员「${op.name}」吗？",
            confirmLabel = "卸载",
            isDanger = true,
            onConfirm = {
                pendingUninstall = null
                scope.launch {
                    try {
                        val res = api?.uninstallOperator(op.id, op.name)
                        onToast(res?.message?.ifBlank { "已卸载 ${op.name}" } ?: "已卸载")
                        onRefreshState()
                        loadOperators(page)
                    } catch (e: Throwable) {
                        onToast("卸载失败: ${e.message}")
                    }
                }
            },
            onDismiss = { pendingUninstall = null },
        )
    }
}

@Composable
private fun OperatorInstallDialog(
    dlg: OpInstallDialogState,
    api: ArkApiClient?,
    onClose: () -> Unit,
) {
    val c = ArkTheme.colors
    val done = dlg.phase != OpInstallPhase.Running
    val badge = when (dlg.phase) {
        OpInstallPhase.Running -> "推送中" to BadgeTone.Info
        OpInstallPhase.Success -> "已完成" to BadgeTone.Ok
        OpInstallPhase.Error -> "失败" to BadgeTone.Danger
    }
    val barColor = when (dlg.phase) {
        OpInstallPhase.Running -> c.accent
        OpInstallPhase.Success -> c.ok
        OpInstallPhase.Error -> c.danger
    }

    Dialog(
        onDismissRequest = { if (done) onClose() },
        properties = DialogProperties(
            dismissOnBackPress = done,
            dismissOnClickOutside = done,
        ),
    ) {
        Surface(
            shape = RoundedCornerShape(2.dp),
            color = c.surface,
            border = BorderStroke(1.dp, c.borderStrong),
            modifier = Modifier.fillMaxWidth(),
        ) {
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(14.dp),
                verticalArrangement = Arrangement.spacedBy(12.dp),
            ) {
                ArkSectionHeader(
                    indexTag = "PUSH //",
                    title = "干员素材推送",
                    badgeText = badge.first,
                    badgeTone = badge.second,
                )

                Row(
                    modifier = Modifier
                        .fillMaxWidth()
                        .background(c.surfaceSub, RoundedCornerShape(2.dp))
                        .border(1.dp, c.border, RoundedCornerShape(2.dp))
                        .padding(10.dp),
                    horizontalArrangement = Arrangement.spacedBy(10.dp),
                    verticalAlignment = Alignment.CenterVertically,
                ) {
                    ArkPreviewImage(
                        api = api,
                        pathOrUrl = api?.operatorPreviewUrl(dlg.op.id).orEmpty(),
                        placeholderLabel = "OP",
                        modifier = Modifier.size(56.dp),
                    )
                    Column(
                        modifier = Modifier.weight(1f),
                        verticalArrangement = Arrangement.spacedBy(3.dp),
                    ) {
                        Text(
                            text = dlg.op.name,
                            style = MaterialTheme.typography.titleSmall,
                            color = c.text,
                            fontWeight = FontWeight.Bold,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        Text(
                            text = listOfNotNull(
                                dlg.op.faction.takeIf { it.isNotBlank() },
                                dlg.op.id,
                            ).joinToString(" · "),
                            fontFamily = FontFamily.Monospace,
                            fontSize = 11.sp,
                            color = c.muted,
                            maxLines = 1,
                            overflow = TextOverflow.Ellipsis,
                        )
                        ArkStatusBadge(
                            text = if (dlg.toSd) "SD 0:/assets/" else "Flash 1:/assets/",
                            tone = BadgeTone.Info,
                        )
                    }
                }

                Column(
                    modifier = Modifier
                        .fillMaxWidth()
                        .background(c.surfaceSub, RoundedCornerShape(2.dp))
                        .border(1.dp, c.border, RoundedCornerShape(2.dp))
                        .padding(horizontal = 10.dp, vertical = 9.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Row(
                        modifier = Modifier.fillMaxWidth(),
                        horizontalArrangement = Arrangement.SpaceBetween,
                        verticalAlignment = Alignment.CenterVertically,
                    ) {
                        Text(
                            text = dlg.stage.ifBlank { "准备中…" },
                            style = MaterialTheme.typography.bodySmall,
                            color = c.text,
                            maxLines = 2,
                            overflow = TextOverflow.Ellipsis,
                            modifier = Modifier.weight(1f),
                        )
                        Spacer(modifier = Modifier.width(8.dp))
                        Text(
                            text = "${dlg.pct.coerceIn(0, 100)}%",
                            fontFamily = FontFamily.Monospace,
                            fontSize = 12.sp,
                            fontWeight = FontWeight.Bold,
                            color = barColor,
                        )
                    }
                    LinearProgressIndicator(
                        progress = { dlg.pct.coerceIn(0, 100).coerceAtLeast(2) / 100f },
                        modifier = Modifier
                            .fillMaxWidth()
                            .height(5.dp),
                        color = barColor,
                        trackColor = c.border,
                    )
                }

                if (dlg.phase == OpInstallPhase.Success) {
                    Surface(
                        shape = RoundedCornerShape(2.dp),
                        color = c.okSoft,
                        border = BorderStroke(1.dp, c.ok.copy(alpha = 0.65f)),
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(horizontal = 10.dp, vertical = 8.dp),
                            verticalArrangement = Arrangement.spacedBy(2.dp),
                        ) {
                            Text(
                                text = "传输已完成",
                                style = MaterialTheme.typography.labelLarge,
                                color = c.ok,
                                fontWeight = FontWeight.Bold,
                            )
                            Text(
                                text = "干员「${dlg.op.name}」已写入设备并完成热刷新，可直接切换查看。",
                                style = MaterialTheme.typography.bodySmall,
                                color = c.text,
                            )
                        }
                    }
                } else if (dlg.phase == OpInstallPhase.Error) {
                    Surface(
                        shape = RoundedCornerShape(2.dp),
                        color = c.dangerSoft,
                        border = BorderStroke(1.dp, c.danger.copy(alpha = 0.65f)),
                        modifier = Modifier.fillMaxWidth(),
                    ) {
                        Column(
                            modifier = Modifier
                                .fillMaxWidth()
                                .padding(horizontal = 10.dp, vertical = 8.dp),
                            verticalArrangement = Arrangement.spacedBy(2.dp),
                        ) {
                            Text(
                                text = "推送失败",
                                style = MaterialTheme.typography.labelLarge,
                                color = c.danger,
                                fontWeight = FontWeight.Bold,
                            )
                            Text(
                                text = dlg.errorMsg.ifBlank { dlg.stage.ifBlank { "干员素材推送失败，请检查 USB 连接后重试。" } },
                                style = MaterialTheme.typography.bodySmall,
                                color = c.text,
                            )
                        }
                    }
                }

                ArkPrimaryButton(
                    text = when (dlg.phase) {
                        OpInstallPhase.Running -> "推送中…"
                        OpInstallPhase.Success -> "完成"
                        OpInstallPhase.Error -> "关闭"
                    },
                    enabled = done,
                    modifier = Modifier.fillMaxWidth(),
                    onClick = onClose,
                )
            }
        }
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun AppsPane(
    state: AppStateSnapshot,
    prefs: AppPrefsState,
    appPrefs: AppPrefs,
    api: ArkApiClient?,
    onRefreshState: () -> Unit,
    onToast: (String) -> Unit,
) {
    val c = ArkTheme.colors
    val scope = rememberCoroutineScope()
    var showUninstallDialog by remember { mutableStateOf(false) }
    var refreshing by remember { mutableStateOf(false) }

    val catalog = state.apps.catalog
    val allSelected = catalog.isNotEmpty() && catalog.all { it.selected }
    val hasSelected = catalog.any { it.selected }

    ArkPullToRefreshBox(
        isRefreshing = refreshing,
        onRefresh = {
            if (refreshing) return@ArkPullToRefreshBox
            scope.launch {
                refreshing = true
                try {
                    api?.refreshCloudStore("apps")
                    onRefreshState()
                    delay(350L)
                } catch (e: Throwable) {
                    onToast("刷新失败: ${e.message}")
                } finally {
                    refreshing = false
                }
            }
        },
        modifier = Modifier.fillMaxSize(),
    ) {
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            verticalArrangement = Arrangement.spacedBy(8.dp),
            contentPadding = PaddingValues(bottom = 12.dp),
        ) {
        item(key = "apps_controls") {
            ArkCard(accentTop = true) {
                ArkSectionHeader(
                    title = "第三方应用商店",
                    badgeText = "${catalog.size} 款",
                    badgeTone = BadgeTone.Info,
                    trailing = {
                        ArkOutlinedButton(
                            text = "刷新云端",
                            compact = true,
                            enabled = api != null,
                            onClick = {
                                scope.launch {
                                    try {
                                        val res = api?.refreshCloudStore("apps")
                                        onToast(res?.message?.ifBlank { "正在刷新应用商店…" } ?: "正在刷新")
                                        onRefreshState()
                                    } catch (e: Throwable) {
                                        onToast("刷新失败: ${e.message}")
                                    }
                                }
                            },
                        )
                    },
                )

                ArkSegmentedBar(
                    items = listOf(
                        "flash" to "板载 Flash (1:/apps)",
                        "sd" to "TF 卡 (0:/apps)",
                    ),
                    selectedKey = if (state.apps.toSd && state.epm.sdMounted) "sd" else "flash",
                    disabledKeys = if (state.epm.sdMounted) emptySet() else setOf("sd"),
                    onSelect = { key ->
                        val nextToSd = key == "sd"
                        appPrefs.setInstallToSd(nextToSd)
                        scope.launch {
                            try {
                                api?.setAppsTargetSd(nextToSd)
                                onRefreshState()
                            } catch (e: Throwable) {
                                onToast("切换安装位置失败: ${e.message}")
                            }
                        }
                    },
                )

                FlowRow(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                    verticalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    ArkOutlinedButton(
                        text = if (allSelected) "取消全选" else "全选",
                        compact = true,
                        enabled = api != null && catalog.isNotEmpty(),
                        onClick = {
                            scope.launch {
                                try {
                                    api?.selectAllApps(!allSelected)
                                    onRefreshState()
                                } catch (e: Throwable) {
                                    onToast("操作失败: ${e.message}")
                                }
                            }
                        },
                    )
                    ArkPrimaryButton(
                        text = "安装选中",
                        compact = true,
                        enabled = state.epm.connected && hasSelected && !state.busy,
                        onClick = {
                            scope.launch {
                                try {
                                    val res = api?.installSelectedApps()
                                    onToast(res?.message?.ifBlank { "开始安装选中应用…" } ?: "开始安装")
                                    onRefreshState()
                                } catch (e: Throwable) {
                                    onToast("安装失败: ${e.message}")
                                }
                            }
                        },
                    )
                    if (state.apps.outdatedCount > 0) {
                        ArkOutlinedButton(
                            text = "一键更新 (${state.apps.outdatedCount})",
                            compact = true,
                            tone = BadgeTone.Warn,
                            enabled = state.epm.connected && !state.busy,
                            onClick = {
                                scope.launch {
                                    try {
                                        val res = api?.updateAllOutdatedApps()
                                        onToast(res?.message?.ifBlank { "开始更新过期应用…" } ?: "开始更新")
                                        onRefreshState()
                                    } catch (e: Throwable) {
                                        onToast("更新失败: ${e.message}")
                                    }
                                }
                            },
                        )
                    }
                    ArkOutlinedButton(
                        text = "卸载选中",
                        compact = true,
                        tone = BadgeTone.Danger,
                        enabled = state.epm.connected && hasSelected && !state.busy,
                        onClick = { showUninstallDialog = true },
                    )
                }
            }
        }

        itemsIndexed(catalog, key = { _, item -> item.slug }) { idx, app ->
            AppCatalogCard(
                app = app,
                api = api,
                connected = state.epm.connected,
                busy = state.busy,
                onToggleSelect = {
                    scope.launch {
                        try {
                            api?.toggleAppSelection(idx)
                            onRefreshState()
                        } catch (e: Throwable) {
                            onToast("勾选失败: ${e.message}")
                        }
                    }
                },
                onTogglePack = { packId, nextSelected ->
                    scope.launch {
                        try {
                            api?.toggleAppDataPack(app.slug, packId, nextSelected)
                            onRefreshState()
                        } catch (e: Throwable) {
                            onToast("切换资源包失败: ${e.message}")
                        }
                    }
                },
            )
        }
        }
    }

    if (showUninstallDialog) {
        ArkConfirmDialog(
            title = "卸载选中应用",
            message = "确定从设备卸载当前已勾选的第三方应用吗？",
            confirmLabel = "卸载",
            isDanger = true,
            onConfirm = {
                showUninstallDialog = false
                scope.launch {
                    try {
                        val res = api?.uninstallSelectedApps()
                        onToast(res?.message?.ifBlank { "开始卸载选中应用…" } ?: "开始卸载")
                        onRefreshState()
                    } catch (e: Throwable) {
                        onToast("卸载失败: ${e.message}")
                    }
                }
            },
            onDismiss = { showUninstallDialog = false },
        )
    }
}

@OptIn(ExperimentalLayoutApi::class)
@Composable
private fun AppCatalogCard(
    app: AppCatalogItem,
    api: ArkApiClient?,
    connected: Boolean,
    busy: Boolean,
    onToggleSelect: () -> Unit,
    onTogglePack: (packId: String, nextSelected: Boolean) -> Unit,
) {
    val c = ArkTheme.colors
    val isInstalled = app.installedFlash || app.installedSd

    ArkCard(contentPadding = 10.dp) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            ArkPreviewImage(
                api = api,
                pathOrUrl = api?.appIconUrl(app.slug).orEmpty(),
                placeholderLabel = "APP",
                contentScale = ContentScale.Fit,
                modifier = Modifier.size(42.dp),
            )
            Column(
                modifier = Modifier.weight(1f),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Text(
                        text = app.name,
                        style = MaterialTheme.typography.titleSmall,
                        color = c.text,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f, fill = false),
                    )
                    if (app.updateStatus == "update_available") {
                        ArkStatusBadge(text = "可更新", tone = BadgeTone.Warn)
                    } else if (isInstalled) {
                        ArkStatusBadge(
                            text = "已装 ${app.installedVersion}".trim(),
                            tone = BadgeTone.Ok,
                        )
                    }
                }
                Text(
                    text = "${app.slug} · v${app.version} · ${formatBytes(app.size)}",
                    fontFamily = FontFamily.Monospace,
                    fontSize = 11.sp,
                    color = c.muted,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            Checkbox(
                checked = app.selected,
                onCheckedChange = { onToggleSelect() },
                enabled = !busy,
                colors = CheckboxDefaults.colors(
                    checkedColor = c.accent,
                    uncheckedColor = c.borderStrong,
                    checkmarkColor = c.onAccent,
                ),
            )
        }

        if (app.desc.isNotBlank()) {
            Text(
                text = app.desc,
                style = MaterialTheme.typography.bodySmall,
                color = c.muted,
                maxLines = 2,
                overflow = TextOverflow.Ellipsis,
            )
        }

        if (app.dataPacks.isNotEmpty()) {
            FlowRow(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                verticalArrangement = Arrangement.spacedBy(6.dp),
            ) {
                app.dataPacks.forEach { pack ->
                    val active = pack.required || pack.selected
                    Surface(
                        shape = RoundedCornerShape(2.dp),
                        color = if (active) c.accentSoft else c.surfaceSub,
                        border = BorderStroke(1.dp, if (active) c.accent else c.border),
                        modifier = Modifier.clickable(enabled = !pack.required && !busy) {
                            onTogglePack(pack.id, !pack.selected)
                        },
                    ) {
                        Text(
                            text = buildString {
                                append(pack.name.ifBlank { pack.id })
                                if (pack.required) append(" (必选)")
                            },
                            modifier = Modifier.padding(horizontal = 7.dp, vertical = 4.dp),
                            fontSize = 11.sp,
                            color = if (active) c.accent else c.muted,
                        )
                    }
                }
            }
        }
    }
}

@Composable
private fun ThemesPane(
    state: AppStateSnapshot,
    api: ArkApiClient?,
    themesResponse: ThemeListResponse?,
    onRefreshState: () -> Unit,
    onRefreshThemes: () -> Unit,
    onPickThemeZip: () -> Unit,
    onToast: (String) -> Unit,
) {
    val c = ArkTheme.colors
    val scope = rememberCoroutineScope()

    var busyKey by remember { mutableStateOf("") }
    var refreshing by remember { mutableStateOf(false) }
    var pendingDeleteTheme by remember { mutableStateOf<ThemePackStatus?>(null) }

    val allThemes = themesResponse?.themes.orEmpty()
    val activeId = themesResponse?.deviceThemeId?.ifBlank { state.flash.themeId }.orEmpty()
    val official = remember(allThemes) { allThemes.filter { !it.isCustom && it.id in OFFICIAL_THEME_IDS } }
    val community = remember(allThemes) { allThemes.filter { !it.isCustom && it.id !in OFFICIAL_THEME_IDS } }
    val custom = remember(allThemes) { allThemes.filter { it.isCustom } }

    ArkPullToRefreshBox(
        isRefreshing = refreshing,
        onRefresh = {
            if (refreshing) return@ArkPullToRefreshBox
            scope.launch {
                refreshing = true
                try {
                    api?.refreshThemes()
                    onRefreshThemes()
                    delay(300L)
                } catch (e: Throwable) {
                    onToast("刷新失败: ${e.message}")
                } finally {
                    refreshing = false
                }
            }
        },
        modifier = Modifier.fillMaxSize(),
    ) {
        LazyColumn(
            modifier = Modifier.fillMaxSize(),
            verticalArrangement = Arrangement.spacedBy(8.dp),
            contentPadding = PaddingValues(bottom = 12.dp),
        ) {
        item(key = "themes_header") {
            ArkCard(accentTop = true) {
                ArkSectionHeader(
                    title = "主题包管理",
                    badgeText = if (activeId.isNotBlank()) "当前: $activeId" else "${allThemes.size} 套",
                    badgeTone = BadgeTone.Info,
                )
                Row(
                    modifier = Modifier.fillMaxWidth(),
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    ArkOutlinedButton(
                        text = if (busyKey == "refresh") "同步中…" else "刷新云端",
                        compact = true,
                        enabled = api != null && busyKey.isEmpty(),
                        modifier = Modifier.weight(1f),
                        onClick = {
                            scope.launch {
                                busyKey = "refresh"
                                try {
                                    api?.refreshThemes()
                                    onToast("云端主题库已刷新")
                                    onRefreshThemes()
                                } catch (e: Throwable) {
                                    onToast("刷新失败: ${e.message}")
                                } finally {
                                    busyKey = ""
                                }
                            }
                        },
                    )
                    ArkPrimaryButton(
                        text = "导入自定义 (.zip)",
                        compact = true,
                        enabled = busyKey.isEmpty(),
                        modifier = Modifier.weight(1.3f),
                        onClick = onPickThemeZip,
                    )
                }
            }
        }

        if (official.isNotEmpty()) {
            item(key = "sec_official") {
                SectionDividerLabel("OFFICIAL // 官方主题 (${official.size})")
            }
            items(official, key = { "off_${it.id}" }) { theme ->
                ThemePackCard(
                    theme = theme,
                    api = api,
                    isActive = theme.id.equals(activeId, ignoreCase = true),
                    connected = state.epm.connected,
                    busy = busyKey.isNotEmpty() || state.busy,
                    onDownload = {
                        scope.launch {
                            busyKey = "dl_${theme.id}"
                            try {
                                val res = api?.downloadTheme(theme.id)
                                onToast(res?.message?.ifBlank { "已缓存 ${theme.name}" } ?: "已缓存")
                                onRefreshThemes()
                            } catch (e: Throwable) {
                                onToast("下载失败: ${e.message}")
                            } finally {
                                busyKey = ""
                            }
                        }
                    },
                    onInstall = { apply ->
                        scope.launch {
                            busyKey = "inst_${theme.id}"
                            try {
                                val res = api?.installTheme(theme.id, apply)
                                onToast(res?.message?.ifBlank { "推送完成" } ?: "推送完成")
                                onRefreshThemes()
                                onRefreshState()
                            } catch (e: Throwable) {
                                onToast("推送失败: ${e.message}")
                            } finally {
                                busyKey = ""
                            }
                        }
                    },
                    onApply = {
                        scope.launch {
                            busyKey = "apply_${theme.id}"
                            try {
                                val res = api?.applyTheme(theme.id)
                                onToast(res?.message?.ifBlank { "已应用 ${theme.name}" } ?: "已应用")
                                onRefreshThemes()
                                onRefreshState()
                            } catch (e: Throwable) {
                                onToast("切换失败: ${e.message}")
                            } finally {
                                busyKey = ""
                            }
                        }
                    },
                    onDelete = null,
                )
            }
        }

        if (community.isNotEmpty()) {
            item(key = "sec_community") {
                SectionDividerLabel("STORE // 社区云端主题 (${community.size})")
            }
            items(community, key = { "com_${it.id}" }) { theme ->
                ThemePackCard(
                    theme = theme,
                    api = api,
                    isActive = theme.id.equals(activeId, ignoreCase = true),
                    connected = state.epm.connected,
                    busy = busyKey.isNotEmpty() || state.busy,
                    onDownload = {
                        scope.launch {
                            busyKey = "dl_${theme.id}"
                            try {
                                val res = api?.downloadTheme(theme.id)
                                onToast(res?.message?.ifBlank { "已缓存 ${theme.name}" } ?: "已缓存")
                                onRefreshThemes()
                            } catch (e: Throwable) {
                                onToast("下载失败: ${e.message}")
                            } finally {
                                busyKey = ""
                            }
                        }
                    },
                    onInstall = { apply ->
                        scope.launch {
                            busyKey = "inst_${theme.id}"
                            try {
                                val res = api?.installTheme(theme.id, apply)
                                onToast(res?.message?.ifBlank { "推送完成" } ?: "推送完成")
                                onRefreshThemes()
                                onRefreshState()
                            } catch (e: Throwable) {
                                onToast("推送失败: ${e.message}")
                            } finally {
                                busyKey = ""
                            }
                        }
                    },
                    onApply = {
                        scope.launch {
                            busyKey = "apply_${theme.id}"
                            try {
                                val res = api?.applyTheme(theme.id)
                                onToast(res?.message?.ifBlank { "已应用 ${theme.name}" } ?: "已应用")
                                onRefreshThemes()
                                onRefreshState()
                            } catch (e: Throwable) {
                                onToast("切换失败: ${e.message}")
                            } finally {
                                busyKey = ""
                            }
                        }
                    },
                    onDelete = null,
                )
            }
        }

        if (custom.isNotEmpty()) {
            item(key = "sec_custom") {
                SectionDividerLabel("CUSTOM // 已导入自定义主题 (${custom.size})")
            }
            items(custom, key = { "cus_${it.id}" }) { theme ->
                ThemePackCard(
                    theme = theme,
                    api = api,
                    isActive = theme.id.equals(activeId, ignoreCase = true),
                    connected = state.epm.connected,
                    busy = busyKey.isNotEmpty() || state.busy,
                    onDownload = {},
                    onInstall = { apply ->
                        scope.launch {
                            busyKey = "inst_${theme.id}"
                            try {
                                val res = api?.installTheme(theme.id, apply)
                                onToast(res?.message?.ifBlank { "推送完成" } ?: "推送完成")
                                onRefreshThemes()
                                onRefreshState()
                            } catch (e: Throwable) {
                                onToast("推送失败: ${e.message}")
                            } finally {
                                busyKey = ""
                            }
                        }
                    },
                    onApply = {
                        scope.launch {
                            busyKey = "apply_${theme.id}"
                            try {
                                val res = api?.applyTheme(theme.id)
                                onToast(res?.message?.ifBlank { "已应用 ${theme.name}" } ?: "已应用")
                                onRefreshThemes()
                                onRefreshState()
                            } catch (e: Throwable) {
                                onToast("切换失败: ${e.message}")
                            } finally {
                                busyKey = ""
                            }
                        }
                    },
                    onDelete = { pendingDeleteTheme = theme },
                )
            }
        }
        }
    }

    pendingDeleteTheme?.let { t ->
        ArkConfirmDialog(
            title = "删除自定义主题",
            message = "确定删除本地已导入的自定义主题「${t.name}」缓存吗？",
            confirmLabel = "删除",
            isDanger = true,
            onConfirm = {
                pendingDeleteTheme = null
                scope.launch {
                    busyKey = "del_${t.id}"
                    try {
                        val res = api?.deleteCustomTheme(t.id)
                        onToast(res?.message?.ifBlank { "已删除 ${t.name}" } ?: "已删除")
                        onRefreshThemes()
                        onRefreshState()
                    } catch (e: Throwable) {
                        onToast("删除失败: ${e.message}")
                    } finally {
                        busyKey = ""
                    }
                }
            },
            onDismiss = { pendingDeleteTheme = null },
        )
    }
}

@Composable
private fun SectionDividerLabel(text: String) {
    val c = ArkTheme.colors
    Text(
        text = text,
        style = MaterialTheme.typography.labelMedium,
        color = c.muted,
        modifier = Modifier.padding(top = 4.dp, bottom = 2.dp),
    )
}

@Composable
private fun ThemePackCard(
    theme: ThemePackStatus,
    api: ArkApiClient?,
    isActive: Boolean,
    connected: Boolean,
    busy: Boolean,
    onDownload: () -> Unit,
    onInstall: (apply: Boolean) -> Unit,
    onApply: () -> Unit,
    onDelete: (() -> Unit)?,
) {
    val c = ArkTheme.colors
    val accentColor = parseHexColor(theme.accent, c.accent)

    ArkCard(accentTop = isActive, contentPadding = 10.dp) {
        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.spacedBy(10.dp),
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (theme.previewUrl.isNotBlank()) {
                ArkPreviewImage(
                    api = api,
                    pathOrUrl = theme.previewUrl,
                    placeholderLabel = "THM",
                    modifier = Modifier.size(44.dp),
                )
            } else {
                Box(
                    modifier = Modifier
                        .size(44.dp)
                        .background(accentColor.copy(alpha = 0.16f), RoundedCornerShape(2.dp))
                        .border(1.dp, accentColor, RoundedCornerShape(2.dp)),
                    contentAlignment = Alignment.Center,
                ) {
                    Box(
                        modifier = Modifier
                            .size(16.dp)
                            .background(accentColor)
                    )
                }
            }
            Column(
                modifier = Modifier.weight(1f),
                verticalArrangement = Arrangement.spacedBy(2.dp),
            ) {
                Row(
                    verticalAlignment = Alignment.CenterVertically,
                    horizontalArrangement = Arrangement.spacedBy(6.dp),
                ) {
                    Text(
                        text = theme.name,
                        style = MaterialTheme.typography.titleSmall,
                        color = c.text,
                        maxLines = 1,
                        overflow = TextOverflow.Ellipsis,
                        modifier = Modifier.weight(1f, fill = false),
                    )
                    if (isActive) {
                        ArkStatusBadge(text = "使用中", tone = BadgeTone.Ok)
                    } else if (theme.isBuiltin) {
                        ArkStatusBadge(text = "内置", tone = BadgeTone.Info)
                    } else if (theme.ready || theme.cached) {
                        ArkStatusBadge(text = "已缓存", tone = BadgeTone.Neutral)
                    }
                }
                Text(
                    text = listOfNotNull(
                        theme.id,
                        theme.author.takeIf { it.isNotBlank() },
                        theme.totalBytes.takeIf { it > 0L }?.let { formatBytes(it) },
                    ).joinToString(" · "),
                    fontFamily = FontFamily.Monospace,
                    fontSize = 11.sp,
                    color = c.muted,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
        }

        Row(
            modifier = Modifier.fillMaxWidth(),
            horizontalArrangement = Arrangement.End,
            verticalAlignment = Alignment.CenterVertically,
        ) {
            if (!theme.isBuiltin && !theme.ready && theme.downloadable) {
                ArkOutlinedButton(
                    text = "缓存",
                    compact = true,
                    enabled = !busy,
                    onClick = onDownload,
                )
                Spacer(modifier = Modifier.width(6.dp))
            }
            if (!theme.isBuiltin) {
                ArkPrimaryButton(
                    text = "推送并应用",
                    compact = true,
                    enabled = connected && !busy,
                    onClick = { onInstall(true) },
                )
            } else {
                ArkPrimaryButton(
                    text = "应用",
                    compact = true,
                    enabled = connected && !busy,
                    onClick = onApply,
                )
            }
            if (onDelete != null) {
                Spacer(modifier = Modifier.width(6.dp))
                ArkOutlinedButton(
                    text = "删除",
                    compact = true,
                    tone = BadgeTone.Danger,
                    enabled = !busy,
                    onClick = onDelete,
                )
            }
        }
    }
}
