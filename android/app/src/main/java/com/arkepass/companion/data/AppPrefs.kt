package com.arkepass.companion.data

import android.content.Context
import android.content.SharedPreferences
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update

/**
 * Immutable snapshot of persisted Android Companion App preferences.
 * Read synchronously on cold start from SharedPreferences to prevent any frame-0 theme flash.
 */
data class AppPrefsState(
    val uiTheme: String = THEME_RHINE,
    val lastTab: String = TAB_OVERVIEW,
    val lastAssetsSubTab: String = ASSETS_OPERATORS,
    val installToSd: Boolean = false,
    val lastFilePath: String = DEFAULT_FILE_PATH,
    val selectedDeviceId: String = "",
    val operatorSearch: String = "",
    val mirrorPrefix: String = "",
) {
    val isDark: Boolean
        get() = uiTheme == THEME_PRTS

    companion object {
        const val THEME_RHINE = "rhine"
        const val THEME_PRTS = "prts"

        const val TAB_OVERVIEW = "overview"
        const val TAB_ASSETS = "assets"
        const val TAB_FILES = "files"
        const val TAB_UPDATE = "update"

        const val ASSETS_OPERATORS = "operators"
        const val ASSETS_APPS = "apps"
        const val ASSETS_THEMES = "themes"

        const val DEFAULT_FILE_PATH = "1:/"
    }
}

/**
 * Synchronous SharedPreferences-backed preference store with reactive [StateFlow].
 */
class AppPrefs(context: Context) {

    private val prefs: SharedPreferences = context.applicationContext
        .getSharedPreferences(PREFS_NAME, Context.MODE_PRIVATE)

    private val _state = MutableStateFlow(readSnapshot())
    val state: StateFlow<AppPrefsState> = _state.asStateFlow()

    val current: AppPrefsState
        get() = _state.value

    private fun readSnapshot(): AppPrefsState {
        val rawTheme = prefs.getString(KEY_UI_THEME, AppPrefsState.THEME_RHINE)
        val theme = if (rawTheme == AppPrefsState.THEME_PRTS) {
            AppPrefsState.THEME_PRTS
        } else {
            AppPrefsState.THEME_RHINE
        }

        val rawTab = prefs.getString(KEY_LAST_TAB, AppPrefsState.TAB_OVERVIEW)
        val tab = when (rawTab) {
            AppPrefsState.TAB_OVERVIEW,
            AppPrefsState.TAB_ASSETS,
            AppPrefsState.TAB_FILES,
            AppPrefsState.TAB_UPDATE -> rawTab
            else -> AppPrefsState.TAB_OVERVIEW
        }

        val rawSub = prefs.getString(KEY_LAST_ASSETS_SUB_TAB, AppPrefsState.ASSETS_OPERATORS)
        val sub = when (rawSub) {
            AppPrefsState.ASSETS_OPERATORS,
            AppPrefsState.ASSETS_APPS,
            AppPrefsState.ASSETS_THEMES -> rawSub
            else -> AppPrefsState.ASSETS_OPERATORS
        }

        val rawPath = prefs.getString(KEY_LAST_FILE_PATH, AppPrefsState.DEFAULT_FILE_PATH)
            ?.trim()
            ?.takeIf { it.isNotEmpty() }
            ?: AppPrefsState.DEFAULT_FILE_PATH

        return AppPrefsState(
            uiTheme = theme,
            lastTab = tab,
            lastAssetsSubTab = sub,
            installToSd = prefs.getBoolean(KEY_INSTALL_TO_SD, false),
            lastFilePath = rawPath,
            selectedDeviceId = prefs.getString(KEY_SELECTED_DEVICE_ID, "").orEmpty(),
            operatorSearch = prefs.getString(KEY_OPERATOR_SEARCH, "").orEmpty(),
            mirrorPrefix = prefs.getString(KEY_MIRROR_PREFIX, "").orEmpty(),
        )
    }

