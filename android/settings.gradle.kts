// SPDX-License-Identifier: GPL-2.0-or-later
// RecompArch for Android: the Kotlin app around the core library (librecomparch.so, built by
// the repo's CMake with the NDK; tools/android_build.sh copies it into app/src/main/jniLibs)
pluginManagement {
    repositories {
        google()
        mavenCentral()
        gradlePluginPortal()
    }
}
dependencyResolutionManagement {
    repositoriesMode.set(RepositoriesMode.FAIL_ON_PROJECT_REPOS)
    repositories {
        google()
        mavenCentral()
    }
}
rootProject.name = "RecompArch"
include(":app")
