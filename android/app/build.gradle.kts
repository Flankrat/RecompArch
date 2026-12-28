// SPDX-License-Identifier: GPL-3.0-or-later
// The app: its screens (MainActivity: the game list, installing a disc, the Wii key) and the
// game's screen (GameActivity, in a process of its own). Kotlin is built in to AGP 9.
plugins {
    id("com.android.application")
}

// CREDITS.md, the repository's own, as an asset (CreditsActivity): one text, in the app and beside the
// desktop program
abstract class CreditsAsset : DefaultTask() {
    @get:InputFile @get:PathSensitive(PathSensitivity.NONE) abstract val credits: RegularFileProperty
    @get:OutputDirectory abstract val folder: DirectoryProperty

    @TaskAction fun copy() {
        credits.get().asFile.copyTo(folder.get().asFile.resolve("CREDITS.md"), overwrite = true)
    }
}
val creditsAsset = tasks.register<CreditsAsset>("creditsAsset") { credits.set(rootProject.file("../CREDITS.md")) }
androidComponents.onVariants { it.sources.assets?.addGeneratedSourceDirectory(creditsAsset, CreditsAsset::folder) }

// The app's version: the release's version name (tools/package_android.sh passes it), and a
// version code made from it, so every release's code is higher than the one before and Android
// sees each release as newer: major * 1000000 + minor * 1000 + patch (0.1.30 -> 1030). Anything
// after the numbers ("0.1.30-test") is left out of the code.
val recompVersion = (project.findProperty("recompVersion") as String?) ?: "0.1.33"
val recompVersionCode = recompVersion.removePrefix("v").split('.', '-', '+').take(3)
    .map { part -> part.takeWhile { it.isDigit() }.ifEmpty { "0" }.toInt() }
    .let { (it + listOf(0, 0, 0)).take(3) }
    .let { (major, minor, patch) -> major * 1000000 + minor * 1000 + patch }

android {
    namespace = "io.github.flankrat.recomparch"
    compileSdk = 36

    defaultConfig {
        applicationId = "io.github.flankrat.recomparch"
        minSdk = 33
        targetSdk = 36
        versionCode = recompVersionCode
        versionName = recompVersion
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
    // keystore). Without an alias: a keystore with a debug key's usual alias and password. Without a
    // keystore: this machine's debug key. Every release from 0.1.0 on has the same certificate, however
    // it was signed, so a new APK installs over any of them.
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
    implementation("androidx.recyclerview:recyclerview:1.4.0")
    // unit tests on the PC (gradlew :app:testDebugUnitTest); not in the app
    testImplementation("junit:junit:4.13.2")
}
