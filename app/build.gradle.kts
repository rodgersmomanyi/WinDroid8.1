import java.security.MessageDigest
import javax.inject.Inject
import org.gradle.process.ExecOperations

plugins {
    id("com.android.application") version "9.5.3"
}

val top: File = rootDir.parentFile
providers.gradleProperty("w10m.build").orNull?.let { layout.buildDirectory = top.resolve(it) }

val appVersion = providers.gradleProperty("w10m.versionName").getOrElse("0.1.0-wp81")
// A release has a higher one than its betas, or the app would not offer it to those who have a beta.
val appVersionCode = providers.gradleProperty("w10m.versionCode").map(String::toInt).getOrElse(1)
// GitHub Release hosting the matching image and app self-updates for this APK.
val imageRepo = providers.gradleProperty("w10m.imageRepo").getOrElse("WindySha/WinDroid")
val updateRepo = providers.gradleProperty("w10m.updateRepo").getOrElse("rodgersmomanyi/WinDroid8.1")
val imageTag = providers.gradleProperty("w10m.imageTag").getOrElse("v0.7.10")
val imageAsset = providers.gradleProperty("w10m.imageAsset").getOrElse("windows.w10p")

val compileSdkVer = providers.gradleProperty("w10m.compileSdk").map(String::toInt).getOrElse(36)
val buildToolsVer = providers.gradleProperty("w10m.buildTools").getOrElse("36.0.0")
val ndkVer = providers.gradleProperty("w10m.ndk").getOrElse("28.2.13676358")
val customJdk = providers.gradleProperty("w10m.jdk").orNull

android {
    namespace = "run.w10m.app"
    compileSdk = compileSdkVer
    buildToolsVersion = buildToolsVer
    ndkVersion = ndkVer // the compiler and linker of the crates, and to strip the executables

    defaultConfig {
        applicationId = "tech.rtmhd.windroid81"
        minSdk = 31
        // Not 28, which would allow execve() and execmod for files of the app: see docs/research/05-app-packaging.md.
        targetSdk = minOf(36, compileSdkVer)
        versionCode = appVersionCode
        versionName = appVersion
        buildConfigField("String", "IMAGE_REPO", "\"$imageRepo\"")
        buildConfigField("String", "UPDATE_REPO", "\"$updateRepo\"")
        buildConfigField("String", "IMAGE_TAG", "\"$imageTag\"")
        buildConfigField("String", "IMAGE_ASSET", "\"$imageAsset\"")
        ndk { abiFilters += "arm64-v8a" }
        // Beside the installation that somebody else is testing.
        providers.gradleProperty("w10m.suffix").orNull?.let { applicationIdSuffix = it }
    }
    compileOptions {
        sourceCompatibility = JavaVersion.VERSION_21
        targetCompatibility = JavaVersion.VERSION_21
    }
    buildFeatures { buildConfig = true }
    buildTypes {
        release {
            isMinifyEnabled = true
            isShrinkResources = true
            proguardFiles(getDefaultProguardFile("proguard-android-optimize.txt"))
            // For one's own phone. Releases are signed again with the project's key: scripts/sign_apk.sh.
            signingConfig = signingConfigs["debug"]
        }
    }
    // The unpacker reads the pack inside of the APK, which works only when it is stored as it is.
    androidResources { noCompress += listOf("w10p", "wp81p", "ffu") }
    // Executables run from nativeLibraryDir, so they must be there as files.
    packaging { jniLibs { useLegacyPackaging = true } }
    lint { checkReleaseBuilds = false }
}

kotlin {
    if (customJdk == null) {
        jvmToolchain(21)
    } else {
        compilerOptions {
            jvmTarget.set(org.jetbrains.kotlin.gradle.dsl.JvmTarget.JVM_21)
        }
    }
}

/** A crate for the phone, built with cargo; cargo knows itself when there is nothing to do. */
abstract class Cargo @Inject constructor(private val exec: ExecOperations) : DefaultTask() {
    @get:Internal abstract val crate: DirectoryProperty
    @get:Internal abstract val ndk: DirectoryProperty
    @get:Input @get:Optional abstract val locked: Property<Boolean>

