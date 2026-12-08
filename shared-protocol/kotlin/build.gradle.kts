// 共享协议库 Kotlin 模块（纯 JVM，可被 Android TV app 以 :protocol 引用）
plugins {
    kotlin("jvm") version "2.0.21"
}

group = "com.lanscreen"
version = "1.1.0"

repositories {
    mavenCentral()
}

dependencies {
    testImplementation(kotlin("test"))
    testImplementation("org.junit.jupiter:junit-jupiter:5.10.2")
    testRuntimeOnly("org.junit.platform:junit-platform-launcher")
}

kotlin {
    compilerOptions {
        // Android minSdk 28 + D8 支持 Java 17 字节码；不在模块里用 Android API。
        jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17)
    }
}

java {
    sourceCompatibility = JavaVersion.VERSION_17
    targetCompatibility = JavaVersion.VERSION_17
}

// 中文检出路径下，Gradle test worker 的类路径可能被系统代码页破坏（ClassNotFoundException）。
// 允许把构建输出与向量目录指到 ASCII 路径：
//   gradle test -Plsc.buildDir=D:/build/lanscreen -Plsc.vectorsDir=D:/vectors
providers.gradleProperty("lsc.buildDir").orNull?.let { layout.buildDirectory.set(file(it)) }

val vectorsDir: String = providers.gradleProperty("lsc.vectorsDir").orNull
    ?: file("../vectors").absolutePath

tasks.test {
    useJUnitPlatform()
    // 与 C++ 侧共用同一份 vectors/*.json
    systemProperty("lsc.vectors.dir", vectorsDir)
    testLogging {
        events("failed", "skipped")
        exceptionFormat = org.gradle.api.tasks.testing.logging.TestExceptionFormat.FULL
    }
}
