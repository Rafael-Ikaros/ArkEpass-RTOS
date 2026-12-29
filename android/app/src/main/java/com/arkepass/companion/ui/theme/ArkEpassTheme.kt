package com.arkepass.companion.ui.theme

import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material3.ColorScheme
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.Shapes
import androidx.compose.material3.Typography
import androidx.compose.material3.darkColorScheme
import androidx.compose.material3.lightColorScheme
import androidx.compose.runtime.Composable
import androidx.compose.runtime.CompositionLocalProvider
import androidx.compose.runtime.Immutable
import androidx.compose.runtime.ReadOnlyComposable
import androidx.compose.runtime.remember
import androidx.compose.runtime.staticCompositionLocalOf
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.text.TextStyle
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.text.font.FontWeight
import androidx.compose.ui.unit.dp
import androidx.compose.ui.unit.sp

/**
 * ArkEPass RTOS Industrial Drafting Design System.
 * Direct 1:1 port of the Rhine Lab (light) & PRTS (dark) tokens in `theme.css`:
 * sharp 0-2dp architectural geometry, hairline borders, and monospace telemetry labels.
 */
@Immutable
data class ArkEpassColors(
    val isDark: Boolean,
    val bg: Color,
    val surface: Color,
    val surfaceSub: Color,
    val surfaceHover: Color,
    val border: Color,
    val borderStrong: Color,
    val text: Color,
    val muted: Color,
    val dim: Color,
    val accent: Color,
    val accentHover: Color,
    val accentSoft: Color,
    val onAccent: Color,
    val sec: Color,
    val secSoft: Color,
    val ok: Color,
    val okSoft: Color,
    val warn: Color,
    val warnSoft: Color,
    val danger: Color,
    val dangerSoft: Color,
    val termBg: Color,
    val termText: Color,
)

val RhineLightColors = ArkEpassColors(
    isDark = false,
    bg = Color(0xFFF3EDE2),
    surface = Color(0xFFFBF8F2),
    surfaceSub = Color(0xFFEFE7D8),
    surfaceHover = Color(0xFFE6DCC8),
    border = Color(0xFFD4C9B8),
    borderStrong = Color(0xFFB8AA95),
    text = Color(0xFF14130F),
    muted = Color(0xFF5B554B),
    dim = Color(0xFF8A8174),
    accent = Color(0xFFE8722A),
    accentHover = Color(0xFFD15F19),
    accentSoft = Color(0xFFF8E3D4),
    onAccent = Color(0xFFFFFFFF),
    sec = Color(0xFF3A6A8C),
    secSoft = Color(0xFFDCE7EE),
    ok = Color(0xFF367756),
    okSoft = Color(0xFFDCEBE2),
    warn = Color(0xFFB4690E),
    warnSoft = Color(0xFFF7EAD3),
    danger = Color(0xFFB83227),
    dangerSoft = Color(0xFFF6DCD9),
    termBg = Color(0xFF181714),
    termText = Color(0xFFECE7DC),
)

val PrtsDarkColors = ArkEpassColors(
    isDark = true,
    bg = Color(0xFF0A0D13),
    surface = Color(0xFF111822),
    surfaceSub = Color(0xFF16202E),
    surfaceHover = Color(0xFF1D2A3D),
    border = Color(0xFF223247),
    borderStrong = Color(0xFF344D6C),
    text = Color(0xFFE8EEF6),
    muted = Color(0xFF8EA5BC),
    dim = Color(0xFF5E748B),
    accent = Color(0xFF23ADE5),
    accentHover = Color(0xFF3DC0F5),
    accentSoft = Color(0xFF102A3B),
    onAccent = Color(0xFF0A0D13),
    sec = Color(0xFFF0B429),
    secSoft = Color(0xFF2B2414),
    ok = Color(0xFF2ECC71),
    okSoft = Color(0xFF122E22),
    warn = Color(0xFFF0B429),
    warnSoft = Color(0xFF2B2414),
    danger = Color(0xFFE74C3C),
    dangerSoft = Color(0xFF311718),
    termBg = Color(0xFF070A0F),
    termText = Color(0xFFD6E4F0),
)

val LocalArkEpassColors = staticCompositionLocalOf { RhineLightColors }

