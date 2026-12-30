package tech.rtmhd.windroid81.tools

import java.io.File

/**
 * Pure Kotlin read-only Windows Registry Hive (`regf`) parser.
 * Parses `hbin` blocks, `nk` key nodes, `lf`/`lh`/`li`/`ri` subkey lists, and `vk` value cells.
 */
object RegfParser {
    private const val HBIN_BASE = 4096

    data class RegValue(val name: String, val type: String, val displayValue: String)
    data class RegNode(val name: String, val offset: Int, val subkeys: List<Pair<String, Int>>, val values: List<RegValue>)

    class Hive(private val data: ByteArray, val rootOffset: Int) {
        private fun u16(o: Int): Int = (data[o].toInt() and 0xFF) or ((data[o + 1].toInt() and 0xFF) shl 8)
        private fun u32(o: Int): Int = u16(o) or (u16(o + 2) shl 16)
        private fun cellOff(rel: Int): Int = HBIN_BASE + rel

        fun readKey(relOffset: Int): RegNode? {
            val base = cellOff(relOffset)
            if (base + 80 > data.size) return null
            if (data[base + 4] != 'n'.code.toByte() || data[base + 5] != 'k'.code.toByte()) return null
            val nk = base + 4
            val flags = u16(nk + 2)
            val numSub = u32(nk + 20)
            val subListRel = u32(nk + 28)
            val numVals = u32(nk + 36)
            val valListRel = u32(nk + 40)
            val nameLen = u16(nk + 72)
            val name = if (nk + 76 + nameLen <= data.size) {
                if ((flags and 0x20) != 0) String(data, nk + 76, nameLen, Charsets.ISO_8859_1)
                else String(data, nk + 76, nameLen, Charsets.UTF_16LE)
            } else "(unnamed)"

            val subkeys = mutableListOf<Pair<String, Int>>()
            if (numSub > 0 && subListRel != -1) {
                collectSubkeys(subListRel, subkeys, 0)
            }
            val values = mutableListOf<RegValue>()
            if (numVals > 0 && valListRel != -1) {
                val vl = cellOff(valListRel) + 4
                for (i in 0 until numVals.coerceAtMost(512)) {
                    if (vl + i * 4 + 4 > data.size) break
                    val vkRel = u32(vl + i * 4)
                    readValue(vkRel)?.let { values.add(it) }
                }
            }
            return RegNode(name, relOffset, subkeys.sortedBy { it.first.lowercase() }, values)
        }

        private fun collectSubkeys(rel: Int, out: MutableList<Pair<String, Int>>, depth: Int) {
            if (depth > 4 || rel < 0) return
            val base = cellOff(rel)
            if (base + 8 > data.size) return
            val sig = String(data, base + 4, 2, Charsets.ISO_8859_1)
            val count = u16(base + 6)
            when (sig) {
                "lf", "lh" -> {
                    for (i in 0 until count.coerceAtMost(512)) {
                        val entry = base + 8 + i * 8
                        if (entry + 8 > data.size) break
                        val nkRel = u32(entry)
                        val name = readKeyNameOnly(nkRel) ?: continue
                        out.add(name to nkRel)
                    }
                }
                "li" -> {
                    for (i in 0 until count.coerceAtMost(512)) {
                        val entry = base + 8 + i * 4
                        if (entry + 4 > data.size) break
                        val nkRel = u32(entry)
                        val name = readKeyNameOnly(nkRel) ?: continue
                        out.add(name to nkRel)
                    }
                }
                "ri" -> {
                    for (i in 0 until count.coerceAtMost(256)) {
                        val entry = base + 8 + i * 4
                        if (entry + 4 > data.size) break
                        collectSubkeys(u32(entry), out, depth + 1)
                    }
                }
            }
        }

        private fun readKeyNameOnly(rel: Int): String? {
            val base = cellOff(rel)
            if (base + 80 > data.size || data[base + 4] != 'n'.code.toByte() || data[base + 5] != 'k'.code.toByte()) return null
            val nk = base + 4
            val flags = u16(nk + 2)
            val nameLen = u16(nk + 72)
            if (nk + 76 + nameLen > data.size) return null
            return if ((flags and 0x20) != 0) String(data, nk + 76, nameLen, Charsets.ISO_8859_1)
            else String(data, nk + 76, nameLen, Charsets.UTF_16LE)
        }

        private fun readValue(rel: Int): RegValue? {
            val base = cellOff(rel)
            if (base + 24 > data.size || data[base + 4] != 'v'.code.toByte() || data[base + 5] != 'k'.code.toByte()) return null
            val vk = base + 4
            val nameLen = u16(vk + 2)
            val dataLenRaw = u32(vk + 4)
            val dataOff = u32(vk + 8)
            val typeId = u32(vk + 12)
            val flags = u16(vk + 16)
            val name = if (nameLen == 0) "(Default)" else if (vk + 20 + nameLen <= data.size) {
                if ((flags and 1) != 0) String(data, vk + 20, nameLen, Charsets.ISO_8859_1)
                else String(data, vk + 20, nameLen, Charsets.UTF_16LE)
            } else "(unnamed)"

            val inline = (dataLenRaw and 0x80000000.toInt()) != 0
            val len = (dataLenRaw and 0x7FFFFFFF).coerceAtMost(2048)
            val payload = if (inline) {
                ByteArray(len.coerceAtMost(4)) { i -> data[vk + 8 + i] }
            } else {
                val p = cellOff(dataOff) + 4
                if (p + len <= data.size) data.copyOfRange(p, p + len) else ByteArray(0)
            }
            val (typeName, display) = formatValue(typeId, payload)
            return RegValue(name, typeName, display)
        }

        private fun formatValue(typeId: Int, p: ByteArray): Pair<String, String> = when (typeId) {
            1 -> "REG_SZ" to String(p, Charsets.UTF_16LE).trimEnd('\u0000')
            2 -> "REG_EXPAND_SZ" to String(p, Charsets.UTF_16LE).trimEnd('\u0000')
            3 -> "REG_BINARY" to p.take(32).joinToString(" ") { String.format("%02X", it) } + if (p.size > 32) "…" else ""
            4 -> "REG_DWORD" to if (p.size >= 4) {
                val v = (p[0].toInt() and 0xFF) or ((p[1].toInt() and 0xFF) shl 8) or ((p[2].toInt() and 0xFF) shl 16) or ((p[3].toInt() and 0xFF) shl 24)
                String.format("0x%08X (%d)", v, v)
            } else ""
            7 -> "REG_MULTI_SZ" to String(p, Charsets.UTF_16LE).split('\u0000').filter { it.isNotEmpty() }.joinToString(", ")
            11 -> "REG_QWORD" to if (p.size >= 8) {
                var v = 0L
                for (i in 0..7) v = v or ((p[i].toLong() and 0xFF) shl (i * 8))
                String.format("0x%016X (%d)", v, v)
            } else ""
            else -> "TYPE_$typeId" to "${p.size} bytes"
        }
    }

    fun open(file: File): Result<Hive> = runCatching {
        val data = file.readBytes()
        if (data.size < HBIN_BASE + 64 || String(data, 0, 4, Charsets.ISO_8859_1) != "regf") {
            throw IllegalArgumentException("Not a valid Windows regf registry hive")
        }
        val rootRel = (data[36].toInt() and 0xFF) or
            ((data[37].toInt() and 0xFF) shl 8) or
            ((data[38].toInt() and 0xFF) shl 16) or
            ((data[39].toInt() and 0xFF) shl 24)
        Hive(data, rootRel)
    }
}
