//! End-to-end synthetic FFU v1 + GPT + NTFS unit tests for wp81-ffu.

use std::fs;
use std::io::{Cursor, Read, Seek, SeekFrom};
use std::time::{SystemTime, UNIX_EPOCH};

use crate::ffu::{FfuDisk, IMAGE_SIGNATURE, SECURITY_SIGNATURE};
use crate::gpt::{parse_gpt, SliceReader, GPT_SIGNATURE, SECTOR_SIZE};
use crate::ntfs::{apply_usa_fixup, decode_data_runs, NtfsVolume};

fn put_u16(buf: &mut [u8], off: usize, v: u16) {
    buf[off..off + 2].copy_from_slice(&v.to_le_bytes());
}
fn put_u32(buf: &mut [u8], off: usize, v: u32) {
    buf[off..off + 4].copy_from_slice(&v.to_le_bytes());
}
fn put_u64(buf: &mut [u8], off: usize, v: u64) {
    buf[off..off + 8].copy_from_slice(&v.to_le_bytes());
}

fn encode_utf16le(s: &str) -> Vec<u8> {
    let mut out = Vec::with_capacity(s.len() * 2);
    for u in s.encode_utf16() {
        out.extend_from_slice(&u.to_le_bytes());
    }
    out
}

fn build_resident_attr(attr_type: u32, name: &str, payload: &[u8]) -> Vec<u8> {
    let name_bytes = encode_utf16le(name);
    let val_off = 24 + name_bytes.len();
    let val_off_aligned = (val_off + 7) & !7;
    let total_len = ((val_off_aligned + payload.len()) + 7) & !7;
    let mut attr = vec![0u8; total_len];
    put_u32(&mut attr, 0, attr_type);
    put_u32(&mut attr, 4, total_len as u32);
    attr[8] = 0; // resident
    attr[9] = name.encode_utf16().count() as u8;
    put_u16(&mut attr, 10, 24);
    put_u32(&mut attr, 16, payload.len() as u32);
    put_u16(&mut attr, 20, val_off_aligned as u16);
    attr[24..24 + name_bytes.len()].copy_from_slice(&name_bytes);
    attr[val_off_aligned..val_off_aligned + payload.len()].copy_from_slice(payload);
    attr
}

fn build_nonresident_attr(attr_type: u32, lcn: u64, clusters: u64, real_size: u64) -> Vec<u8> {
    // Simple 1-run encoding: length=1 byte, offset=1 byte (fits values < 128).
    let run = vec![0x11u8, clusters as u8, lcn as u8, 0x00u8];
    let mut attr = vec![0u8; 72];
    put_u32(&mut attr, 0, attr_type);
    put_u32(&mut attr, 4, 72);
    attr[8] = 1; // non-resident
    put_u16(&mut attr, 32, 64);
    put_u64(&mut attr, 40, clusters * 4096);
    put_u64(&mut attr, 48, real_size);
    put_u64(&mut attr, 56, real_size);
    attr[64..64 + run.len()].copy_from_slice(&run);
    attr
}

fn build_mft_record(attrs: &[Vec<u8>]) -> Vec<u8> {
    let mut rec = vec![0u8; 1024];
    rec[0..4].copy_from_slice(b"FILE");
    put_u16(&mut rec, 4, 48); // USA offset
    put_u16(&mut rec, 6, 3);  // USA count (0 = USN, 1..2 = sector words)
    put_u16(&mut rec, 20, 56); // first attribute offset
    put_u16(&mut rec, 22, 1);  // IN_USE
    let mut off = 56usize;
    for a in attrs {
        rec[off..off + a.len()].copy_from_slice(a);
        off += a.len();
    }
    put_u32(&mut rec, off, 0xFFFF_FFFF);
    rec
}

fn build_index_entry(mft_ref: u64, name: &str, is_dir: bool, size: u64) -> Vec<u8> {
    let nb = encode_utf16le(name);
    let content_len = 66 + nb.len();
    let entry_len = (16 + content_len + 7) & !7;
    let mut e = vec![0u8; entry_len];
    put_u64(&mut e, 0, mft_ref);
    put_u16(&mut e, 8, entry_len as u16);
    put_u16(&mut e, 10, content_len as u16);
    put_u32(&mut e, 12, 0);
    put_u64(&mut e, 16 + 48, size);
    put_u32(&mut e, 16 + 56, if is_dir { 0x1000_0000 } else { 0 });
    e[16 + 64] = name.encode_utf16().count() as u8;
    e[16 + 65] = 1; // Win32 namespace
    e[16 + 66..16 + 66 + nb.len()].copy_from_slice(&nb);
    e
}

