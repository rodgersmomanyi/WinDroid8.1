#!/usr/bin/env python3
"""Unit tests for WinDroid8.1 FFU / XAP / APPX inspection tools."""

import os
import struct
import sys
import tempfile
import unittest
import zipfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import ffu_inspect  # noqa: E402


def make_synthetic_ffu() -> bytes:
    block = 131072
    vdisk = bytearray(block)
    # GPT header at LBA 1
    vdisk[512:520] = b"EFI PART"
    struct.pack_into("<Q", vdisk, 512 + 72, 2)
    struct.pack_into("<II", vdisk, 512 + 80, 2, 128)
    # Partition 0: MainOS
    vdisk[1024] = 0xAA
    struct.pack_into("<QQ", vdisk, 1024 + 32, 256, 511)
    name = "MainOS".encode("utf-16le")
    vdisk[1024 + 56 : 1024 + 56 + len(name)] = name

    ffu = bytearray(block * 4)
    # Block 0: Security header
    struct.pack_into("<I", ffu, 0, 32)
    ffu[4:16] = b"SignedImage "
    struct.pack_into("<IIII", ffu, 16, 128, 0, 0, 0)
    # Block 1: Image header + manifest
    manifest = b"<Image><PlatformId>Nokia.MSM8960.P6136</PlatformId><OSVersion>8.10.14219</OSVersion><BuildNumber>14219</BuildNumber></Image>"
    struct.pack_into("<I", ffu, block, 24)
    ffu[block + 4 : block + 16] = b"ImageFlash  "
    struct.pack_into("<II", ffu, block + 16, len(manifest), 128)
    ffu[block + 24 : block + 24 + len(manifest)] = manifest
    # Block 2: Store header + 1 write descriptor
    soff = block * 2
    plat = b"Nokia.MSM8960.P6136"
    ffu[soff + 12 : soff + 12 + len(plat)] = plat
    struct.pack_into("<IIIII", ffu, soff + 204, block, 1, 16, 0, 0)
    struct.pack_into("<IIII", ffu, soff + 248, 1, 1, 0, 0)
    # Block 3: Payload
    ffu[block * 3 : block * 4] = vdisk
    return bytes(ffu)


class TestWinDroid81Tools(unittest.TestCase):
    def test_inspect_ffu_and_gpt(self):
        with tempfile.NamedTemporaryFile(suffix=".ffu", delete=False) as tf:
            tf.write(make_synthetic_ffu())
            path = tf.name
        try:
            info = ffu_inspect.inspect_ffu(path)
            self.assertEqual(info["platform_id"], "Nokia.MSM8960.P6136")
            self.assertEqual(info["os_version"], "8.10.14219")
            self.assertEqual(info["build_number"], "14219")
            self.assertEqual(info["block_count"], 1)
            self.assertEqual(len(info["partitions"]), 1)
            self.assertEqual(info["partitions"][0]["name"], "MainOS")
            self.assertEqual(info["partitions"][0]["size_bytes"], 256 * 512)
        finally:
            os.unlink(path)

    def test_inspect_xap_manifest(self):
        xml = """<?xml version="1.0" encoding="utf-8"?>
        <Deployment AppPlatformVersion="8.1">
          <App ProductID="{12345678-1234-1234-1234-1234567890AB}" Title="Opera Mini" RuntimeType="Silverlight" Version="8.1.0.0" Author="Opera Software">
            <Capabilities>
              <Capability Name="ID_CAP_NETWORKING" />
              <Capability Name="ID_CAP_WEBBROWSERCOMPONENT" />
            </Capabilities>
          </App>
        </Deployment>"""
        with tempfile.NamedTemporaryFile(suffix=".xap", delete=False) as tf:
            path = tf.name
        try:
            with zipfile.ZipFile(path, "w") as zf:
                zf.writestr("WMAppManifest.xml", xml)
            info = ffu_inspect.inspect_package(path)
            self.assertEqual(info["kind"], "xap")
            self.assertEqual(info["title"], "Opera Mini")
            self.assertEqual(info["publisher"], "Opera Software")
            self.assertIn("ID_CAP_NETWORKING", info["capabilities"])
        finally:
            os.unlink(path)

    def test_inspect_appx_manifest(self):
        xml = """<?xml version="1.0" encoding="utf-8"?>
        <Package xmlns="http://schemas.microsoft.com/appx/manifest/foundation/windows10"
                 xmlns:uap="http://schemas.microsoft.com/appx/manifest/uap/windows10">
          <Identity Name="WinDroid81.Test" Publisher="CN=RTM-HD" Version="1.0.0.0" ProcessorArchitecture="arm" />
          <Properties><DisplayName>WinDroid8.1 Test</DisplayName></Properties>
          <Capabilities><Capability Name="internetClient" /></Capabilities>
        </Package>"""
        with tempfile.NamedTemporaryFile(suffix=".appx", delete=False) as tf:
            path = tf.name
        try:
            with zipfile.ZipFile(path, "w") as zf:
                zf.writestr("AppxManifest.xml", xml)
            info = ffu_inspect.inspect_package(path)
            self.assertEqual(info["kind"], "appx")
            self.assertEqual(info["title"], "WinDroid8.1 Test")
            self.assertEqual(info["arch"], "arm")
            self.assertEqual(info["capabilities"], ["internetClient"])
        finally:
            os.unlink(path)


if __name__ == "__main__":
    unittest.main()
