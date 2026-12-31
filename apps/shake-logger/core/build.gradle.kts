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
    testLogging { events("failed", "skipped"); showStandardStreams = true; exceptionFormat = org.gradle.api.tasks.testing.logging.TestExceptionFormat.FULL }
}
