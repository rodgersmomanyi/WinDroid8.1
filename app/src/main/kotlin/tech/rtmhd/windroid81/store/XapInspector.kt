package tech.rtmhd.windroid81.store

import android.graphics.Bitmap
import android.graphics.BitmapFactory
import org.xmlpull.v1.XmlPullParser
import org.xmlpull.v1.XmlPullParserFactory
import java.io.File
import java.io.StringReader
import java.util.zip.ZipFile

/**
 * Pure Kotlin ZIP + XmlPullParser inspector for Windows Phone `.xap` (`WMAppManifest.xml`),
 * `.appx` / `.msix` (`AppxManifest.xml`), and `.appxbundle` / `.msixbundle`.
 */
object XapInspector {
    data class PackageInfo(
        val fileName: String,
        val kind: String,
        val runtime: String,
        val title: String,
        val publisher: String,
        val productId: String,
        val version: String,
        val architecture: String,
        val capabilities: List<String>,
        val icon: Bitmap? = null,
    )

    fun inspect(file: File): Result<PackageInfo> = runCatching {
        ZipFile(file).use { zf ->
            val entries = zf.entries().toList()
            val byLower = entries.associateBy { it.name.lowercase() }

            val xapEntry = byLower["wmappmanifest.xml"]
            if (xapEntry != null) {
                val xml = zf.getInputStream(xapEntry).bufferedReader().use { it.readText() }
                return@use parseXap(file.name, xml, zf, byLower)
            }

            val appxEntry = byLower["appxmanifest.xml"]
            if (appxEntry != null) {
                val xml = zf.getInputStream(appxEntry).bufferedReader().use { it.readText() }
                return@use parseAppx(file.name, xml, zf, byLower)
            }

            val bundleEntry = byLower["appxmetadata/appxbundlemanifest.xml"]
            if (bundleEntry != null) {
                return@use PackageInfo(
                    fileName = file.name,
                    kind = "BUNDLE",
                    runtime = "UWP/AppX Bundle",
                    title = file.nameWithoutExtension,
                    publisher = "See inner packages",
                    productId = file.name,
                    version = "bundle",
                    architecture = "Multi-arch",
                    capabilities = emptyList(),
                )
            }

            throw IllegalArgumentException("Not a valid .xap / .appx / .msix archive (missing manifest)")
        }
    }

    private fun parseXap(fileName: String, xml: String, zf: ZipFile, byLower: Map<String, java.util.zip.ZipEntry>): PackageInfo {
        val factory = XmlPullParserFactory.newInstance().apply { isNamespaceAware = false }
        val p = factory.newPullParser()
        p.setInput(StringReader(xml.removePrefix("\uFEFF")))
        var title = fileName
        var publisher = "Unknown"
        var productId = ""
        var version = "1.0.0.0"
        var runtimeType = "Silverlight"
        val caps = mutableListOf<String>()
        var iconPath = ""

        var ev = p.eventType
        while (ev != XmlPullParser.END_DOCUMENT) {
            if (ev == XmlPullParser.START_TAG) {
                when (p.name) {
                    "App" -> {
                        title = p.getAttributeValue(null, "Title") ?: title
                        publisher = p.getAttributeValue(null, "Author") ?: publisher
                        productId = p.getAttributeValue(null, "ProductID") ?: productId
                        version = p.getAttributeValue(null, "Version") ?: version
                        runtimeType = p.getAttributeValue(null, "RuntimeType") ?: runtimeType
                    }
                    "Capability" -> p.getAttributeValue(null, "Name")?.let { caps.add(it) }
                    "IconPath" -> iconPath = p.nextText().orEmpty().replace('\\', '/').trimStart('/')
                }
            }
            ev = p.next()
        }

        val bmp = if (iconPath.isNotEmpty()) {
            byLower[iconPath.lowercase()]?.let { ze ->
                runCatching { zf.getInputStream(ze).use { BitmapFactory.decodeStream(it) } }.getOrNull()
            }
        } else null

        return PackageInfo(
            fileName = fileName,
            kind = "XAP",
            runtime = "WP8.1 $runtimeType",
            title = title,
            publisher = publisher,
            productId = productId,
            version = version,
            architecture = "ARM32",
            capabilities = caps,
            icon = bmp,
        )
    }

    private fun parseAppx(fileName: String, xml: String, zf: ZipFile, byLower: Map<String, java.util.zip.ZipEntry>): PackageInfo {
        val factory = XmlPullParserFactory.newInstance().apply { isNamespaceAware = true }
        val p = factory.newPullParser()
        p.setInput(StringReader(xml.removePrefix("\uFEFF")))
        var title = fileName
        var publisher = "Unknown"
        var productId = ""
        var version = "1.0.0.0"
        var arch = "neutral"
        val caps = mutableListOf<String>()
        var logoPath = ""

        var ev = p.eventType
        while (ev != XmlPullParser.END_DOCUMENT) {
            if (ev == XmlPullParser.START_TAG) {
                when (p.name) {
                    "Identity" -> {
                        productId = p.getAttributeValue(null, "Name") ?: productId
                        publisher = p.getAttributeValue(null, "Publisher") ?: publisher
                        version = p.getAttributeValue(null, "Version") ?: version
                        arch = p.getAttributeValue(null, "ProcessorArchitecture") ?: arch
                    }
                    "DisplayName" -> p.nextText()?.takeIf { it.isNotBlank() && !it.startsWith("ms-resource:") }?.let { title = it }
                    "Logo" -> if (logoPath.isEmpty()) logoPath = p.nextText().orEmpty().replace('\\', '/')
                    "VisualElements" -> {
                        p.getAttributeValue(null, "DisplayName")?.takeIf { !it.startsWith("ms-resource:") }?.let { title = it }
                    }
                    "Capability", "DeviceCapability" -> p.getAttributeValue(null, "Name")?.let { caps.add(it) }
                }
            }
            ev = p.next()
        }

        val bmp = if (logoPath.isNotEmpty()) {
            byLower[logoPath.lowercase()]?.let { ze ->
                runCatching { zf.getInputStream(ze).use { BitmapFactory.decodeStream(it) } }.getOrNull()
            }
        } else null

        return PackageInfo(
            fileName = fileName,
            kind = "APPX",
            runtime = "WinRT / UWP",
            title = title,
            publisher = publisher,
            productId = productId,
            version = version,
            architecture = arch,
            capabilities = caps,
            icon = bmp,
        )
    }
}
