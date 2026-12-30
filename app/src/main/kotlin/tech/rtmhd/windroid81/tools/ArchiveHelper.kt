package tech.rtmhd.windroid81.tools

import java.io.BufferedInputStream
import java.io.BufferedOutputStream
import java.io.File
import java.io.FileInputStream
import java.io.FileOutputStream
import java.util.zip.GZIPInputStream
import java.util.zip.ZipEntry
import java.util.zip.ZipFile
import java.util.zip.ZipOutputStream

/**
 * Clean-room pure Kotlin archive utility for ZIP / XAP / APPX / MSIX / GZIP
 * with Zip-Slip path traversal protection.
 */
object ArchiveHelper {

    fun isArchive(file: File): Boolean =
        file.extension.lowercase() in setOf("zip", "xap", "appx", "msix", "gz")

    fun extract(archive: File, destDir: File, onProgress: (Int, String) -> Unit = { _, _ -> }): Result<Int> = runCatching {
        destDir.mkdirs()
        val destCanonical = destDir.canonicalPath.trimEnd('/') + "/"
        if (archive.extension.equals("gz", ignoreCase = true)) {
            val outName = archive.nameWithoutExtension.ifBlank { "output.bin" }
            val dst = File(destDir, outName)
            GZIPInputStream(BufferedInputStream(FileInputStream(archive))).use { gis ->
                BufferedOutputStream(FileOutputStream(dst)).use { bos -> gis.copyTo(bos) }
            }
            onProgress(1, outName)
            return@runCatching 1
        }
        var count = 0
        ZipFile(archive).use { zf ->
            val entries = zf.entries()
            while (entries.hasMoreElements()) {
                val entry = entries.nextElement()
                val safeRel = entry.name.replace('\\', '/').trimStart('/')
                if (safeRel.isEmpty()) continue
                val dst = File(destDir, safeRel)
                val canonical = dst.canonicalPath
                if (canonical != destDir.canonicalPath && !canonical.startsWith(destCanonical)) {
                    throw SecurityException("Blocked Zip-Slip entry: ${entry.name}")
                }
                if (entry.isDirectory) {
                    dst.mkdirs()
                } else {
                    dst.parentFile?.mkdirs()
                    zf.getInputStream(entry).use { input ->
                        BufferedOutputStream(FileOutputStream(dst)).use { out -> input.copyTo(out) }
                    }
                    count++
                    onProgress(count, safeRel)
                }
            }
        }
        count
    }

    fun compress(source: File, outZip: File): Result<Int> = runCatching {
        var count = 0
        outZip.parentFile?.mkdirs()
        ZipOutputStream(BufferedOutputStream(FileOutputStream(outZip))).use { zos ->
            val base = if (source.isDirectory) source else source.parentFile ?: source
            val basePath = base.canonicalPath.trimEnd('/') + "/"
            source.walkTopDown().forEach { f ->
                if (f.isFile && f.canonicalPath != outZip.canonicalPath) {
                    val rel = f.canonicalPath.removePrefix(basePath).replace('\\', '/')
                    zos.putNextEntry(ZipEntry(rel))
                    BufferedInputStream(FileInputStream(f)).use { it.copyTo(zos) }
                    zos.closeEntry()
                    count++
                }
            }
        }
        count
    }
}
