plugins { kotlin("jvm"); kotlin("plugin.serialization") }

kotlin { jvmToolchain(21); compilerOptions { jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_17) } }
java { sourceCompatibility = JavaVersion.VERSION_17; targetCompatibility = JavaVersion.VERSION_17 }

dependencies {
    api("org.jetbrains.kotlinx:kotlinx-serialization-json:1.9.0")
    testImplementation(kotlin("test"))
}
tasks.test {
    useJUnitPlatform()
    maxHeapSize = "2g"
    // The owner's own recordings stay out of git: SHAKE_REC=<folder> runs the acceptance values on them.
    environment("SHAKE_REC", System.getenv("SHAKE_REC") ?: "")
    environment("SHAKE_OUT", System.getenv("SHAKE_OUT") ?: "")
    environment("SHAKE_BOX", System.getenv("SHAKE_BOX") ?: "")
    testLogging { events("failed", "skipped"); showStandardStreams = true; exceptionFormat = org.gradle.api.tasks.testing.logging.TestExceptionFormat.FULL }
}
tasks.register<JavaExec>("replay") {
    description = "What the app shows for a recording: -Pfile=a.bin,b.bin"
    classpath = sourceSets["main"].runtimeClasspath
    mainClass.set("shake.core.Replay")
    args((project.findProperty("file") as String? ?: "").split(',').filter { it.isNotEmpty() })
}
