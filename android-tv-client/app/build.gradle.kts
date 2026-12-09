// LanScreen Android TV 客户端 —— app 模块
// compileSdk 35 / minSdk 28 / targetSdk 35，与架构文档保持一致
plugins {
    id("com.android.application")
    id("org.jetbrains.kotlin.android")
}

// 非 ASCII 检出路径的绕行：允许把构建输出指到 ASCII 目录，避免 test worker 类路径被系统代码页破坏
providers.gradleProperty("lsc.buildDir").orNull?.let { layout.buildDirectory.set(file(it)) }

android {
    namespace = "com.lanscreen.tv"
    compileSdk = 35

    defaultConfig {
        applicationId = "com.lanscreen.tv"
        minSdk = 28
        targetSdk = 35
        versionCode = 15
        versionName = "1.0.14"
    }

    buildTypes {
        release {
            // v1 用调试签名，正式发布再换正式 keystore
            isMinifyEnabled = false
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"), "proguard-rules.pro")
        }
    }

    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_17
        targetCompatibility = JavaVersion.VERSION_17
    }
    kotlinOptions {
        jvmTarget = "17"
    }
    // Leanback + 传统 View 体系，不开 Compose
    buildFeatures {
        viewBinding = false
    }

    testOptions {
        unitTests {
            // StreamReceiver 缺片路径的 lsc.rx 日志（android.util.Log）在 JVM 单测中返回默认值而非抛异常
            isReturnDefaultValues = true
        }
        unitTests.all { test ->
            // Windows + 非 ASCII 项目路径：测试 worker 的 argfile 编码必须与写入端一致
            test.systemProperty("file.encoding", "UTF-8")
            test.jvmArgs("-Dfile.encoding=UTF-8", "-Dsun.jnu.encoding=UTF-8")
            // 协议一致性门禁：直接读取 shared-protocol/vectors/*.json
            val vectors = providers.gradleProperty("lsc.vectorsDir").orNull?.let { file(it) }
                ?: rootProject.file("../shared-protocol/vectors")
            if (vectors.exists()) {
                test.systemProperty("lsc.vectors.dir", vectors.absolutePath)
            }
        }
    }
}

dependencies {
    // Leanback TV 框架（D-pad 焦点模型）
    implementation("androidx.leanback:leanback:1.0.0")
    // Material 3 + RecyclerView（G16 必需依赖；RecyclerView + ListAdapter + DiffUtil 替换 ListView）
    implementation("com.google.android.material:material:1.12.0")
    implementation("androidx.recyclerview:recyclerview:1.3.2")
    // 基础 UI
    implementation("androidx.core:core-ktx:1.12.0")
    implementation("androidx.appcompat:appcompat:1.6.1")
    implementation("androidx.constraintlayout:constraintlayout:2.1.4")
    // 协程与生命周期（控制通道/会话状态机用 StateFlow）
    implementation("androidx.lifecycle:lifecycle-runtime-ktx:2.6.2")
    implementation("androidx.lifecycle:lifecycle-viewmodel-ktx:2.6.2")
    implementation("org.jetbrains.kotlinx:kotlinx-coroutines-android:1.7.3")

    // 单元测试：协议编解码 / 密码学 / 重放窗口用 JVM 测试
    testImplementation("junit:junit:4.13.2")
    testImplementation("org.jetbrains.kotlinx:kotlinx-coroutines-test:1.7.3")
}





