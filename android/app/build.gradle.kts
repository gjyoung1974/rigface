plugins {
    alias(libs.plugins.android.application)
    alias(libs.plugins.kotlin.compose)
}

// The version of a release (0.0.9, from packaging/build-apk.sh), and a key to
// sign it with: Android only updates an app from an APK signed with the same
// key. Without a key the release is signed with this machine's debug key.
val releaseVersion = providers.environmentVariable("VERSION").orNull
val releaseNumbers = releaseVersion?.let { Regex("""^(\d+)\.(\d+)\.(\d+)""").find(it) }
    ?.groupValues?.drop(1)?.map { it.toInt() }
val keystore = providers.environmentVariable("ANDROID_KEYSTORE").orNull?.takeIf { it.isNotEmpty() }

android {
    namespace = "io.github.rigface"
    compileSdk {
        version = release(37)
    }

    defaultConfig {
        applicationId = "io.github.rigface"
        // 28: AAudio's unprocessed input, for the QMX's I/Q
        minSdk = 28
        targetSdk = 37
        // 1.2.3 -> 1002003, so a later release installs over an earlier one
        versionCode = releaseNumbers?.let { (a, b, c) -> a * 1_000_000 + b * 1_000 + c } ?: 1
        versionName = releaseVersion ?: "0.1"

        ndk {
            abiFilters += listOf("arm64-v8a", "x86_64")
        }
        externalNativeBuild {
            cmake {
                arguments += "-DANDROID_STL=c++_static"
            }
        }
    }

    // the operating logic, shared with the desktop and the iPad (../src)
    externalNativeBuild {
        cmake {
            path = file("src/main/cpp/CMakeLists.txt")
        }
    }

    signingConfigs {
        if (keystore != null) {
            create("release") {
                storeFile = file(keystore)
                storePassword = providers.environmentVariable("ANDROID_KEYSTORE_PASSWORD").orNull
                keyAlias = providers.environmentVariable("ANDROID_KEY_ALIAS").orNull
                keyPassword = providers.environmentVariable("ANDROID_KEY_PASSWORD").orNull
            }
        }
    }

    buildTypes {
        release {
            // not shrunk: R8 would need keep rules for what the native code calls
            isMinifyEnabled = false
            signingConfig = signingConfigs.findByName("release") ?: signingConfigs.getByName("debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    buildFeatures {
        compose = true
    }
}

dependencies {
    implementation(libs.androidx.activity.compose)
    implementation(platform(libs.androidx.compose.bom))
    implementation(libs.androidx.compose.foundation)
    implementation(libs.androidx.compose.material3)
    implementation(libs.androidx.compose.ui)
}