val ArkEpassShapes = Shapes(
    extraSmall = RoundedCornerShape(0.dp),
    small = RoundedCornerShape(2.dp),
    medium = RoundedCornerShape(2.dp),
    large = RoundedCornerShape(2.dp),
    extraLarge = RoundedCornerShape(2.dp),
)

val ArkEpassTypography = Typography(
    titleLarge = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Bold,
        fontSize = 18.sp,
        lineHeight = 24.sp,
        letterSpacing = 0.sp,
    ),
    titleMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Bold,
        fontSize = 15.sp,
        lineHeight = 20.sp,
        letterSpacing = 0.1.sp,
    ),
    titleSmall = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.SemiBold,
        fontSize = 13.sp,
        lineHeight = 18.sp,
    ),
    bodyLarge = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Normal,
        fontSize = 14.sp,
        lineHeight = 20.sp,
    ),
    bodyMedium = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Normal,
        fontSize = 13.sp,
        lineHeight = 18.sp,
    ),
    bodySmall = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.Normal,
        fontSize = 12.sp,
        lineHeight = 16.sp,
    ),
    labelLarge = TextStyle(
        fontFamily = FontFamily.SansSerif,
        fontWeight = FontWeight.SemiBold,
        fontSize = 13.sp,
        lineHeight = 18.sp,
    ),
    labelMedium = TextStyle(
        fontFamily = FontFamily.Monospace,
        fontWeight = FontWeight.SemiBold,
        fontSize = 11.sp,
        lineHeight = 15.sp,
        letterSpacing = 0.4.sp,
    ),
    labelSmall = TextStyle(
        fontFamily = FontFamily.Monospace,
        fontWeight = FontWeight.Medium,
        fontSize = 10.sp,
        lineHeight = 14.sp,
        letterSpacing = 0.5.sp,
    ),
)

@Immutable
data class AppThemeSpec(
    val colors: ArkEpassColors,
    val materialScheme: ColorScheme,
)

private fun ArkEpassColors.toMaterialColorScheme(): ColorScheme {
    return if (isDark) {
        darkColorScheme(
            primary = accent,
            onPrimary = onAccent,
            primaryContainer = accentSoft,
            onPrimaryContainer = accent,
            secondary = sec,
            onSecondary = bg,
            secondaryContainer = secSoft,
            onSecondaryContainer = sec,
            tertiary = ok,
            onTertiary = bg,
            tertiaryContainer = okSoft,
            onTertiaryContainer = ok,
            background = bg,
            onBackground = text,
            surface = surface,
            onSurface = text,
            surfaceVariant = surfaceSub,
            onSurfaceVariant = muted,
            outline = border,
            outlineVariant = borderStrong,
            error = danger,
            onError = Color.White,
            errorContainer = dangerSoft,
            onErrorContainer = danger,
        )
    } else {
        lightColorScheme(
            primary = accent,
            onPrimary = onAccent,
            primaryContainer = accentSoft,
            onPrimaryContainer = accent,
            secondary = sec,
            onSecondary = Color.White,
            secondaryContainer = secSoft,
            onSecondaryContainer = sec,
            tertiary = ok,
            onTertiary = Color.White,
            tertiaryContainer = okSoft,
            onTertiaryContainer = ok,
            background = bg,
            onBackground = text,
            surface = surface,
            onSurface = text,
            surfaceVariant = surfaceSub,
            onSurfaceVariant = muted,
            outline = border,
            outlineVariant = borderStrong,
            error = danger,
            onError = Color.White,
            errorContainer = dangerSoft,
            onErrorContainer = danger,
        )
    }
}

@Composable
fun rememberAppTheme(isDark: Boolean): AppThemeSpec {
    return remember(isDark) {
        val colors = if (isDark) PrtsDarkColors else RhineLightColors
        AppThemeSpec(
            colors = colors,
            materialScheme = colors.toMaterialColorScheme(),
        )
    }
}

object ArkTheme {
    val colors: ArkEpassColors
        @Composable
        @ReadOnlyComposable
        get() = LocalArkEpassColors.current
}

@Composable
fun ArkEpassTheme(
    isDark: Boolean,
    content: @Composable () -> Unit,
) {
    val spec = rememberAppTheme(isDark)
    CompositionLocalProvider(LocalArkEpassColors provides spec.colors) {
        MaterialTheme(
            colorScheme = spec.materialScheme,
            typography = ArkEpassTypography,
            shapes = ArkEpassShapes,
            content = content,
        )
    }
}
