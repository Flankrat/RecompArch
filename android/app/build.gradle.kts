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
        versionCode = 4
        versionName = (project.findProperty("recompVersion") as String?) ?: "0.1.3"
        ndk { abiFilters += "arm64-v8a" }
        // the commit it was built from: a rebuild under the same version is an update too (Updater.kt)
        buildConfigField("String", "RECOMP_COMMIT", "\"${(project.findProperty("recompCommit") as String?) ?: ""}\"")
    }

    // Test builds are signed with a debug-style key (installable by hand, not on a store). Pass
    // -PrecompKeystore=<file> to sign with the same key on every machine, so a newer APK installs
    // over the old one and keeps its games and saves; without it, this machine's debug key.
    val keystore = project.findProperty("recompKeystore") as String?
    signingConfigs {
        if (keystore != null) create("test") {
            storeFile = file(keystore)
            storePassword = "android"
            keyAlias = "androiddebugkey"
            keyPassword = "android"
        }
    }
    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("test") ?: signingConfigs.getByName("debug")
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
