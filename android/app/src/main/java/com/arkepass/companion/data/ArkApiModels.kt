package com.arkepass.companion.data

/**
 * Typed data models matching the exact JSON payloads returned by the embedded Go server
 * (`tools/flasher_gui/core/webui_server.go`, `theme_packs.go`, `cloud_store.go`, `updater.go`).
 */

data class ActionResult(
    val ok: Boolean = true,
    val message: String = "",
    val output: String = "",
    val appliedThemeId: String = "",
    val id: String = "",
)

data class LogEntry(
    val seq: Int,
    val line: String,
)

data class ProgressState(
    val pct: Int = 0,
    val stage: String = "",
)

data class EpmDeviceEntry(
    val id: String,
    val serial: String = "",
    val path: String = "",
    val label: String = "",
    val model: String = "",
    val active: Boolean = false,
)

data class EpmState(
    val connected: Boolean = false,
    val deviceId: String = "",
    val serial: String = "",
    val selectedId: String = "",
    val devices: List<EpmDeviceEntry> = emptyList(),
    val model: String = "",
    val kernel: String = "",
    val screen: String = "",
    val display: String = "",
    val sdMounted: Boolean = false,
    val nandTotal: Long = 0L,
    val nandFree: Long = 0L,
)

data class RndisState(
    val online: Boolean = false,
    val ip: String = "",
    val targetIp: String = "",
    val isWifiIp: Boolean = false,
)

data class OtaState(
    val available: Boolean = false,
    val bootedSlot: String = "",
    val activeSlot: String = "",
    val confirmedSlot: String = "",
    val trialPending: Boolean = false,
    val slotAValid: Boolean = false,
    val slotBValid: Boolean = false,
    val slotATag: String = "",
    val slotBTag: String = "",
)

data class TimeSyncState(
    val syncedAt: String = "",
    val device: String = "",
)

data class FlashState(
    val hasFw: Boolean = false,
    val fwSummary: String = "",
    val fwErr: String = "",
    val uiTheme: Int = 0,
    val themeId: String = "",
)

data class BundleState(
    val sourceName: String = "",
    val tag: String = "",
    val hasFw: Boolean = false,
    val hasSd: Boolean = false,
    val fwSummary: String = "",
    val activeVariant: String = "",
)

data class AppDataPackItem(
    val id: String,
    val name: String = "",
    val desc: String = "",
    val required: Boolean = false,
    val selected: Boolean = false,
    val size: Long = 0L,
    val cached: Boolean = false,
)

data class AppCatalogItem(
    val slug: String,
    val name: String,
    val desc: String = "",
    val version: String = "",
    val author: String = "",
    val category: String = "",
    val size: Long = 0L,
    val selected: Boolean = false,
    val source: String = "",
    val cached: Boolean = false,
    val cloudVersion: String = "",
    val cloudUpdateAvailable: Boolean = false,
    val installedFlash: Boolean = false,
    val installedSd: Boolean = false,
    val installedVersion: String = "",
    val updateStatus: String = "",
    val storageHint: String = "",
    val dataPacks: List<AppDataPackItem> = emptyList(),
)

data class AppsState(
    val toSd: Boolean = false,
    val outdatedCount: Int = 0,
    val catalog: List<AppCatalogItem> = emptyList(),
)

data class MirrorPreset(
    val id: String,
    val label: String,
    val prefix: String,
)

data class UpdaterConfigModel(
    val repo: String = "",
    val mirrorPrefix: String = "",
    val autoCheck: Boolean = true,
)

data class ReleaseArtifactSummary(
    val version: String = "",
    val versionCode: Int = 0,
    val asset: String = "",
    val url: String = "",
    val size: Long = 0L,
    val notes: String = "",
)

data class RemoteVariantView(
    val id: String,
    val label: String = "",
    val desc: String = "",
    val fwTag: String = "",
    val epuCached: Boolean = false,
    val sdCached: Boolean = false,
)

data class DeviceFirmwareStatus(
    val connected: Boolean = false,
    val bootedSlot: String = "",
    val currentVersion: String = "",
    val latestVersion: String = "",
    val variant: String = "",
    val updateAvailable: Boolean = false,
    val status: String = "",
)