    fun setUiTheme(theme: String) {
        val normalized = if (theme == AppPrefsState.THEME_PRTS) {
            AppPrefsState.THEME_PRTS
        } else {
            AppPrefsState.THEME_RHINE
        }
        if (_state.value.uiTheme == normalized) return
        prefs.edit().putString(KEY_UI_THEME, normalized).apply()
        _state.update { it.copy(uiTheme = normalized) }
    }

    fun toggleUiTheme(): String {
        val next = if (_state.value.isDark) AppPrefsState.THEME_RHINE else AppPrefsState.THEME_PRTS
        setUiTheme(next)
        return next
    }

    fun setLastTab(tab: String) {
        val normalized = when (tab) {
            AppPrefsState.TAB_OVERVIEW,
            AppPrefsState.TAB_ASSETS,
            AppPrefsState.TAB_FILES,
            AppPrefsState.TAB_UPDATE -> tab
            else -> AppPrefsState.TAB_OVERVIEW
        }
        if (_state.value.lastTab == normalized) return
        prefs.edit().putString(KEY_LAST_TAB, normalized).apply()
        _state.update { it.copy(lastTab = normalized) }
    }

    fun setLastAssetsSubTab(subTab: String) {
        val normalized = when (subTab) {
            AppPrefsState.ASSETS_OPERATORS,
            AppPrefsState.ASSETS_APPS,
            AppPrefsState.ASSETS_THEMES -> subTab
            else -> AppPrefsState.ASSETS_OPERATORS
        }
        if (_state.value.lastAssetsSubTab == normalized) return
        prefs.edit().putString(KEY_LAST_ASSETS_SUB_TAB, normalized).apply()
        _state.update { it.copy(lastAssetsSubTab = normalized) }
    }

    fun setInstallToSd(toSd: Boolean) {
        if (_state.value.installToSd == toSd) return
        prefs.edit().putBoolean(KEY_INSTALL_TO_SD, toSd).apply()
        _state.update { it.copy(installToSd = toSd) }
    }

    fun setLastFilePath(path: String) {
        val normalized = path.trim().ifEmpty { AppPrefsState.DEFAULT_FILE_PATH }
        if (_state.value.lastFilePath == normalized) return
        prefs.edit().putString(KEY_LAST_FILE_PATH, normalized).apply()
        _state.update { it.copy(lastFilePath = normalized) }
    }

    fun setSelectedDeviceId(deviceId: String) {
        val normalized = deviceId.trim()
        if (_state.value.selectedDeviceId == normalized) return
        prefs.edit().putString(KEY_SELECTED_DEVICE_ID, normalized).apply()
        _state.update { it.copy(selectedDeviceId = normalized) }
    }

    fun setOperatorSearch(query: String) {
        if (_state.value.operatorSearch == query) return
        prefs.edit().putString(KEY_OPERATOR_SEARCH, query).apply()
        _state.update { it.copy(operatorSearch = query) }
    }

    fun setMirrorPrefix(prefix: String) {
        val normalized = prefix.trim()
        if (_state.value.mirrorPrefix == normalized) return
        prefs.edit().putString(KEY_MIRROR_PREFIX, normalized).apply()
        _state.update { it.copy(mirrorPrefix = normalized) }
    }

    companion object {
        private const val PREFS_NAME = "arkepass_prefs"
        private const val KEY_UI_THEME = "ui_theme"
        private const val KEY_LAST_TAB = "last_tab"
        private const val KEY_LAST_ASSETS_SUB_TAB = "last_assets_sub_tab"
        private const val KEY_INSTALL_TO_SD = "install_to_sd"
        private const val KEY_LAST_FILE_PATH = "last_file_path"
        private const val KEY_SELECTED_DEVICE_ID = "selected_device_id"
        private const val KEY_OPERATOR_SEARCH = "operator_search"
        private const val KEY_MIRROR_PREFIX = "mirror_prefix"
    }
}
