// LanScreen Android TV 客户端 —— 模块声明
// 协议在生产代码中由本模块 proto 包实现（App 依赖 Android 平台类，shared-protocol/kotlin 仅纯 JVM）。
// 为消除跨端漂移，app/src/test 下的 VectorsTest 直接读取 shared-protocol/vectors/*.json 做一致性门禁：
// 控制帧 AAD/seq、媒体 AAD、proof 字节序、反馈 HMAC 都必须与向量逐字节一致。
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

rootProject.name = "lanscreen-tv"
include(":app")
