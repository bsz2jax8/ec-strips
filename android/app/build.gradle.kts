import java.security.KeyStore

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
    id("org.jetbrains.kotlin.plugin.compose")
    id("org.jetbrains.kotlin.plugin.serialization")
}


// The key's alias, read from the keystore itself (its only key entry).
fun signingAlias(file: File, pass: String): String {
    val ks = KeyStore.getInstance(KeyStore.getDefaultType())
    file.inputStream().use { input -> ks.load(input, pass.toCharArray()) }
    return ks.aliases().toList().first { alias -> ks.isKeyEntry(alias) }
}

android {
    namespace = "app.ecstrips"
    compileSdk = 35

    defaultConfig {
        applicationId = "app.ecstrips"
        minSdk = 29
        targetSdk = 35
        // Each GitHub build gets a higher number, so Android installs it as an update.
        val run = System.getenv("GITHUB_RUN_NUMBER")?.toIntOrNull() ?: 1
        versionCode = run
        versionName = "0.1.$run"
    }

    // One fixed key for every build: Android only installs a new APK over the old one when both are
    // signed with the same key. The key is not in the repository: GitHub Actions writes it from the
    // secrets STRIPS_KEYSTORE (base64) and STRIPS_KEY_PASSWORD. Without them (a local build) the APK
    // is signed with the debug key and will not install over a release.
    val keystore = file("strips.keystore")
    val keyPass = System.getenv("STRIPS_KEY_PASSWORD")
    val releaseKey = keystore.exists() && !keyPass.isNullOrEmpty()
    if (releaseKey) signingConfigs {
        create("strips") {
            storeFile = keystore
            storePassword = keyPass
            keyAlias = signingAlias(keystore, keyPass!!)
            keyPassword = keyPass
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName(if (releaseKey) "strips" else "debug")
        }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions { jvmTarget = "17" }
    buildFeatures { compose = true }
}

dependencies {
    val composeBom = platform("androidx.compose:compose-bom:2024.12.01")
    implementation(composeBom)
    implementation("androidx.compose.ui:ui")
    implementation("androidx.compose.foundation:foundation")
    implementation("androidx.compose.material3:material3")
    implementation("androidx.activity:activity-compose:1.9.3")
    implementation("androidx.core:core-ktx:1.13.1")
    implementation("androidx.lifecycle:lifecycle-viewmodel-compose:2.8.7")
    implementation("androidx.lifecycle:lifecycle-runtime-compose:2.8.7")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.9.0")
    implementation("org.jetbrains.kotlinx:kotlinx-serialization-json:1.7.3")
    implementation("com.squareup.okhttp3:okhttp:4.12.0")
    testImplementation("junit:junit:4.13.2")
}
