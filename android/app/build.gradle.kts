import java.util.Properties

plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// Signing material stays off the repo. Drop a keystore.properties next to this
// module with storeFile / storePassword / keyAlias / keyPassword and the release
// build picks it up; without it, release builds are left unsigned.
val keystoreProps = Properties().apply {
    val f = rootProject.file("keystore.properties")
    if (f.exists()) f.inputStream().use { load(it) }
}

android {
    namespace = "net.openwire"
    compileSdk = 35

    defaultConfig {
        applicationId = "net.openwire"
        minSdk = 26
        targetSdk = 35
        versionCode = 17
        versionName = "2.0"
    }

    signingConfigs {
        create("release") {
            storeFile = file(keystoreProps.getProperty("storeFile") ?: "../openwire-release.jks")
            storePassword = keystoreProps.getProperty("storePassword") ?: ""
            keyAlias = keystoreProps.getProperty("keyAlias") ?: "openwire"
            keyPassword = keystoreProps.getProperty("keyPassword") ?: ""
        }
    }

    buildTypes {
        release {
            isMinifyEnabled = false
            signingConfig = signingConfigs.getByName("release")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }

    kotlinOptions {
        jvmTarget = "17"
    }
}

// Zero dependencies on purpose: framework AudioTrack, MediaCodec, MulticastSocket.
// No ads SDK, no analytics, no coroutines. APK lands under 200 KB.
dependencies {
}
