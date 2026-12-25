plugins {
    id("com.android.application")
}

val releaseKeystorePath = (project.findProperty("androidKeystorePath") as String?)
    ?.takeIf { it.isNotBlank() }
    ?: System.getenv("ANDROID_KEYSTORE_PATH")?.takeIf { it.isNotBlank() }
val releaseKeystorePassword = (project.findProperty("androidKeystorePassword") as String?)
    ?.takeIf { it.isNotBlank() }
    ?: System.getenv("ANDROID_KEYSTORE_PASSWORD")?.takeIf { it.isNotBlank() }
val releaseKeyAlias = (project.findProperty("androidKeyAlias") as String?)
    ?.takeIf { it.isNotBlank() }
    ?: System.getenv("ANDROID_KEY_ALIAS")?.takeIf { it.isNotBlank() }
val releaseKeyPassword = (project.findProperty("androidKeyPassword") as String?)
    ?.takeIf { it.isNotBlank() }
    ?: System.getenv("ANDROID_KEY_PASSWORD")?.takeIf { it.isNotBlank() }
val abiFilterList = (project.findProperty("appAbiFilters") as String?)
    ?.split(",")
    ?.map { it.trim() }
    ?.filter { it.isNotEmpty() }
    ?.takeIf { it.isNotEmpty() }
    ?: listOf("arm64-v8a")

val releaseKeystoreFile = releaseKeystorePath?.let { file(it) }
val hasReleaseSigning = releaseKeystoreFile != null &&
    releaseKeystoreFile.isFile &&
    releaseKeystorePassword != null &&
    releaseKeyAlias != null &&
    releaseKeyPassword != null

if (hasReleaseSigning) {
    logger.lifecycle("ArkEPass Android release signing enabled (keystore: ${releaseKeystoreFile!!.name})")
} else if (releaseKeystorePath != null) {
    logger.warn(
        "ArkEPass Android release signing config is incomplete or keystore file is missing " +
            "($releaseKeystorePath); falling back to debug signing."
    )
}

android {
    namespace = "com.arkepass.companion"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.arkepass.companion"
        minSdk = 26
        targetSdk = 35
        versionCode = (project.findProperty("appVersionCode") as String?)?.toIntOrNull() ?: 1
        versionName = (project.findProperty("appVersionName") as String?) ?: "1.0.0"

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
    implementation("androidx.appcompat:appcompat:1.7.0")
    implementation("androidx.core:core-ktx:1.15.0")
    implementation("androidx.activity:activity-ktx:1.9.3")
}