    @TaskAction
    fun run() {
        val isWin = System.getProperty("os.name").lowercase().contains("win")
        val cargoName = if (isWin) "cargo.exe" else "cargo"
        // rustup puts cargo into the user's directory; whether that is on the PATH depends on who starts Gradle.
        val places = System.getenv("PATH").orEmpty().split(File.pathSeparator) + (System.getProperty("user.home") + "/.cargo/bin")
        val cargo = places.map { File(it, cargoName) }.firstOrNull { it.isFile && it.canExecute() }
            ?: throw GradleException("no cargo: install Rust (https://rustup.rs) and `rustup target add aarch64-linux-android`")
        // The only directory there is the one for this computer: darwin-x86_64, linux-x86_64, windows-x86_64.
        val tools = ndk.get().dir("toolchains/llvm/prebuilt").asFile.listFiles().orEmpty().map { it.resolve("bin") }.firstOrNull { it.isDirectory }
            ?: throw GradleException("no compiler in the NDK ${ndk.get()}")
        val clang = tools.resolve(if (isWin) "aarch64-linux-android31-clang.cmd" else "aarch64-linux-android31-clang").path
        val clangxx = tools.resolve(if (isWin) "aarch64-linux-android31-clang++.cmd" else "aarch64-linux-android31-clang++").path
        val ar = tools.resolve(if (isWin) "llvm-ar.exe" else "llvm-ar").path
        exec.exec {
            workingDir = crate.get().asFile
            val args = mutableListOf(cargo.path, "build", "--release")
            if (locked.getOrElse(true)) args += "--locked"
            args += listOf("--target", "aarch64-linux-android")
            commandLine(args)
            // Before what ~/.cargo/config.toml says, so that every computer builds the same. 31 is minSdk.
            environment("CARGO_TARGET_AARCH64_LINUX_ANDROID_LINKER", clang)
            environment("CC_aarch64_linux_android", clang)
            environment("CXX_aarch64_linux_android", clangxx)
            environment("AR_aarch64_linux_android", ar)
            // Messages name source files: not with the folders, and so the user name, of whoever builds.
            val cargoHome = System.getenv("CARGO_HOME") ?: (System.getProperty("user.home") + "/.cargo")
            val folders = listOf(cargoHome to "/cargo", workingDir.parentFile.parent to "/WinDroid")
            environment("CARGO_ENCODED_RUSTFLAGS", folders.joinToString("\u001f") { (from, to) -> "--remap-path-prefix=$from=$to" })
            if (isWin) {
                environment("CC_SHELL_ESCAPED_FLAGS", "1")
                environment("CFLAGS_aarch64_linux_android", folders.joinToString(" ") { (from, to) -> "-ffile-prefix-map=\"${from.replace('\\', '/')}=$to\"" })
            } else {
                environment("CFLAGS_aarch64_linux_android", folders.joinToString(" ") { (from, to) -> "-ffile-prefix-map=$from=$to" })
            }
        }
    }
}

/** Executables under the names that Android extracts, lib*.so, and libraries that have them already. */
abstract class Executables : DefaultTask() {
    @get:InputFiles abstract val files: ConfigurableFileCollection
    @get:OutputDirectory abstract val out: DirectoryProperty

    @TaskAction
    fun run() {
        val dir = out.get().dir("arm64-v8a").asFile
        dir.deleteRecursively()
        dir.mkdirs()
        for (f in files.files.filter { it.isFile }) f.copyTo(File(dir, if (f.extension == "so") f.name else "lib${f.name.replace("-", "")}.so"))
        require(File(dir, "libpocketnt.so").isFile) { "no kernel: set w10m.kernel to the directory with pocketnt" }
    }
}

/** The packed Windows files as an asset (optional), plus small Windows overlay files synced on boot. */
abstract class Image : DefaultTask() {
    @get:InputFile @get:Optional @get:PathSensitive(PathSensitivity.NONE) abstract val pack: RegularFileProperty
    /** Tracked small Windows drivers, built-in apps, and patch DLLs under app/overlay/. */
    @get:InputFiles @get:PathSensitive(PathSensitivity.RELATIVE) abstract val overlay: ConfigurableFileCollection
    @get:Internal abstract val overlayFrom: DirectoryProperty
    /** Optional extra Windows files passed via -Pw10m.add=<dir>. */
    @get:InputFiles @get:PathSensitive(PathSensitivity.RELATIVE) abstract val more: ConfigurableFileCollection
    @get:Internal abstract val moreFrom: DirectoryProperty
    @get:OutputDirectory abstract val out: DirectoryProperty
    /**
     * Updating an APK in place leaves a hole as large as the old pack, and with what was in it: with these gone it is
     * written anew.
     */
    @get:Internal abstract val apks: ListProperty<File>

    private fun sha256Hex(file: File): String {
        val md = MessageDigest.getInstance("SHA-256")
        file.inputStream().use { input ->
            val buf = ByteArray(65536)
            while (true) {
                val n = input.read(buf)
                if (n < 0) break
                md.update(buf, 0, n)
            }
        }
        return md.digest().joinToString("") { "%02x".format(it) }
    }

