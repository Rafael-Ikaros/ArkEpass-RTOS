package com.arkepass.companion.data

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import android.util.LruCache
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.withContext
import org.json.JSONArray
import org.json.JSONObject
import java.io.BufferedInputStream
import java.io.ByteArrayOutputStream
import java.io.DataOutputStream
import java.io.IOException
import java.io.InputStream
import java.io.OutputStream
import java.net.HttpURLConnection
import java.net.URL
import java.net.URLEncoder
import java.nio.charset.StandardCharsets
import java.util.UUID

/**
 * Lightweight, zero-dependency loopback HTTP API client for the embedded Go backend
 * (`127.0.0.1:<port>`). Uses coroutines (`Dispatchers.IO`), [HttpURLConnection], and `org.json`.
 */
class ArkApiClient(baseUrl: String) {

    val baseUrl: String = baseUrl.substringBefore('?').trimEnd('/')

    private val bitmapCache: LruCache<String, Bitmap> = object : LruCache<String, Bitmap>(
        minOf(16 * 1024 * 1024, (Runtime.getRuntime().maxMemory() / 16L).toInt().coerceAtLeast(4 * 1024 * 1024))
    ) {
        override fun sizeOf(key: String, value: Bitmap): Int = value.byteCount
    }

    // ---- URL Helpers ----

    fun resolveUrl(pathOrUrl: String): String {
        val raw = pathOrUrl.trim()
        if (raw.startsWith("http://") || raw.startsWith("https://")) return raw
        return if (raw.startsWith("/")) "$baseUrl$raw" else "$baseUrl/$raw"
    }

    fun operatorPreviewUrl(opId: String): String =
        "$baseUrl/api/store/operators/preview/${urlEncode(opId)}"

    fun appIconUrl(slug: String): String =
        "$baseUrl/api/apps/icon/${urlEncode(slug)}"

    fun fileDownloadUrl(devicePath: String): String =
        "$baseUrl/api/files/download?path=${urlEncode(devicePath)}"

    fun fileThumbUrl(devicePath: String): String =
        "$baseUrl/api/files/thumb?path=${urlEncode(devicePath)}"

    // ---- State & Device Control ----

    suspend fun getState(logSince: Int = 0): AppStateSnapshot = withContext(Dispatchers.IO) {
        val json = getJson("/api/state?log_since=$logSince")
        parseAppState(json)
    }

    suspend fun probeAll(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/probe-all"))
    }

