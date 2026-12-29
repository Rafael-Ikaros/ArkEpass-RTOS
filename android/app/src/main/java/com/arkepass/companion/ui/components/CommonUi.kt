package com.arkepass.companion.ui.components

import android.graphics.Bitmap
import androidx.compose.animation.core.animateFloatAsState
import androidx.compose.animation.core.tween
import androidx.compose.foundation.BorderStroke
import androidx.compose.foundation.Image
import androidx.compose.foundation.background
import androidx.compose.foundation.border
import androidx.compose.foundation.clickable
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.BoxScope
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ColumnScope
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.RowScope
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.layout.width
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.ButtonDefaults
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.LinearProgressIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedButton
import androidx.compose.material3.Surface
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.pulltorefresh.PullToRefreshBox
import androidx.compose.material3.pulltorefresh.PullToRefreshDefaults
import androidx.compose.material3.pulltorefresh.rememberPullToRefreshState
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.draw.alpha
import androidx.compose.ui.draw.clip
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.graphics.asImageBitmap
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.text.style.TextOverflow
import androidx.compose.ui.unit.Dp
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp
import com.arkepass.companion.data.ArkApiClient
import com.arkepass.companion.ui.theme.ArkTheme
import java.util.Locale

enum class BadgeTone {
    Neutral,
    Ok,
    Info,
    Warn,
    Danger,
}

@Composable
fun ArkCard(
    modifier: Modifier = Modifier,
    accentTop: Boolean = false,
    contentPadding: Dp = 12.dp,
    content: @Composable ColumnScope.() -> Unit,
) {
    val c = ArkTheme.colors
    val shape = RoundedCornerShape(2.dp)
    Surface(
        modifier = modifier.fillMaxWidth(),
        shape = shape,
        color = c.surface,
        border = BorderStroke(1.dp, c.border),
        tonalElevation = 0.dp,
        shadowElevation = 0.dp,
    ) {
        Column(modifier = Modifier.fillMaxWidth()) {
            if (accentTop) {
                Box(
                    modifier = Modifier
                        .fillMaxWidth()
                        .height(2.5.dp)
                        .background(c.accent)
                )
            }
            Column(
                modifier = Modifier
                    .fillMaxWidth()
                    .padding(contentPadding),
                verticalArrangement = Arrangement.spacedBy(10.dp),
                content = content,
            )
        }
    }
}

@Composable
fun ArkSectionHeader(
    title: String,
    modifier: Modifier = Modifier,
    indexTag: String? = null,
    badgeText: String? = null,
    badgeTone: BadgeTone = BadgeTone.Neutral,
    trailing: (@Composable RowScope.() -> Unit)? = null,
) {
    val c = ArkTheme.colors
    Row(
        modifier = modifier.fillMaxWidth(),
        verticalAlignment = Alignment.CenterVertically,
        horizontalArrangement = Arrangement.SpaceBetween,
    ) {
        Row(
            modifier = Modifier.weight(1f),
            verticalAlignment = Alignment.CenterVertically,
            horizontalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            if (!indexTag.isNullOrBlank()) {
                Text(
                    text = indexTag,
                    style = MaterialTheme.typography.labelMedium,
                    color = c.accent,
                    maxLines = 1,
                )
            }
            Text(
                text = title,
                style = MaterialTheme.typography.titleMedium,
                color = c.text,
                maxLines = 1,
                overflow = TextOverflow.Ellipsis,
            )
            if (!badgeText.isNullOrBlank()) {
                ArkStatusBadge(text = badgeText, tone = badgeTone)
            }
        }
        if (trailing != null) {
            Spacer(modifier = Modifier.width(8.dp))
            Row(
                verticalAlignment = Alignment.CenterVertically,
                horizontalArrangement = Arrangement.spacedBy(6.dp),
                content = trailing,
            )
        }
    }
}