data class UpdateSnapshot(
    val appVersion: String = "",
    val appCommit: String = "",
    val checking: Boolean = false,
    val downloading: Boolean = false,
    val downloadTask: String = "",
    val downloadPct: Int = 0,
    val downloadSpeedKb: Int = 0,
    val downloadStage: String = "",
    val lastChecked: String = "",
    val lastError: String = "",
    val manifestReady: Boolean = false,
    val publishedAt: String = "",
    val releaseUrl: String = "",
    val androidUpdateAvailable: Boolean = false,
    val androidLatest: ReleaseArtifactSummary = ReleaseArtifactSummary(),
    val androidCached: Boolean = false,
    val appUpdateAvailable: Boolean = false,
    val firmwareLatestVersion: String = "",
    val firmwareNotes: String = "",
    val firmwareVariants: List<RemoteVariantView> = emptyList(),
    val firmwareUpdateAvailable: Boolean = false,
    val deviceFirmware: DeviceFirmwareStatus = DeviceFirmwareStatus(),
    val config: UpdaterConfigModel = UpdaterConfigModel(),
    val mirrorPresets: List<MirrorPreset> = emptyList(),
)

data class AppStateSnapshot(
    val appVersion: String = "",
    val platform: String = "android",
    val mobileMode: Boolean = true,
    val busy: Boolean = false,
    val progress: ProgressState = ProgressState(),
    val bundle: BundleState = BundleState(),
    val epm: EpmState = EpmState(),
    val ota: OtaState = OtaState(),
    val rndis: RndisState = RndisState(),
    val flash: FlashState = FlashState(),
    val apps: AppsState = AppsState(),
    val timeSync: TimeSyncState = TimeSyncState(),
    val update: UpdateSnapshot? = null,
    val logs: List<LogEntry> = emptyList(),
) {
    val isConnected: Boolean
        get() = epm.connected || rndis.online
}

data class ThemePackStatus(
    val id: String,
    val index: Int = -1,
    val name: String,
    val accent: String = "#23ADE5",
    val isDark: Boolean = false,
    val easterEgg: String = "",
    val author: String = "",
    val version: String = "",
    val description: String = "",
    val isCustom: Boolean = false,
    val isBuiltin: Boolean = false,
    val isStoreTheme: Boolean = false,
    val cached: Boolean = false,
    val ready: Boolean = false,
    val downloadable: Boolean = false,
    val fileCount: Int = 0,
    val totalBytes: Long = 0L,
    val previewUrl: String = "",
    val source: String = "",
)

data class ThemeListResponse(
    val ok: Boolean = true,
    val packsRoot: String = "",
    val packsReady: Boolean = false,
    val deviceTheme: Int = 0,
    val deviceThemeId: String = "",
    val flashTheme: Int = 0,
    val flashThemeId: String = "",
    val storeLoaded: Boolean = false,
    val storeBranch: String = "",
    val themes: List<ThemePackStatus> = emptyList(),
)

data class CloudOperatorEntry(
    val id: String,
    val name: String,
    val codeName: String = "",
    val faction: String = "",
    val author: String = "",
    val desc: String = "",
    val version: String = "",
    val resolution: String = "",
    val storageHint: String = "",
    val size: Long = 0L,
    val cached: Boolean = false,
    val hasPreview: Boolean = false,
    val installedFlash: Boolean = false,
    val installedSd: Boolean = false,
) {
    val isInstalled: Boolean
        get() = installedFlash || installedSd
}

data class CloudOperatorPage(
    val page: Int = 1,
    val pageSize: Int = 24,
    val total: Int = 0,
    val totalPages: Int = 1,
    val factions: List<String> = emptyList(),
    val items: List<CloudOperatorEntry> = emptyList(),
)

data class EpmFileEntry(
    val name: String,
    val path: String,
    val isDir: Boolean = false,
    val size: Long = 0L,
    val protected: Boolean = false,
    val displayName: String = "",
    val subtitle: String = "",
    val kind: String = "",
    val thumbUrl: String = "",
)

data class FileListResponse(
    val ok: Boolean = true,
    val error: String = "",
    val drive: String = "1:",
    val path: String = "1:/",
    val sdMounted: Boolean = false,
    val entries: List<EpmFileEntry> = emptyList(),
)

class ArkApiException(message: String, val httpCode: Int = 0) : Exception(message)
