// The app: its screens (MainActivity: the game list, installing a disc, the Wii key) and the
// game's screen (GameActivity, in a process of its own). Kotlin is built in to AGP 9.
plugins {
    id("com.android.application")
}

android {
    namespace = "io.github.flankrat.recomparch"
    compileSdk = 36

    defaultConfig {
        applicationId = "io.github.flankrat.recomparch"
        minSdk = 33
        targetSdk = 36
        versionCode = 12
        versionName = (project.findProperty("recompVersion") as String?) ?: "0.1.11"
        ndk { abiFilters += "arm64-v8a" }
        // the commit it was built from: a rebuild under the same version is an update too (Updater.kt)
        buildConfigField("String", "RECOMP_COMMIT", "\"${(project.findProperty("recompCommit") as String?) ?: ""}\"")
    }

    // Signing: -PrecompKeystore=<file> signs with that key on every machine, so a newer APK
    // installs over the old one and keeps its games and saves (Android installs an update only
    // when it is signed with the same key as the installed app). Releases use the project's own
    // key: its alias in -PrecompKeyAlias, its password in the environment
    // (RECOMP_KEYSTORE_PASSWORD, and RECOMP_KEY_PASSWORD if the key's own differs), never in a
    // file in the repository (tools/package_android.sh reads them from a file next to the
    // keystore). Without an alias: the old test key (debug-style, password "android"), up to
    // 0.1.5. Without a keystore: this machine's debug key.
    val keystore = project.findProperty("recompKeystore") as String?
    val keyAliasName = project.findProperty("recompKeyAlias") as String?
    signingConfigs {
        if (keystore != null) create("release") {
            storeFile = file(keystore)
            if (keyAliasName != null) {
                storePassword = System.getenv("RECOMP_KEYSTORE_PASSWORD")
                    ?: error("RECOMP_KEYSTORE_PASSWORD isn't set (the release key's password)")
                keyAlias = keyAliasName
                keyPassword = System.getenv("RECOMP_KEY_PASSWORD") ?: storePassword
            } else {
                storePassword = "android"
                keyAlias = "androiddebugkey"
                keyPassword = "android"
            }
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("debug")
        }
    }
    buildFeatures { buildConfig = true }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    packaging {
        // the core library compressed in the APK and unpacked when installed (a smaller download)
        jniLibs { useLegacyPackaging = true }
    }
}

dependencies {
    implementation("androidx.core:core-ktx:1.17.0")
    implementation("androidx.appcompat:appcompat:1.8.0")
    implementation("com.google.android.material:material:1.14.0")
    implementation("androidx.preference:preference-ktx:1.2.1")
}