    suspend fun selectDevice(deviceId: String): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/device/select", JSONObject().put("id", deviceId)))
    }

    suspend fun sendRemoteCmd(cmd: String): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/remote/cmd", JSONObject().put("cmd", cmd)))
    }

    suspend fun syncTime(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/remote/sync-time"))
    }

    // ---- Themes ----

    suspend fun listThemes(): ThemeListResponse = withContext(Dispatchers.IO) {
        parseThemeList(getJson("/api/themes/list"))
    }

    suspend fun refreshThemes(): ThemeListResponse = withContext(Dispatchers.IO) {
        parseThemeList(postJson("/api/themes/refresh"))
    }

    suspend fun applyTheme(themeId: String): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/themes/apply", JSONObject().put("theme_id", themeId)))
    }

    suspend fun downloadTheme(themeId: String): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/themes/download", JSONObject().put("theme_id", themeId)))
    }

    suspend fun installTheme(themeId: String, apply: Boolean): ActionResult = withContext(Dispatchers.IO) {
        val body = JSONObject()
            .put("theme_id", themeId)
            .put("apply", apply)
        parseActionResult(postJson("/api/themes/install", body))
    }

    suspend fun importThemeZip(
        fileName: String,
        inputStream: InputStream,
        apply: Boolean = false,
        selectForFlash: Boolean = false,
    ): ActionResult = withContext(Dispatchers.IO) {
        val fields = buildMap {
            if (apply) put("apply", "true")
            if (selectForFlash) put("select_for_flash", "true")
        }
        val json = postMultipart("/api/themes/import", fields, "file", fileName, inputStream)
        val themeObj = json.optJSONObject("theme")
        ActionResult(
            ok = json.optBoolean("ok", true),
            message = json.optString("message", ""),
            appliedThemeId = themeObj?.optString("id", "").orEmpty(),
            id = themeObj?.optString("id", "").orEmpty(),
        )
    }

    suspend fun deleteCustomTheme(themeId: String): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/themes/delete", JSONObject().put("theme_id", themeId)))
    }

    // ---- Cloud Operators Store ----

    suspend fun getOperatorsPage(
        page: Int = 1,
        pageSize: Int = 24,
        query: String = "",
        faction: String = "",
        kind: String = "all",
    ): CloudOperatorPage = withContext(Dispatchers.IO) {
        val params = buildString {
            append("page=").append(page.coerceAtLeast(1))
            append("&page_size=").append(pageSize.coerceIn(1, 100))
            if (query.isNotBlank()) append("&q=").append(urlEncode(query.trim()))
            if (faction.isNotBlank()) append("&faction=").append(urlEncode(faction.trim()))
            if (kind.isNotBlank() && kind != "all") append("&kind=").append(urlEncode(kind))
        }
        parseOperatorPage(getJson("/api/store/operators/page?$params"))
    }

    suspend fun refreshCloudStore(target: String = "all"): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/store/refresh", JSONObject().put("target", target)))
    }

    suspend fun downloadOperator(opId: String): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/store/operators/download", JSONObject().put("id", opId)))
    }

    suspend fun installOperator(opId: String, toSd: Boolean): ActionResult = withContext(Dispatchers.IO) {
        val body = JSONObject()
            .put("id", opId)
            .put("to_sd", toSd)
        parseActionResult(postJson("/api/store/operators/install", body))
    }

    suspend fun uninstallOperator(opId: String, name: String = ""): ActionResult = withContext(Dispatchers.IO) {
        val body = JSONObject().put("id", opId)
        if (name.isNotBlank()) body.put("name", name)
        parseActionResult(postJson("/api/store/operators/uninstall", body))
    }

    suspend fun clearOperatorCache(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/store/operators/clear-cache"))
    }

    // ---- App Store ----

    suspend fun setAppsTargetSd(toSd: Boolean): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/apps/target", JSONObject().put("to_sd", toSd)))
    }

    suspend fun toggleAppSelection(index: Int): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/apps/toggle", JSONObject().put("index", index)))
    }

    suspend fun selectAllApps(selected: Boolean): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/apps/select-all", JSONObject().put("selected", selected)))
    }

    suspend fun toggleAppDataPack(slug: String, packId: String, selected: Boolean): ActionResult =
        withContext(Dispatchers.IO) {
            val body = JSONObject()
                .put("slug", slug)
                .put("pack_id", packId)
                .put("selected", selected)
            parseActionResult(postJson("/api/apps/packs/toggle", body))
        }

    suspend fun selectOptionalAppDataPacks(slug: String, selected: Boolean): ActionResult =
        withContext(Dispatchers.IO) {
            val body = JSONObject()
                .put("slug", slug)
                .put("selected", selected)
            parseActionResult(postJson("/api/apps/packs/select-optional", body))
        }

    suspend fun installSelectedApps(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/apps/install"))
    }

    suspend fun uninstallSelectedApps(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/apps/uninstall"))
    }

    suspend fun updateAllOutdatedApps(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/apps/update-all"))
    }

    suspend fun downloadCloudApp(slug: String): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/store/apps/download", JSONObject().put("slug", slug)))
    }

    // ---- Device File Manager ----

    suspend fun listFiles(path: String): FileListResponse = withContext(Dispatchers.IO) {
        val json = getJson("/api/files/list?path=${urlEncode(path)}")
        val err = json.optString("error", "")
        val entriesArr = json.optJSONArray("entries")
        val entries = buildList {
            if (entriesArr != null) {
                for (i in 0 until entriesArr.length()) {
                    val o = entriesArr.optJSONObject(i) ?: continue
                    add(
                        EpmFileEntry(
                            name = o.optString("name", ""),
                            path = o.optString("path", ""),
                            isDir = o.optBoolean("is_dir", false),
                            size = o.optLong("size", 0L),
                            protected = o.optBoolean("protected", false),
                            displayName = o.optString("display_name", ""),
                            subtitle = o.optString("subtitle", ""),
                            kind = o.optString("kind", ""),
                            thumbUrl = o.optString("thumb_url", ""),
                        )
                    )
                }
            }
        }
        FileListResponse(
            ok = err.isEmpty() && json.optBoolean("ok", true),
            error = err,
            drive = json.optString("drive", "1:"),
            path = json.optString("path", path),
            sdMounted = json.optBoolean("sd_mounted", false),
            entries = entries,
        )
    }

    suspend fun createDir(dir: String, name: String): ActionResult = withContext(Dispatchers.IO) {
        val body = JSONObject()
            .put("dir", dir)
            .put("name", name)
        parseActionResult(postJson("/api/files/mkdir", body))
    }

    suspend fun deleteFile(devicePath: String): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/files/delete", JSONObject().put("path", devicePath)))
    }

    suspend fun uploadFile(
        targetDir: String,
        fileName: String,
        inputStream: InputStream,
    ): ActionResult = withContext(Dispatchers.IO) {
        val json = postMultipart(
            path = "/api/files/upload",
            fields = mapOf("dir" to targetDir),
            fileField = "file",
            fileName = fileName,
            inputStream = inputStream,
        )
        parseActionResult(json)
    }

    suspend fun downloadFileToStream(devicePath: String, out: OutputStream): Long =
        withContext(Dispatchers.IO) {
            val conn = openConnection(fileDownloadUrl(devicePath), "GET", readTimeoutMs = 60_000)
            try {
                val code = conn.responseCode
                if (code !in 200..299) {
                    throw ArkApiException("下载失败 (HTTP $code)", code)
                }
                BufferedInputStream(conn.inputStream).use { input ->
                    input.copyTo(out)
                }
            } finally {
                conn.disconnect()
            }
        }

    // ---- Update Center & A/B OTA ----

    suspend fun checkUpdates(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/update/check"))
    }

    suspend fun updateConfig(
        mirrorPrefix: String? = null,
        repo: String? = null,
        autoCheck: Boolean? = null,
        checkAfterSave: Boolean = false,
    ): ActionResult = withContext(Dispatchers.IO) {
        val body = JSONObject().put("check_after_save", checkAfterSave)
        if (mirrorPrefix != null) body.put("mirror_prefix", mirrorPrefix)
        if (repo != null) body.put("repo", repo)
        if (autoCheck != null) body.put("auto_check", autoCheck)
        parseActionResult(postJson("/api/update/config", body))
    }

    suspend fun downloadFirmware(variant: String = "standard", part: String = "epu"): ActionResult =
        withContext(Dispatchers.IO) {
            val body = JSONObject()
                .put("variant", variant)
                .put("part", part)
            parseActionResult(postJson("/api/update/download-fw", body))
        }

    suspend fun startOtaUpgrade(autoReboot: Boolean = true): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/ota/upgrade", JSONObject().put("auto_reboot", autoReboot)))
    }

    suspend fun confirmOta(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/ota/confirm"))
    }

    suspend fun rollbackOta(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/ota/rollback"))
    }

    suspend fun downloadAndInstallAppUpdate(force: Boolean = false): ActionResult =
        withContext(Dispatchers.IO) {
            parseActionResult(postJson("/api/update/self-update", JSONObject().put("force", force)))
        }

    suspend fun openReleasePage(): ActionResult = withContext(Dispatchers.IO) {
        parseActionResult(postJson("/api/update/open-release"))
    }

    // ---- Lightweight Cached Preview Bitmap Loader ----

    suspend fun loadPreviewBitmap(
        pathOrUrl: String,
        maxDimPx: Int = DEFAULT_PREVIEW_MAX_DIM_PX,
    ): Bitmap? = withContext(Dispatchers.IO) {
        if (pathOrUrl.isBlank()) return@withContext null
        val targetDim = maxDimPx.coerceIn(64, 1024)
        val fullUrl = resolveUrl(pathOrUrl)
        val cacheKey = "$fullUrl#$targetDim"
        bitmapCache.get(cacheKey)?.let { cached ->
            if (!cached.isRecycled) return@withContext cached
        }
        val conn = try {
            openConnection(fullUrl, "GET", connectTimeoutMs = 5_000, readTimeoutMs = 15_000)
        } catch (_: Throwable) {
            return@withContext null
        }
        try {
            if (conn.responseCode !in 200..299) return@withContext null
            val contentLen = conn.contentLengthLong
            if (contentLen > MAX_PREVIEW_BYTES) return@withContext null
            val bytes = conn.inputStream.use { readBoundedBytes(it, MAX_PREVIEW_BYTES) } ?: return@withContext null
            if (bytes.isEmpty()) return@withContext null

            val bounds = BitmapFactory.Options().apply { inJustDecodeBounds = true }
            BitmapFactory.decodeByteArray(bytes, 0, bytes.size, bounds)
            if (bounds.outWidth <= 0 || bounds.outHeight <= 0) return@withContext null

            var sampleSize = 1
            val maxSide = maxOf(bounds.outWidth, bounds.outHeight)
            while ((maxSide / sampleSize) > targetDim * 2) {
                sampleSize *= 2
            }

            val decodeOpts = BitmapFactory.Options().apply {
                inSampleSize = sampleSize
                inPreferredConfig = Bitmap.Config.RGB_565
            }
            val bmp = BitmapFactory.decodeByteArray(bytes, 0, bytes.size, decodeOpts) ?: return@withContext null
            bitmapCache.put(cacheKey, bmp)
            bmp
        } catch (_: Throwable) {
            null
        } finally {
            conn.disconnect()
        }
    }

    private fun readBoundedBytes(input: InputStream, maxBytes: Int): ByteArray? {
        val baos = ByteArrayOutputStream()
        val buf = ByteArray(8192)
        var total = 0
        while (true) {
            val n = input.read(buf)
            if (n <= 0) break
            total += n
            if (total > maxBytes) return null
            baos.write(buf, 0, n)
        }
        return baos.toByteArray()
    }

    fun clearBitmapCache() {
        bitmapCache.evictAll()
    }

    // ---- Low-Level HTTP Transport ----

    private fun openConnection(
        fullUrl: String,
        method: String,
        connectTimeoutMs: Int = 8_000,
        readTimeoutMs: Int = 30_000,
    ): HttpURLConnection {
        return (URL(fullUrl).openConnection() as HttpURLConnection).apply {
            requestMethod = method
            connectTimeout = connectTimeoutMs
            readTimeout = readTimeoutMs
            useCaches = false
            doInput = true
            setRequestProperty("Accept", "application/json")
        }
    }

    private fun getJson(path: String): JSONObject {
        val conn = openConnection(resolveUrl(path), "GET")
        return try {
            readJsonResponse(conn)
        } finally {
            conn.disconnect()
        }
    }

    private fun postJson(path: String, body: JSONObject = JSONObject()): JSONObject {
        val conn = openConnection(resolveUrl(path), "POST").apply {
            doOutput = true
            setRequestProperty("Content-Type", "application/json; charset=utf-8")
        }
        return try {
            val payload = body.toString().toByteArray(StandardCharsets.UTF_8)
            conn.setFixedLengthStreamingMode(payload.size)
            conn.outputStream.use { it.write(payload) }
            readJsonResponse(conn)
        } finally {
            conn.disconnect()
        }
    }

    private fun postMultipart(
        path: String,
        fields: Map<String, String>,
        fileField: String,
        fileName: String,
        inputStream: InputStream,
    ): JSONObject {
        val boundary = "----ArkEPassBoundary${UUID.randomUUID().toString().replace("-", "")}"
        val conn = openConnection(resolveUrl(path), "POST", readTimeoutMs = 120_000).apply {
            doOutput = true
            setChunkedStreamingMode(16 * 1024)
            setRequestProperty("Content-Type", "multipart/form-data; boundary=$boundary")
        }
        return try {
            DataOutputStream(conn.outputStream).use { out ->
                fun writeUtf8(text: String) {
                    out.write(text.toByteArray(StandardCharsets.UTF_8))
                }
                for ((k, v) in fields) {
                    val safeKey = k.replace(Regex("[\\r\\n\"]"), "_")
                    writeUtf8("--$boundary\r\n")
                    writeUtf8("Content-Disposition: form-data; name=\"$safeKey\"\r\n\r\n")
                    writeUtf8(v)
                    writeUtf8("\r\n")
                }
                val safeField = fileField.replace(Regex("[\\r\\n\"]"), "_")
                val safeName = fileName.replace(Regex("[\\r\\n\"]"), "_").ifBlank { "upload.bin" }
                writeUtf8("--$boundary\r\n")
                writeUtf8("Content-Disposition: form-data; name=\"$safeField\"; filename=\"$safeName\"\r\n")
                writeUtf8("Content-Type: application/octet-stream\r\n\r\n")
                inputStream.copyTo(out)
                writeUtf8("\r\n--$boundary--\r\n")
                out.flush()
            }
            readJsonResponse(conn)
        } finally {
            conn.disconnect()
        }
    }

    companion object {
        private const val MAX_PREVIEW_BYTES = 4 * 1024 * 1024 // 4 MiB ceiling for thumbnails
        private const val DEFAULT_PREVIEW_MAX_DIM_PX = 320
    }

    private fun readJsonResponse(conn: HttpURLConnection): JSONObject {
        val code = conn.responseCode
        val stream = if (code in 200..299) conn.inputStream else (conn.errorStream ?: conn.inputStream)
        val raw = stream?.use { readAllUtf8(it) }.orEmpty().trim()
        val json = if (raw.startsWith("{")) {
            JSONObject(raw)
        } else {
            if (code !in 200..299) {
                throw ArkApiException("HTTP $code: ${raw.take(160)}", code)
            }
            JSONObject()
        }
        val errMsg = json.optString("error", "").trim()
        if (errMsg.isNotEmpty()) {
            throw ArkApiException(errMsg, code)
        }
        if (code !in 200..299) {
            throw ArkApiException("请求失败 (HTTP $code)", code)
        }
        return json
    }

    private fun readAllUtf8(input: InputStream): String {
        val baos = ByteArrayOutputStream()
        val buf = ByteArray(8192)
        while (true) {
            val n = input.read(buf)
            if (n <= 0) break
            baos.write(buf, 0, n)
        }
        return baos.toString(StandardCharsets.UTF_8.name())
    }

    private fun urlEncode(value: String): String =
        URLEncoder.encode(value, StandardCharsets.UTF_8.name()).replace("+", "%20")

    // ---- JSON Parsers ----

    private fun parseActionResult(json: JSONObject): ActionResult = ActionResult(
        ok = json.optBoolean("ok", true),
        message = json.optString("message", ""),
        output = json.optString("output", ""),
        appliedThemeId = json.optString("applied_theme_id", ""),
        id = json.optString("id", ""),
    )

    private fun parseAppState(json: JSONObject): AppStateSnapshot {
        val progObj = json.optJSONObject("progress")
        val bundleObj = json.optJSONObject("bundle")
        val epmObj = json.optJSONObject("epm")
        val otaObj = json.optJSONObject("ota")
        val rndisObj = json.optJSONObject("rndis")
        val flashObj = json.optJSONObject("flash")
        val appsObj = json.optJSONObject("apps")
        val timeObj = json.optJSONObject("time_sync")
        val updObj = json.optJSONObject("update")

        val devices = epmObj?.optJSONArray("devices")?.let { arr ->
            List(arr.length()) { i ->
                val d = arr.optJSONObject(i) ?: JSONObject()
                EpmDeviceEntry(
                    id = d.optString("id", ""),
                    serial = d.optString("serial", ""),
                    path = d.optString("path", ""),
                    label = d.optString("label", ""),
                    model = d.optString("model", ""),
                    active = d.optBoolean("active", false),
                )
            }
        } ?: emptyList()

        val catalog = appsObj?.optJSONArray("catalog")?.let { arr ->
            List(arr.length()) { i ->
                val c = arr.optJSONObject(i) ?: JSONObject()
                val packs = c.optJSONArray("data_packs")?.let { pArr ->
                    List(pArr.length()) { j ->
                        val p = pArr.optJSONObject(j) ?: JSONObject()
                        AppDataPackItem(
                            id = p.optString("id", ""),
                            name = p.optString("name", ""),
                            desc = p.optString("desc", ""),
                            required = p.optBoolean("required", false),
                            selected = p.optBoolean("selected", false),
                            size = p.optLong("size", 0L),
                            cached = p.optBoolean("cached", false),
                        )
                    }
                } ?: emptyList()
                AppCatalogItem(
                    slug = c.optString("slug", ""),
                    name = c.optString("name", ""),
                    desc = c.optString("desc", ""),
                    version = c.optString("version", ""),
                    author = c.optString("author", ""),
                    category = c.optString("category", ""),
                    size = c.optLong("size", 0L),
                    selected = c.optBoolean("selected", false),
                    source = c.optString("source", ""),
                    cached = c.optBoolean("cached", false),
                    cloudVersion = c.optString("cloud_version", ""),
                    cloudUpdateAvailable = c.optBoolean("cloud_update_available", false),
                    installedFlash = c.optBoolean("installed_flash", false),
                    installedSd = c.optBoolean("installed_sd", false),
                    installedVersion = c.optString("installed_version", ""),
                    updateStatus = c.optString("update_status", ""),
                    storageHint = c.optString("storage_hint", ""),
                    dataPacks = packs,
                )
            }
        } ?: emptyList()

        val logs = json.optJSONArray("logs")?.let { arr ->
            List(arr.length()) { i ->
                val l = arr.optJSONObject(i) ?: JSONObject()
                LogEntry(seq = l.optInt("seq", 0), line = l.optString("line", ""))
            }
        } ?: emptyList()

        return AppStateSnapshot(
            appVersion = json.optString("app_version", ""),
            platform = json.optString("platform", "android"),
            mobileMode = json.optBoolean("mobile_mode", true),
            busy = json.optBoolean("busy", false),
            progress = ProgressState(
                pct = progObj?.optInt("pct", 0) ?: 0,
                stage = progObj?.optString("stage", "").orEmpty(),
            ),
            bundle = BundleState(
                sourceName = bundleObj?.optString("source_name", "").orEmpty(),
                tag = bundleObj?.optString("tag", "").orEmpty(),
                hasFw = bundleObj?.optBoolean("has_fw", false) ?: false,
                hasSd = bundleObj?.optBoolean("has_sd", false) ?: false,
                fwSummary = bundleObj?.optString("fw_summary", "").orEmpty(),
                activeVariant = bundleObj?.optString("active_variant", "").orEmpty(),
            ),
            epm = EpmState(
                connected = epmObj?.optBoolean("connected", false) ?: false,
                deviceId = epmObj?.optString("device_id", "").orEmpty(),
                serial = epmObj?.optString("serial", "").orEmpty(),
                selectedId = epmObj?.optString("selected_id", "").orEmpty(),
                devices = devices,
                model = epmObj?.optString("model", "").orEmpty(),
                kernel = epmObj?.optString("kernel", "").orEmpty(),
                screen = epmObj?.optString("screen", "").orEmpty(),
                display = epmObj?.optString("display", "").orEmpty(),
                sdMounted = epmObj?.optBoolean("sd_mounted", false) ?: false,
                nandTotal = epmObj?.optLong("nand_total", 0L) ?: 0L,
                nandFree = epmObj?.optLong("nand_free", 0L) ?: 0L,
            ),
            ota = OtaState(
                available = otaObj?.optBoolean("available", false) ?: false,
                bootedSlot = otaObj?.optString("booted_slot", "").orEmpty(),
                activeSlot = otaObj?.optString("active_slot", "").orEmpty(),
                confirmedSlot = otaObj?.optString("confirmed_slot", "").orEmpty(),
                trialPending = otaObj?.optBoolean("trial_pending", false) ?: false,
                slotAValid = otaObj?.optBoolean("slot_a_valid", false) ?: false,
                slotBValid = otaObj?.optBoolean("slot_b_valid", false) ?: false,
                slotATag = otaObj?.optString("slot_a_tag", "").orEmpty(),
                slotBTag = otaObj?.optString("slot_b_tag", "").orEmpty(),
            ),
            rndis = RndisState(
                online = rndisObj?.optBoolean("online", false) ?: false,
                ip = rndisObj?.optString("ip", "").orEmpty(),
                targetIp = rndisObj?.optString("target_ip", "").orEmpty(),
                isWifiIp = rndisObj?.optBoolean("is_wifi_ip", false) ?: false,
            ),
            flash = FlashState(
                hasFw = flashObj?.optBoolean("has_fw", false) ?: false,
                fwSummary = flashObj?.optString("fw_summary", "").orEmpty(),
                fwErr = flashObj?.optString("fw_err", "").orEmpty(),
                uiTheme = flashObj?.optInt("ui_theme", 0) ?: 0,
                themeId = flashObj?.optString("theme_id", "").orEmpty(),
            ),
            apps = AppsState(
                toSd = appsObj?.optBoolean("to_sd", false) ?: false,
                outdatedCount = appsObj?.optInt("outdated_count", 0) ?: 0,
                catalog = catalog,
            ),
            timeSync = TimeSyncState(
                syncedAt = timeObj?.optString("synced_at", "").orEmpty(),
                device = timeObj?.optString("device", "").orEmpty(),
            ),
            update = updObj?.let { parseUpdateSnapshot(it) },
            logs = logs,
        )
    }

    private fun parseUpdateSnapshot(u: JSONObject): UpdateSnapshot {
        val andObj = u.optJSONObject("android_latest")
        val devFwObj = u.optJSONObject("device_firmware")
        val cfgObj = u.optJSONObject("config")
        val variants = u.optJSONArray("firmware_variants")?.let { arr ->
            List(arr.length()) { i ->
                val v = arr.optJSONObject(i) ?: JSONObject()
                RemoteVariantView(
                    id = v.optString("id", ""),
                    label = v.optString("label", ""),
                    desc = v.optString("desc", ""),
                    fwTag = v.optString("fw_tag", ""),
                    epuCached = v.optBoolean("epu_cached", false),
                    sdCached = v.optBoolean("sd_cached", false),
                )
            }
        } ?: emptyList()
        val presets = u.optJSONArray("mirror_presets")?.let { arr ->
            List(arr.length()) { i ->
                val m = arr.optJSONObject(i) ?: JSONObject()
                MirrorPreset(
                    id = m.optString("id", ""),
                    label = m.optString("label", ""),
                    prefix = m.optString("prefix", ""),
                )
            }
        } ?: emptyList()

        return UpdateSnapshot(
            appVersion = u.optString("app_version", ""),
            appCommit = u.optString("app_commit", ""),
            checking = u.optBoolean("checking", false),
            downloading = u.optBoolean("downloading", false),
            downloadTask = u.optString("download_task", ""),
            downloadPct = u.optInt("download_pct", 0),
            downloadSpeedKb = u.optInt("download_speed_kb", 0),
            downloadStage = u.optString("download_stage", ""),
            lastChecked = u.optString("last_checked", ""),
            lastError = u.optString("last_error", ""),
            manifestReady = u.optBoolean("manifest_ready", false),
            publishedAt = u.optString("published_at", ""),
            releaseUrl = u.optString("release_url", ""),
            androidUpdateAvailable = u.optBoolean("android_update_available", false),
            androidLatest = ReleaseArtifactSummary(
                version = andObj?.optString("version", "").orEmpty(),
                versionCode = andObj?.optInt("version_code", 0) ?: 0,
                asset = andObj?.optString("asset", "").orEmpty(),
                url = andObj?.optString("url", "").orEmpty(),
                size = andObj?.optLong("size", 0L) ?: 0L,
                notes = andObj?.optString("notes", "").orEmpty(),
            ),
            androidCached = u.optBoolean("android_cached", false),
            appUpdateAvailable = u.optBoolean("app_update_available", false),
            firmwareLatestVersion = u.optString("firmware_latest_version", ""),
            firmwareNotes = u.optString("firmware_notes", ""),
            firmwareVariants = variants,
            firmwareUpdateAvailable = u.optBoolean("firmware_update_available", false),
            deviceFirmware = DeviceFirmwareStatus(
                connected = devFwObj?.optBoolean("connected", false) ?: false,
                bootedSlot = devFwObj?.optString("booted_slot", "").orEmpty(),
                currentVersion = devFwObj?.optString("current_version", "").orEmpty(),
                latestVersion = devFwObj?.optString("latest_version", "").orEmpty(),
                variant = devFwObj?.optString("variant", "").orEmpty(),
                updateAvailable = devFwObj?.optBoolean("update_available", false) ?: false,
                status = devFwObj?.optString("status", "").orEmpty(),
            ),
            config = UpdaterConfigModel(
                repo = cfgObj?.optString("repo", "").orEmpty(),
                mirrorPrefix = cfgObj?.optString("mirror_prefix", "").orEmpty(),
                autoCheck = cfgObj?.optBoolean("auto_check", true) ?: true,
            ),
            mirrorPresets = presets,
        )
    }

    private fun parseThemeList(json: JSONObject): ThemeListResponse {
        val list = json.optJSONArray("themes")?.let { arr ->
            List(arr.length()) { i ->
                val t = arr.optJSONObject(i) ?: JSONObject()
                ThemePackStatus(
                    id = t.optString("id", ""),
                    index = t.optInt("index", -1),
                    name = t.optString("name", ""),
                    accent = t.optString("accent", "#23ADE5"),
                    isDark = t.optBoolean("is_dark", false),
                    easterEgg = t.optString("easter_egg", ""),
                    author = t.optString("author", ""),
                    version = t.optString("version", ""),
                    description = t.optString("description", ""),
                    isCustom = t.optBoolean("is_custom", false),
                    isBuiltin = t.optBoolean("is_builtin", false),
                    isStoreTheme = t.optBoolean("is_store_theme", false),
                    cached = t.optBoolean("cached", false),
                    ready = t.optBoolean("ready", false),
                    downloadable = t.optBoolean("downloadable", false),
                    fileCount = t.optInt("file_count", 0),
                    totalBytes = t.optLong("total_bytes", 0L),
                    previewUrl = t.optString("preview_url", ""),
                    source = t.optString("source", ""),
                )
            }
        } ?: emptyList()
        return ThemeListResponse(
            ok = json.optBoolean("ok", true),
            packsRoot = json.optString("packs_root", ""),
            packsReady = json.optBoolean("packs_ready", false),
            deviceTheme = json.optInt("device_theme", 0),
            deviceThemeId = json.optString("device_theme_id", ""),
            flashTheme = json.optInt("flash_theme", 0),
            flashThemeId = json.optString("flash_theme_id", ""),
            storeLoaded = json.optBoolean("store_loaded", false),
            storeBranch = json.optString("store_branch", ""),
            themes = list,
        )
    }

    private fun parseOperatorPage(json: JSONObject): CloudOperatorPage {
        val factions = json.optJSONArray("factions")?.toStringList() ?: emptyList()
        val items = json.optJSONArray("items")?.let { arr ->
            List(arr.length()) { i ->
                val o = arr.optJSONObject(i) ?: JSONObject()
                CloudOperatorEntry(
                    id = o.optString("id", ""),
                    name = o.optString("name", ""),
                    codeName = o.optString("code_name", o.optString("code", "")),
                    faction = o.optString("faction", ""),
                    author = o.optString("author", ""),
                    desc = o.optString("desc", ""),
                    version = o.optString("version", ""),
                    resolution = o.optString("resolution", ""),
                    storageHint = o.optString("storage_hint", ""),
                    size = o.optLong("size", 0L),
                    cached = o.optBoolean("cached", false),
                    hasPreview = o.optBoolean("has_preview", false),
                    installedFlash = o.optBoolean("installed_flash", false),
                    installedSd = o.optBoolean("installed_sd", false),
                )
            }
        } ?: emptyList()
        return CloudOperatorPage(
            page = json.optInt("page", 1),
            pageSize = json.optInt("page_size", 24),
            total = json.optInt("total", items.size),
            totalPages = json.optInt("total_pages", 1).coerceAtLeast(1),
            factions = factions,
            items = items,
        )
    }

    private fun JSONArray.toStringList(): List<String> =
        List(length()) { i -> optString(i, "") }.filter { it.isNotEmpty() }
}
