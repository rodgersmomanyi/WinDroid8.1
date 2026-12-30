#!/usr/bin/env python3
"""WinDroid8.1 companion inspector for Microsoft FFU images, XAP packages, and APPX/MSIX packages.

Zero external dependencies (Python 3 stdlib only). Works on Windows, Linux, and macOS.
"""

import argparse
import io
import json
import re
import struct
import sys
import xml.etree.ElementTree as ET
import zipfile
from typing import Any, Dict, List, Optional, Tuple

SECURITY_SIG = b"SignedImage "
IMAGE_SIG = b"ImageFlash  "
GPT_SIG = b"EFI PART"
SECTOR_SIZE = 512


def _align_up(val: int, align: int) -> int:
    if align <= 0:
        return val
    return ((val + align - 1) // align) * align


def _extract_tag(xml: str, tag: str) -> str:
    m = re.search(rf"<{re.escape(tag)}>(.*?)</{re.escape(tag)}>", xml, re.S)
    if m:
        return m.group(1).strip()
    m = re.search(rf'{re.escape(tag)}="([^"]*)"', xml)
    if m:
        return m.group(1).strip()
    return ""


def _read_ffu_virtual_slice(fp: io.BufferedReader, block_map: Dict[int, int], payload_off: int, block_size: int, start: int, length: int) -> bytes:
    out = bytearray()
    done = 0
    while done < length:
        cur = start + done
        blk = cur // block_size
        in_blk = cur % block_size
        take = min(length - done, block_size - in_blk)
        if blk in block_map:
            fp.seek(payload_off + block_map[blk] * block_size + in_blk)
            chunk = fp.read(take)
            if len(chunk) < take:
                chunk += b"\x00" * (take - len(chunk))
            out.extend(chunk)
        else:
            out.extend(b"\x00" * take)
        done += take
    return bytes(out)


def inspect_ffu(path: str) -> Dict[str, Any]:
    with open(path, "rb") as fp:
        sec = fp.read(32)
        if len(sec) < 32 or sec[4:16] != SECURITY_SIG:
            raise ValueError("Invalid FFU security signature (expected 'SignedImage ')")
        sec_size = struct.unpack_from("<I", sec, 0)[0]
        chunk_kb, _hash_alg, cat_size, hash_size = struct.unpack_from("<IIII", sec, 16)
        chunk_size = chunk_kb * 1024
        if chunk_size <= 0:
            raise ValueError("FFU chunk size is zero")

        img_off = _align_up(sec_size + cat_size + hash_size, chunk_size)
        fp.seek(img_off)
        img = fp.read(24)
        if len(img) < 24 or img[4:16] != IMAGE_SIG:
            raise ValueError("Invalid FFU image signature (expected 'ImageFlash  ')")
        img_size = struct.unpack_from("<I", img, 0)[0]
        manifest_len, _img_chunk_kb = struct.unpack_from("<II", img, 16)
        manifest_xml = fp.read(manifest_len).decode("utf-8", errors="replace")

        store_off = _align_up(img_off + img_size + manifest_len, chunk_size)
        fp.seek(store_off)
        st = fp.read(248)
        if len(st) < 248:
            raise ValueError("Truncated FFU store header")
        platform_id = st[12:204].split(b"\x00", 1)[0].decode("utf-8", errors="replace").strip()
        block_size, wd_count, wd_len, _vd_count, vd_len = struct.unpack_from("<IIIII", st, 204)
        if block_size <= 0:
            raise ValueError("FFU store block_size is zero")

        wd_off = store_off + 248 + vd_len
        fp.seek(wd_off)
        desc = fp.read(wd_len)

        block_map: Dict[int, int] = {}
        off = 0
        chunk_idx = 0
        for _ in range(wd_count):
            if off + 8 > len(desc):
                break
            loc_count, blk_count = struct.unpack_from("<II", desc, off)
            off += 8
            for _ in range(loc_count):
                if off + 8 > len(desc):
                    break
                method, blk_index = struct.unpack_from("<II", desc, off)
                off += 8
                if method == 0:
                    for b in range(blk_count):
                        block_map[blk_index + b] = chunk_idx + b
            chunk_idx += blk_count

        payload_off = _align_up(wd_off + wd_len, chunk_size)

        # Parse GPT if LBA 1 is present
        partitions: List[Dict[str, Any]] = []
        hdr = _read_ffu_virtual_slice(fp, block_map, payload_off, block_size, SECTOR_SIZE, 92)
        if hdr[:8] == GPT_SIG:
            part_lba = struct.unpack_from("<Q", hdr, 72)[0]
            num_entries, entry_size = struct.unpack_from("<II", hdr, 80)
            raw_parts = _read_ffu_virtual_slice(fp, block_map, payload_off, block_size, part_lba * SECTOR_SIZE, num_entries * entry_size)
            for i in range(num_entries):
                e = raw_parts[i * entry_size : i * entry_size + 128]
                if len(e) < 128 or e[:16] == b"\x00" * 16:
                    continue
                first_lba, last_lba = struct.unpack_from("<QQ", e, 32)
                if first_lba == 0 or last_lba < first_lba:
                    continue
                name = e[56:128].decode("utf-16le", errors="ignore").split("\x00", 1)[0]
                partitions.append({
                    "name": name,
                    "first_lba": first_lba,
                    "last_lba": last_lba,
                    "size_bytes": (last_lba - first_lba + 1) * SECTOR_SIZE,
                })

        return {
            "platform_id": _extract_tag(manifest_xml, "PlatformId") or platform_id,
            "os_version": _extract_tag(manifest_xml, "OSVersion"),
            "build_number": _extract_tag(manifest_xml, "BuildNumber"),
            "block_size": block_size,
            "block_count": len(block_map),
            "payload_offset": payload_off,
            "partitions": partitions,
        }


def inspect_package(path: str) -> Dict[str, Any]:
    with zipfile.ZipFile(path, "r") as zf:
        names = {n.lower(): n for n in zf.namelist()}
        if "wmappmanifest.xml" in names:
            raw = zf.read(names["wmappmanifest.xml"]).decode("utf-8-sig", errors="replace")
            root = ET.fromstring(raw)
            app = root.find("App")
            caps = [c.attrib.get("Name", "") for c in root.findall(".//Capability") if c.attrib.get("Name")]
            return {
                "kind": "xap",
                "runtime": "WP8.1 Silverlight/XNA",
                "title": app.attrib.get("Title", "") if app is not None else "",
                "publisher": app.attrib.get("Author", "") if app is not None else "",
                "version": app.attrib.get("Version", "") if app is not None else "",
                "product_id": app.attrib.get("ProductID", "") if app is not None else "",
                "runtime_type": app.attrib.get("RuntimeType", "") if app is not None else "",
                "capabilities": caps,
            }
        if "appxmanifest.xml" in names:
            raw = zf.read(names["appxmanifest.xml"]).decode("utf-8-sig", errors="replace")
            root = ET.fromstring(raw)
            ns_strip = lambda tag: tag.split("}", 1)[-1]
            identity = next((el for el in root.iter() if ns_strip(el.tag) == "Identity"), None)
            visual = next((el for el in root.iter() if ns_strip(el.tag) == "VisualElements"), None)
            display = next((el for el in root.iter() if ns_strip(el.tag) == "DisplayName"), None)
            caps = [el.attrib.get("Name", "") for el in root.iter() if ns_strip(el.tag) == "Capability" and el.attrib.get("Name")]
            return {
                "kind": "appx",
                "runtime": "WinRT/UWP",
                "title": (visual.attrib.get("DisplayName", "") if visual is not None else "") or (display.text or "" if display is not None else ""),
                "publisher": identity.attrib.get("Publisher", "") if identity is not None else "",
                "version": identity.attrib.get("Version", "") if identity is not None else "",
                "product_id": identity.attrib.get("Name", "") if identity is not None else "",
                "arch": identity.attrib.get("ProcessorArchitecture", "") if identity is not None else "",
                "capabilities": caps,
            }
        raise ValueError("Archive does not contain WMAppManifest.xml or AppxManifest.xml")


def main(argv: Optional[List[str]] = None) -> int:
    parser = argparse.ArgumentParser(description="Inspect WP8.1 FFU, XAP, or APPX/MSIX files")
    parser.add_argument("path", help="Path to .ffu, .xap, .appx, or .msix file")
    parser.add_argument("--json", action="store_true", help="Emit JSON output")
    args = parser.parse_args(argv)

    low = args.path.lower()
    if low.endswith(".ffu"):
        info = inspect_ffu(args.path)
    elif low.endswith((".xap", ".appx", ".msix", ".zip")):
        info = inspect_package(args.path)
    else:
        raise SystemExit(f"Unsupported file extension: {args.path}")

    if args.json:
        print(json.dumps(info, indent=2))
    else:
        for k, v in info.items():
            print(f"{k}: {v}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