fn build_synthetic_ntfs(hello: &[u8]) -> Vec<u8> {
    let cluster = 4096usize;
    let total_clusters = 32usize;
    let mut img = vec![0u8; total_clusters * cluster];
    // Boot sector
    img[3..11].copy_from_slice(b"NTFS    ");
    put_u16(&mut img, 11, 512);
    img[13] = 8; // 8 sectors/cluster = 4096 bytes
    put_u64(&mut img, 48, 2); // MFT at cluster 2
    img[64] = 0xF6u8; // -10 => 2^10 = 1024 byte MFT record

    // MFT record 0 ($MFT): non-resident $DATA covering clusters 2..10
    let mft0 = build_mft_record(&[build_nonresident_attr(0x80, 2, 8, 8 * 4096)]);
    img[2 * cluster..2 * cluster + 1024].copy_from_slice(&mft0);

    // Build $I30 INDEX_ROOT for root dir (record 5) pointing to record 16 ("hello.txt")
    let mut ir = vec![0u8; 32];
    put_u32(&mut ir, 0, 0x30);
    put_u32(&mut ir, 4, 1);
    put_u32(&mut ir, 8, 4096);
    ir[12] = 1;
    put_u32(&mut ir, 16, 16); // offset to first entry from header start (16)
    let entry = build_index_entry(16, "hello.txt", false, hello.len() as u64);
    let mut end_entry = vec![0u8; 16];
    put_u16(&mut end_entry, 8, 16);
    put_u32(&mut end_entry, 12, 2); // last entry
    ir.extend_from_slice(&entry);
    ir.extend_from_slice(&end_entry);
    let root_rec = build_mft_record(&[build_resident_attr(0x90, "$I30", &ir)]);
    let rec5_off = 2 * cluster + 5 * 1024;
    img[rec5_off..rec5_off + 1024].copy_from_slice(&root_rec);

    // Record 16 ("hello.txt") with resident $DATA
    let file_rec = build_mft_record(&[build_resident_attr(0x80, "", hello)]);
    let rec16_off = 2 * cluster + 16 * 1024;
    img[rec16_off..rec16_off + 1024].copy_from_slice(&file_rec);
    img
}

fn build_synthetic_ffu(ntfs: &[u8]) -> Vec<u8> {
    let block_size = 131_072usize; // 128 KB chunks
    let mut vdisk = vec![0u8; block_size * 2];
    // GPT Header at LBA 1
    let g = 512usize;
    vdisk[g..g + 8].copy_from_slice(GPT_SIGNATURE);
    put_u64(&mut vdisk, g + 72, 2); // entries at LBA 2
    put_u32(&mut vdisk, g + 80, 4);
    put_u32(&mut vdisk, g + 84, 128);
    // Partition 0 = MainOS at LBA 256..511 (starts at byte 131072 = block 1)
    let p = 1024usize;
    vdisk[p] = 0xAA; // non-zero type GUID
    put_u64(&mut vdisk, p + 32, 256);
    put_u64(&mut vdisk, p + 40, 511);
    let name = encode_utf16le("MainOS");
    vdisk[p + 56..p + 56 + name.len()].copy_from_slice(&name);
    // Copy NTFS into block 1
    vdisk[block_size..block_size + ntfs.len()].copy_from_slice(ntfs);

    // Build FFU container
    let mut ffu = vec![0u8; block_size * 5];
    // Block 0: Security header
    put_u32(&mut ffu, 0, 32);
    ffu[4..16].copy_from_slice(SECURITY_SIGNATURE);
    put_u32(&mut ffu, 16, 128); // chunk_size_kb
    put_u32(&mut ffu, 24, 0);
    put_u32(&mut ffu, 28, 0);

    // Block 1: Image header
    let manifest = b"<Image><PlatformId>Nokia.MSM8960.P6136</PlatformId><OSVersion>8.10.14219</OSVersion></Image>";
    let ioff = block_size;
    put_u32(&mut ffu, ioff, 24);
    ffu[ioff + 4..ioff + 16].copy_from_slice(IMAGE_SIGNATURE);
    put_u32(&mut ffu, ioff + 16, manifest.len() as u32);
    put_u32(&mut ffu, ioff + 20, 128);
    ffu[ioff + 24..ioff + 24 + manifest.len()].copy_from_slice(manifest);

    // Block 2: Store header + 1 write descriptor mapping 2 blocks starting at block 0
    let soff = block_size * 2;
    put_u16(&mut ffu, soff + 4, 1);
    put_u16(&mut ffu, soff + 6, 0);
    let plat = b"Nokia.MSM8960.P6136";
    ffu[soff + 12..soff + 12 + plat.len()].copy_from_slice(plat);
    put_u32(&mut ffu, soff + 204, block_size as u32);
    put_u32(&mut ffu, soff + 208, 1);  // write_descriptor_count
    put_u32(&mut ffu, soff + 212, 16); // write_descriptor_length
    put_u32(&mut ffu, soff + 220, 0);  // validate_descriptor_length
    // Write descriptor at soff + 248: loc_count=1, blk_count=2, method=0, blk_index=0
    put_u32(&mut ffu, soff + 248, 1);
    put_u32(&mut ffu, soff + 252, 2);
    put_u32(&mut ffu, soff + 256, 0);
    put_u32(&mut ffu, soff + 260, 0);

    // Blocks 3..5: payload
    ffu[block_size * 3..block_size * 5].copy_from_slice(&vdisk);
    ffu
}