    @TaskAction
    fun run() {
        apks.get().forEach { it.deleteRecursively() }
        val to = out.get().file("windows.w10p").asFile
        to.delete()
        pack.orNull?.asFile?.copyTo(to)

        // Clean legacy asset paths from earlier builds.
        out.get().dir("add").asFile.deleteRecursively()
        out.get().file("pntcamera32").asFile.delete()

        val overlayOut = out.get().dir("overlay").asFile
        overlayOut.deleteRecursively()
        overlayOut.mkdirs()

        val staged = sortedMapOf<String, File>()
        overlayFrom.orNull?.asFile?.let { from ->
            overlay.files.filter { it.isFile }.forEach { f ->
                val rel = f.relativeTo(from).invariantSeparatorsPath
                val dst = File(overlayOut, rel)
                dst.parentFile?.mkdirs()
                f.copyTo(dst, overwrite = true)
                staged[rel] = dst
            }
        }
        moreFrom.orNull?.asFile?.let { from ->
            more.files.filter { it.isFile }.forEach { f ->
                val rel = f.relativeTo(from).invariantSeparatorsPath
                val dst = File(overlayOut, rel)
                dst.parentFile?.mkdirs()
                f.copyTo(dst, overwrite = true)
                staged[rel] = dst
            }
        }

        val manifest = buildString {
            for ((rel, file) in staged) {
                append(rel).append('\t').append(sha256Hex(file)).append('\t').append(file.length()).append('\n')
            }
        }
        val manifestFile = out.get().file("overlay-manifest.tsv").asFile
        manifestFile.writeText(manifest, Charsets.UTF_8)
        out.get().file("overlay-manifest.sha256").asFile.writeText(sha256Hex(manifestFile), Charsets.UTF_8)
    }
}

/** Says at every build, even a quiet one, that the APK is one without Windows. */
abstract class Without : DefaultTask() {
    @get:Internal abstract val why: Property<String>

    @TaskAction
    fun run() = logger.quiet("The APK is built without Windows' files: ${why.get()}. The app asks its user for a pack.")
}

// The NDK above. If the SDK does not have it, the one that the environment names; without that Gradle fetches it, or says what to do.
val compiler = androidComponents.sdkComponents.run {
    val named = providers.environmentVariable("ANDROID_NDK_HOME")
    val version = android.ndkVersion
    sdkDirectory.flatMap { if (named.isPresent && !it.dir("ndk/$version").asFile.isDirectory) layout.dir(named.map(::File)) else ndkDirectory }
}
val unpacker = tasks.register<Cargo>("unpacker") {
    crate = top.resolve("crates/w10m-pack")
    ndk = compiler
}
val screen = tasks.register<Cargo>("screen") {
    crate = top.resolve("crates/w10m-screen")
    ndk = compiler
}
val camera = tasks.register<Cargo>("camera") {
    crate = top.resolve("crates/w10m-camera")
    ndk = compiler
}
val sound = tasks.register<Cargo>("sound") {
    crate = top.resolve("crates/w10m-sound")
    ndk = compiler
}
val ffuUnpacker = tasks.register<Cargo>("ffuUnpacker") {
    crate = top.resolve("crates/wp81-ffu")
    ndk = compiler
    locked = false
}
val executables = tasks.register<Executables>("executables") {
    dependsOn(unpacker, screen, camera, sound, ffuUnpacker)
    val kernel = top.resolve(providers.gradleProperty("w10m.kernel").get())
    files.from(top.resolve("crates/w10m-pack/target/aarch64-linux-android/release/w10m-pack"))
    files.from(top.resolve("crates/wp81-ffu/target/aarch64-linux-android/release/wp81-ffu"))
    files.from(top.resolve("crates/w10m-screen/target/aarch64-linux-android/release/libw10mscreen.so"))
    files.from(top.resolve("crates/w10m-camera/target/aarch64-linux-android/release/libw10mcamera.so"))
    files.from(top.resolve("crates/w10m-sound/target/aarch64-linux-android/release/libw10msound.so"))
    files.from(listOf("pocketnt", "pntgpu").map { kernel.resolve(it) })
}
val packName = providers.gradleProperty("w10m.pack").getOrElse("")
val packFile = top.resolve(packName).takeIf { packName.isNotEmpty() && it.isFile }
val without = tasks.register<Without>("without") {
    why = if (packName.isEmpty()) "w10m.pack is empty" else "there is no ${top.resolve(packName)} (w10m.pack)"
}
val image = tasks.register<Image>("image") {
    if (packFile != null) pack = packFile else dependsOn(without)
    // Tracked small Windows drivers, built-in apps, and patch DLLs bundled directly into every APK.
    val overlayDir = rootDir.resolve("overlay")
    if (overlayDir.isDirectory) {
        overlayFrom = overlayDir
        overlay.from(fileTree(overlayDir) { exclude("**/.DS_Store") })
    }
    // Optional extra local overlay directory passed via -Pw10m.add=<dir>.
    providers.gradleProperty("w10m.add").orNull?.takeIf { it.isNotEmpty() }?.let {
        val from = top.resolve(it)
        require(from.isDirectory) { "there is no directory $from (w10m.add)" }
        moreFrom = from
        more.from(fileTree(from) { exclude("**/.DS_Store") })
    }
    apks = listOf("outputs/apk", "intermediates/incremental/packageDebug", "intermediates/incremental/packageRelease").map { layout.buildDirectory.get().file(it).asFile }
}

androidComponents {
    onVariants {
        it.sources.jniLibs?.addGeneratedSourceDirectory(executables, Executables::out)
        it.sources.assets?.addGeneratedSourceDirectory(image, Image::out)
    }
}