@Composable
fun ArkStatusBadge(
    text: String,
    tone: BadgeTone = BadgeTone.Neutral,
    modifier: Modifier = Modifier,
) {
    val c = ArkTheme.colors
    val (bg, fg, borderColor) = when (tone) {
        BadgeTone.Ok -> Triple(c.okSoft, c.ok, c.ok.copy(alpha = 0.45f))
        BadgeTone.Info -> Triple(c.secSoft, c.sec, c.sec.copy(alpha = 0.45f))
        BadgeTone.Warn -> Triple(c.warnSoft, c.warn, c.warn.copy(alpha = 0.45f))
        BadgeTone.Danger -> Triple(c.dangerSoft, c.danger, c.danger.copy(alpha = 0.45f))
        BadgeTone.Neutral -> Triple(c.surfaceSub, c.muted, c.border)
    }
    Box(
        modifier = modifier
            .background(bg, RoundedCornerShape(2.dp))
            .border(1.dp, borderColor, RoundedCornerShape(2.dp))
            .padding(horizontal = 6.dp, vertical = 2.dp),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = text,
            color = fg,
            fontSize = 10.5.sp,
            lineHeight = 13.sp,
            fontFamily = FontFamily.Monospace,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

@Composable
fun ArkPrimaryButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    compact: Boolean = false,
) {
    val c = ArkTheme.colors
    Button(
        onClick = onClick,
        enabled = enabled,
        modifier = modifier.height(if (compact) 34.dp else 40.dp),
        shape = RoundedCornerShape(2.dp),
        contentPadding = PaddingValues(
            horizontal = if (compact) 10.dp else 14.dp,
            vertical = 0.dp,
        ),
        colors = ButtonDefaults.buttonColors(
            containerColor = c.accent,
            contentColor = c.onAccent,
            disabledContainerColor = c.surfaceSub,
            disabledContentColor = c.dim,
        ),
    ) {
        Text(
            text = text,
            fontSize = if (compact) 12.sp else 13.sp,
            fontWeight = FontWeight.SemiBold,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

@Composable
fun ArkOutlinedButton(
    text: String,
    onClick: () -> Unit,
    modifier: Modifier = Modifier,
    enabled: Boolean = true,
    compact: Boolean = false,
    tone: BadgeTone = BadgeTone.Neutral,
) {
    val c = ArkTheme.colors
    val (fg, border) = when (tone) {
        BadgeTone.Danger -> c.danger to c.danger.copy(alpha = 0.65f)
        BadgeTone.Warn -> c.warn to c.warn.copy(alpha = 0.65f)
        BadgeTone.Ok -> c.ok to c.ok.copy(alpha = 0.65f)
        BadgeTone.Info -> c.sec to c.sec.copy(alpha = 0.65f)
        BadgeTone.Neutral -> c.text to c.borderStrong
    }
    OutlinedButton(
        onClick = onClick,
        enabled = enabled,
        modifier = modifier.height(if (compact) 34.dp else 40.dp),
        shape = RoundedCornerShape(2.dp),
        border = BorderStroke(1.dp, if (enabled) border else c.border),
        contentPadding = PaddingValues(
            horizontal = if (compact) 10.dp else 14.dp,
            vertical = 0.dp,
        ),
        colors = ButtonDefaults.outlinedButtonColors(
            containerColor = c.surfaceSub,
            contentColor = fg,
            disabledContainerColor = c.surface,
            disabledContentColor = c.dim,
        ),
    ) {
        Text(
            text = text,
            fontSize = if (compact) 12.sp else 13.sp,
            fontWeight = FontWeight.Medium,
            maxLines = 1,
            overflow = TextOverflow.Ellipsis,
        )
    }
}

@Composable
fun ArkSegmentedBar(
    items: List<Pair<String, String>>,
    selectedKey: String,
    onSelect: (String) -> Unit,
    modifier: Modifier = Modifier,
    disabledKeys: Set<String> = emptySet(),
) {
    val c = ArkTheme.colors
    Row(
        modifier = modifier
            .fillMaxWidth()
            .background(c.surfaceSub, RoundedCornerShape(2.dp))
            .border(1.dp, c.borderStrong, RoundedCornerShape(2.dp)),
    ) {
        items.forEachIndexed { idx, (key, label) ->
            val selected = key == selectedKey
            val disabled = key in disabledKeys
            Box(
                modifier = Modifier
                    .weight(1f)
                    .height(36.dp)
                    .background(if (selected) c.accent else Color.Transparent)
                    .clickable(enabled = !disabled) { onSelect(key) }
                    .padding(horizontal = 6.dp),
                contentAlignment = Alignment.Center,
            ) {
                Text(
                    text = label,
                    color = when {
                        selected -> c.onAccent
                        disabled -> c.dim
                        else -> c.text
                    },
                    fontSize = 12.5.sp,
                    fontWeight = if (selected) FontWeight.Bold else FontWeight.Medium,
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
            }
            if (idx < items.lastIndex) {
                Box(
                    modifier = Modifier
                        .width(1.dp)
                        .height(36.dp)
                        .background(c.border)
                )
            }
        }
    }
}

@Composable
fun ArkProgressBanner(
    pct: Int,
    stage: String,
    modifier: Modifier = Modifier,
) {
    val c = ArkTheme.colors
    val clamped = pct.coerceIn(0, 100)
    Surface(
        modifier = modifier.fillMaxWidth(),
        shape = RoundedCornerShape(2.dp),
        color = c.surfaceSub,
        border = BorderStroke(1.dp, c.accent),
    ) {
        Column(
            modifier = Modifier
                .fillMaxWidth()
                .padding(horizontal = 12.dp, vertical = 9.dp),
            verticalArrangement = Arrangement.spacedBy(6.dp),
        ) {
            Row(
                modifier = Modifier.fillMaxWidth(),
                horizontalArrangement = Arrangement.SpaceBetween,
                verticalAlignment = Alignment.CenterVertically,
            ) {
                Text(
                    text = stage.ifBlank { "执行中…" },
                    style = MaterialTheme.typography.bodySmall,
                    color = c.text,
                    modifier = Modifier.weight(1f),
                    maxLines = 1,
                    overflow = TextOverflow.Ellipsis,
                )
                Spacer(modifier = Modifier.width(8.dp))
                Text(
                    text = "$clamped%",
                    style = MaterialTheme.typography.labelMedium,
                    color = c.accent,
                )
            }
            LinearProgressIndicator(
                progress = { (clamped.coerceAtLeast(2)) / 100f },
                modifier = Modifier
                    .fillMaxWidth()
                    .height(4.dp),
                color = c.accent,
                trackColor = c.border,
            )
        }
    }
}

@Composable
fun ArkPreviewImage(
    api: ArkApiClient?,
    pathOrUrl: String,
    placeholderLabel: String,
    modifier: Modifier = Modifier,
    contentScale: ContentScale = ContentScale.Crop,
) {
    val c = ArkTheme.colors
    var bitmap by remember(api?.baseUrl, pathOrUrl) { mutableStateOf<Bitmap?>(null) }

    LaunchedEffect(api?.baseUrl, pathOrUrl) {
        bitmap = if (api != null && pathOrUrl.isNotBlank()) {
            api.loadPreviewBitmap(pathOrUrl)
        } else {
            null
        }
    }

    val imageAlpha by animateFloatAsState(
        targetValue = if (bitmap != null) 1f else 0f,
        animationSpec = tween(durationMillis = 180),
        label = "arkPreviewFade",
    )

    Box(
        modifier = modifier
            .clip(RoundedCornerShape(2.dp))
            .background(c.surfaceSub)
            .border(1.dp, c.border, RoundedCornerShape(2.dp)),
        contentAlignment = Alignment.Center,
    ) {
        Text(
            text = placeholderLabel,
            style = MaterialTheme.typography.labelSmall,
            color = c.dim,
            maxLines = 1,
        )
        val bmp = bitmap
        if (bmp != null && !bmp.isRecycled) {
            Image(
                bitmap = bmp.asImageBitmap(),
                contentDescription = placeholderLabel,
                contentScale = contentScale,
                modifier = Modifier
                    .fillMaxSize()
                    .alpha(imageAlpha),
            )
        }
    }
}

@Composable
fun ArkConfirmDialog(
    title: String,
    message: String,
    confirmLabel: String = "确认",
    dismissLabel: String = "取消",
    isDanger: Boolean = false,
    onConfirm: () -> Unit,
    onDismiss: () -> Unit,
) {
    val c = ArkTheme.colors
    AlertDialog(
        onDismissRequest = onDismiss,
        shape = RoundedCornerShape(2.dp),
        containerColor = c.surface,
        titleContentColor = c.text,
        textContentColor = c.muted,
        title = {
            Text(
                text = title,
                style = MaterialTheme.typography.titleMedium,
                color = c.text,
            )
        },
        text = {
            Text(
                text = message,
                style = MaterialTheme.typography.bodyMedium,
                color = c.muted,
            )
        },
        confirmButton = {
            Button(
                onClick = onConfirm,
                shape = RoundedCornerShape(2.dp),
                colors = ButtonDefaults.buttonColors(
                    containerColor = if (isDanger) c.danger else c.accent,
                    contentColor = if (isDanger) Color.White else c.onAccent,
                ),
            ) {
                Text(text = confirmLabel, fontWeight = FontWeight.SemiBold)
            }
        },
        dismissButton = {
            TextButton(
                onClick = onDismiss,
                shape = RoundedCornerShape(2.dp),
            ) {
                Text(text = dismissLabel, color = c.muted)
            }
        },
    )
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
fun ArkPullToRefreshBox(
    isRefreshing: Boolean,
    onRefresh: () -> Unit,
    modifier: Modifier = Modifier,
    content: @Composable BoxScope.() -> Unit,
) {
    val c = ArkTheme.colors
    val pullState = rememberPullToRefreshState()
    PullToRefreshBox(
        isRefreshing = isRefreshing,
        onRefresh = onRefresh,
        state = pullState,
        modifier = modifier,
        indicator = {
            PullToRefreshDefaults.Indicator(
                state = pullState,
                isRefreshing = isRefreshing,
                containerColor = c.surface,
                color = c.accent,
                modifier = Modifier.align(Alignment.TopCenter),
            )
        },
        content = content,
    )
}

fun formatBytes(bytes: Long): String {
    if (bytes <= 0L) return "0 B"
    val kb = 1024.0
    val mb = kb * 1024.0
    val gb = mb * 1024.0
    return when {
        bytes >= gb -> String.format(Locale.US, "%.2f GB", bytes / gb)
        bytes >= mb -> String.format(Locale.US, "%.1f MB", bytes / mb)
        bytes >= kb -> String.format(Locale.US, "%.1f KB", bytes / kb)
        else -> "$bytes B"
    }
}

fun parseHexColor(hex: String?, fallback: Color): Color {
    val raw = hex?.trim().orEmpty()
    if (raw.isEmpty()) return fallback
    return try {
        Color(android.graphics.Color.parseColor(if (raw.startsWith("#")) raw else "#$raw"))
    } catch (_: Throwable) {
        fallback
    }
}