#[test]
fn test_decode_signed_data_runs() {
    let runs = decode_data_runs(&[0x11, 0x05, 0x0A, 0x11, 0x03, 0xFE, 0x00]);
    assert_eq!(runs.len(), 2);
    assert_eq!(runs[0].clusters, 5);
    assert_eq!(runs[0].lcn, Some(10));
    assert_eq!(runs[1].clusters, 3);
    assert_eq!(runs[1].lcn, Some(8)); // 10 + (-2)
}

#[test]
fn test_ffu_gpt_ntfs_roundtrip() {
    let payload = b"Hello from Windows Phone 8.1 MainOS!";
    let ntfs_img = build_synthetic_ntfs(payload);
    let ffu_img = build_synthetic_ffu(&ntfs_img);

    let mut disk = FfuDisk::open(Cursor::new(ffu_img)).expect("open FFU");
    assert_eq!(disk.info.store.platform_id, "Nokia.MSM8960.P6136");
    assert_eq!(disk.info.image.os_version, "8.10.14219");
    assert_eq!(disk.info.block_count, 2);

    // Verify GPT
    let mut gpt_sig = [0u8; 8];
    disk.seek(SeekFrom::Start(SECTOR_SIZE)).unwrap();
    disk.read_exact(&mut gpt_sig).unwrap();
    assert_eq!(&gpt_sig, GPT_SIGNATURE);

    let parts = parse_gpt(&mut disk).expect("parse GPT");
    assert_eq!(parts.len(), 1);
    assert_eq!(parts[0].name, "MainOS");

    // Verify NTFS extraction
    let slice = SliceReader::new(&mut disk, parts[0].byte_offset(), parts[0].byte_size());
    let mut vol = NtfsVolume::open(slice).expect("open NTFS");
    let entries = vol.list_all_paths().expect("list all");
    assert_eq!(entries.len(), 1);
    assert_eq!(entries[0].0, "hello.txt");

    let nonce = SystemTime::now().duration_since(UNIX_EPOCH).unwrap().as_nanos();
    let out_dir = std::env::temp_dir().join(format!("windroid81_ffu_test_{}", nonce));
    let count = vol.extract_all(&out_dir, |_, _| {}).expect("extract");
    assert_eq!(count, 1);
    let got = fs::read(out_dir.join("hello.txt")).expect("read extracted");
    assert_eq!(got, payload);
    let _ = fs::remove_dir_all(&out_dir);
}

#[test]
fn test_usa_fixup_indx_block() {
    let mut indx = vec![0u8; 4096];
    indx[0..4].copy_from_slice(b"INDX");
    put_u16(&mut indx, 4, 40); // USA offset
    put_u16(&mut indx, 6, 9);  // 1 USN + 8 sectors (4096 / 512)
    put_u16(&mut indx, 40, 0x1234); // USN
    // Sector 1 end (offset 510..512) has USN, original bytes are b"Pr" ('o' = 0x006F)
    put_u16(&mut indx, 510, 0x1234);
    put_u16(&mut indx, 42, 0x006F);
    // Sector 2 end (offset 1022..1024) has USN, original bytes are 0x0074 ('t')
    put_u16(&mut indx, 1022, 0x1234);
    put_u16(&mut indx, 44, 0x0074);
    for s in 3..=8 {
        put_u16(&mut indx, s * 512 - 2, 0x1234);
        put_u16(&mut indx, 40 + s * 2, 0x0041 + s as u16);
    }
    apply_usa_fixup(&mut indx, 512).expect("INDX USA fixup");
    assert_eq!(u16::from_le_bytes([indx[510], indx[511]]), 0x006F);
    assert_eq!(u16::from_le_bytes([indx[1022], indx[1023]]), 0x0074);
    assert_eq!(u16::from_le_bytes([indx[4094], indx[4095]]), 0x0049);
}
