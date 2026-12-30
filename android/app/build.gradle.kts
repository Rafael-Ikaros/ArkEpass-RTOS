import java.io.File
import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.plugin.compose")
}

// Optional local signing properties file (gitignored: android/keystore.properties).
// See android/keystore.properties.example for format and one-time keytool generation steps.
val localKeystoreProps = Properties().apply {
    val propsFile = rootProject.file("keystore.properties")
    if (propsFile.isFile) {
        propsFile.inputStream().use { load(it) }
    }
}

fun resolveSigningValue(gradleProp: String, envVar: String, vararg localKeys: String): String? {
    (project.findProperty(gradleProp) as String?)?.trim()?.takeIf { it.isNotEmpty() }?.let { return it }
    System.getenv(envVar)?.trim()?.takeIf { it.isNotEmpty() }?.let { return it }
    for (k in localKeys) {
        localKeystoreProps.getProperty(k)?.trim()?.takeIf { it.isNotEmpty() }?.let { return it }
    }
    return null
}

val releaseKeystorePath = resolveSigningValue(
    "androidKeystorePath",
    "ANDROID_KEYSTORE_PATH",
    "storeFile",
    "ANDROID_KEYSTORE_PATH"
)
val releaseKeystorePassword = resolveSigningValue(
    "androidKeystorePassword",
    "ANDROID_KEYSTORE_PASSWORD",
    "storePassword",
    "ANDROID_KEYSTORE_PASSWORD"
)
val releaseKeyAlias = resolveSigningValue(
    "androidKeyAlias",
    "ANDROID_KEY_ALIAS",
    "keyAlias",
    "ANDROID_KEY_ALIAS"
)
val releaseKeyPassword = resolveSigningValue(
    "androidKeyPassword",
    "ANDROID_KEY_PASSWORD",
    "keyPassword",
    "ANDROID_KEY_PASSWORD"
)
val requireReleaseSigning = (
    (project.findProperty("requireReleaseSigning") as String?)?.trim()
        ?: System.getenv("ANDROID_REQUIRE_RELEASE_SIGNING")?.trim()
    ).equals("true", ignoreCase = true)

val abiFilterList = (project.findProperty("appAbiFilters") as String?)
    ?.split(",")
    ?.map { it.trim() }
    ?.filter { it.isNotEmpty() }
    ?.takeIf { it.isNotEmpty() }
    ?: listOf("arm64-v8a")

val releaseKeystoreFile = releaseKeystorePath?.let { rawPath ->
    val direct = File(rawPath)
    when {
        direct.isAbsolute -> direct
        rootProject.file(rawPath).isFile -> rootProject.file(rawPath)
        else -> file(rawPath)
    }
}
val hasReleaseSigning = releaseKeystoreFile != null &&
    releaseKeystoreFile.isFile &&
    releaseKeystorePassword != null &&
    releaseKeyAlias != null &&
    releaseKeyPassword != null

if (hasReleaseSigning) {
    logger.lifecycle("ArkEPass Android release signing enabled (keystore: ${releaseKeystoreFile!!.name})")
} else {
    val missingItems = buildList {
        if (releaseKeystorePath == null) add("ANDROID_KEYSTORE_PATH / storeFile")
        else if (releaseKeystoreFile?.isFile != true) add("keystore file not found at '$releaseKeystorePath'")
        if (releaseKeystorePassword == null) add("ANDROID_KEYSTORE_PASSWORD / storePassword")
        if (releaseKeyAlias == null) add("ANDROID_KEY_ALIAS / keyAlias")
        if (releaseKeyPassword == null) add("ANDROID_KEY_PASSWORD / keyPassword")
    }.joinToString(", ")

    if (requireReleaseSigning) {
        throw GradleException(
            "ArkEPass Android release signing is required (requireReleaseSigning=true) but incomplete: $missingItems. " +
                "Configure ANDROID_KEYSTORE_* environment variables or android/keystore.properties (see android/keystore.properties.example)."
        )
    }
    if (releaseKeystorePath != null) {
        logger.warn(
            "ArkEPass Android release signing config is incomplete ($missingItems); " +
                "falling back to ephemeral debug signing (NOT suitable for formal releases)."
        )
    }
}

android {
    namespace = "com.arkepass.companion"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.arkepass.companion"
        minSdk = 26
        targetSdk = 35
        versionCode = (project.findProperty("appVersionCode") as String?)?.toIntOrNull() ?: 1
        versionName = (project.findProperty("appVersionName") as String?) ?: "1.5.1"

        ndk {
            abiFilters += abiFilterList
        }
    }

    androidResources {
        // Strip unused AppCompat translations; keep Chinese & English only.
        localeFilters += listOf("zh", "zh-rCN", "en")
    }

    signingConfigs {
        if (hasReleaseSigning) {
            create("release") {
                storeFile = releaseKeystoreFile
                storePassword = releaseKeystorePassword
                keyAlias = releaseKeyAlias
                keyPassword = releaseKeyPassword
                enableV1Signing = true
                enableV2Signing = true
                enableV3Signing = true
            }
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(
                getDefaultProguardFile("proguard-android-optimize.txt"),
                "proguard-rules.pro"
            )
            // Use formal release keystore when configured via CI secrets or local env/properties;
            // fall back to debug signing otherwise so local/PR builds remain directly installable.
            signingConfig = if (hasReleaseSigning) {
                signingConfigs.getByName("release")
            } else {
                signingConfigs.getByName("debug")
            }
        }
        debug {
            isMinifyEnabled = false
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    buildFeatures {
        compose = true
    }

    packaging {
        jniLibs {
            // Compress libgojni.so inside the APK to cut Go native payload by ~60-65%.
            useLegacyPackaging = true
        }
        resources {
            excludes += setOf(
                "DebugProbesKt.bin",
                "META-INF/AL2.0",
                "META-INF/LGPL2.1",
                "META-INF/LICENSE*",
                "META-INF/NOTICE*",
                "kotlin-tooling-metadata.json"
            )
        }
    }
}

dependencies {
    implementation(fileTree(mapOf("dir" to "libs", "include" to listOf("*.aar", "*.jar"))))
    implementation("androidx.core:core-ktx:1.15.0")
    implementation("androidx.activity:activity-ktx:1.9.3")

    // Jetpack Compose (native UI — compileSdk 35 compatible BOM)
    val composeBom = platform("androidx.compose:compose-bom:2025.05.00")
    implementation(composeBom)
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.ui:ui-tooling-preview")
    debugImplementation("androidx.compose.ui:ui-tooling")
    implementation("androidx.compose.foundation:foundation")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.compose.material:material-icons-core")
    implementation("androidx.activity:activity-compose:1.9.3")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.7")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.10.2")
}
