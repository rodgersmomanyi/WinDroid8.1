//! Microsoft Full Flash Update (FFU) v1/v2 parser and virtual disk reader.

use std::collections::BTreeMap;
use std::io::{self, Read, Seek, SeekFrom};

pub const SECURITY_SIGNATURE: &[u8; 12] = b"SignedImage ";
pub const IMAGE_SIGNATURE: &[u8; 12] = b"ImageFlash  ";

#[derive(Debug, Clone)]
pub struct SecurityHeader {
    pub size: u32,
    pub chunk_size_kb: u32,
    pub hash_algorithm_id: u32,
    pub catalog_size: u32,
    pub hash_table_size: u32,
}

#[derive(Debug, Clone)]
pub struct ImageHeader {
    pub size: u32,
    pub manifest_length: u32,
    pub chunk_size_kb: u32,
    pub manifest_xml: String,
    pub platform_id: String,
    pub os_version: String,
    pub build_number: String,
    pub device_name: String,
}

#[derive(Debug, Clone)]
pub struct StoreHeader {
    pub update_type: u32,
    pub major_version: u16,
    pub minor_version: u16,
    pub full_flash_major: u16,
    pub full_flash_minor: u16,
    pub platform_id: String,
    pub block_size: u32,
    pub write_descriptor_count: u32,
    pub write_descriptor_length: u32,
    pub validate_descriptor_count: u32,
    pub validate_descriptor_length: u32,
    pub initial_table_index: u32,
    pub initial_table_count: u32,
    pub flash_only_table_index: u32,
    pub flash_only_table_count: u32,
    pub final_table_index: u32,
    pub final_table_count: u32,
}

#[derive(Debug, Clone)]
pub struct FfuInfo {
    pub security: SecurityHeader,
    pub image: ImageHeader,
    pub store: StoreHeader,
    pub payload_offset: u64,
    pub block_count: usize,
    pub virtual_disk_size: u64,
}

pub struct FfuDisk<R: Read + Seek> {
    inner: R,
    pub info: FfuInfo,
    /// Maps virtual block index -> payload chunk index.
    block_map: BTreeMap<u32, u32>,
    pos: u64,
}

fn read_u16_le(buf: &[u8], off: usize) -> io::Result<u16> {
    let b: [u8; 2] = buf
        .get(off..off + 2)
        .ok_or_else(|| io::Error::new(io::ErrorKind::UnexpectedEof, "short u16"))?
        .try_into()
        .unwrap();
    Ok(u16::from_le_bytes(b))
}

fn read_u32_le(buf: &[u8], off: usize) -> io::Result<u32> {
    let b: [u8; 4] = buf
        .get(off..off + 4)
        .ok_or_else(|| io::Error::new(io::ErrorKind::UnexpectedEof, "short u32"))?
        .try_into()
        .unwrap();
    Ok(u32::from_le_bytes(b))
}

fn align_up(v: u64, align: u64) -> u64 {
    if align == 0 {
        return v;
    }
    ((v + align - 1) / align) * align
}

fn extract_tag(xml: &str, tag: &str) -> String {
    let open = format!("<{}>", tag);
    let close = format!("</{}>", tag);
    if let Some(s) = xml.find(&open) {
        let rest = &xml[s + open.len()..];
        if let Some(e) = rest.find(&close) {
            return rest[..e].trim().to_string();
        }
    }
    // Also handle key="value" style in FFU manifests.
    let key = format!("{}=\"", tag);
    if let Some(s) = xml.find(&key) {
        let rest = &xml[s + key.len()..];
        if let Some(e) = rest.find('"') {
            return rest[..e].trim().to_string();
        }
    }
    String::new()
}

fn cstr_trim(bytes: &[u8]) -> String {
    let end = bytes.iter().position(|&b| b == 0).unwrap_or(bytes.len());
    String::from_utf8_lossy(&bytes[..end]).trim().to_string()
}

impl<R: Read + Seek> FfuDisk<R> {
    pub fn open(mut inner: R) -> io::Result<Self> {
        inner.seek(SeekFrom::Start(0))?;
        let mut sec_buf = [0u8; 32];
        inner.read_exact(&mut sec_buf)?;
        let sec_size = read_u32_le(&sec_buf, 0)?;
        if &sec_buf[4..16] != SECURITY_SIGNATURE {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "invalid FFU security signature (expected 'SignedImage ')",
            ));
        }
        let chunk_size_kb = read_u32_le(&sec_buf, 16)?;
        let hash_algorithm_id = read_u32_le(&sec_buf, 20)?;
        let catalog_size = read_u32_le(&sec_buf, 24)?;
        let hash_table_size = read_u32_le(&sec_buf, 28)?;
        if chunk_size_kb == 0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "FFU chunk size is zero",
            ));
        }
        let chunk_size = u64::from(chunk_size_kb) * 1024;
        let security = SecurityHeader {
            size: sec_size,
            chunk_size_kb,
            hash_algorithm_id,
            catalog_size,
            hash_table_size,
        };

        let img_header_off = align_up(
            u64::from(sec_size) + u64::from(catalog_size) + u64::from(hash_table_size),
            chunk_size,
        );
        inner.seek(SeekFrom::Start(img_header_off))?;
        let mut img_buf = [0u8; 24];
        inner.read_exact(&mut img_buf)?;
        let img_size = read_u32_le(&img_buf, 0)?;
        if &img_buf[4..16] != IMAGE_SIGNATURE {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "invalid FFU image signature (expected 'ImageFlash  ')",
            ));
        }
        let manifest_length = read_u32_le(&img_buf, 16)?;
        let img_chunk_kb = read_u32_le(&img_buf, 20)?;
        if manifest_length > 16 * 1024 * 1024 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "FFU manifest length exceeds safety limit",
            ));
        }
        let mut manifest_bytes = vec![0u8; manifest_length as usize];
        inner.read_exact(&mut manifest_bytes)?;
        let manifest_xml = String::from_utf8_lossy(&manifest_bytes).into_owned();
        let image = ImageHeader {
            size: img_size,
            manifest_length,
            chunk_size_kb: img_chunk_kb,
            platform_id: {
                let v = extract_tag(&manifest_xml, "PlatformId");
                if v.is_empty() {
                    extract_tag(&manifest_xml, "DevicePlatformId")
                } else {
                    v
                }
            },
            os_version: extract_tag(&manifest_xml, "OSVersion"),
            build_number: extract_tag(&manifest_xml, "BuildNumber"),
            device_name: extract_tag(&manifest_xml, "DeviceName"),
            manifest_xml,
        };

        let store_off = align_up(
            img_header_off + u64::from(img_size) + u64::from(manifest_length),
            chunk_size,
        );
        inner.seek(SeekFrom::Start(store_off))?;
        let mut st_buf = [0u8; 248];
        inner.read_exact(&mut st_buf)?;
        let update_type = read_u32_le(&st_buf, 0)?;
        let major_version = read_u16_le(&st_buf, 4)?;
        let minor_version = read_u16_le(&st_buf, 6)?;
        let full_flash_major = read_u16_le(&st_buf, 8)?;
        let full_flash_minor = read_u16_le(&st_buf, 10)?;
        let platform_id = cstr_trim(&st_buf[12..204]);
        let block_size = read_u32_le(&st_buf, 204)?;
        let write_descriptor_count = read_u32_le(&st_buf, 208)?;
        let write_descriptor_length = read_u32_le(&st_buf, 212)?;
        let validate_descriptor_count = read_u32_le(&st_buf, 216)?;
        let validate_descriptor_length = read_u32_le(&st_buf, 220)?;
        let initial_table_index = read_u32_le(&st_buf, 224)?;
        let initial_table_count = read_u32_le(&st_buf, 228)?;
        let flash_only_table_index = read_u32_le(&st_buf, 232)?;
        let flash_only_table_count = read_u32_le(&st_buf, 236)?;
        let final_table_index = read_u32_le(&st_buf, 240)?;
        let final_table_count = read_u32_le(&st_buf, 244)?;
        if block_size == 0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "FFU store block_size is zero",
            ));
        }

        // Validation descriptors precede write descriptors.
        let write_desc_off = store_off + 248 + u64::from(validate_descriptor_length);
        inner.seek(SeekFrom::Start(write_desc_off))?;
        let mut desc_buf = vec![0u8; write_descriptor_length as usize];
        inner.read_exact(&mut desc_buf)?;

        let mut block_map = BTreeMap::new();
        let mut off = 0usize;
        let mut chunk_idx = 0u32;
        let mut max_block = 0u32;
        for _ in 0..write_descriptor_count {
            if off + 16 > desc_buf.len() {
                break;
            }
            let loc_count = read_u32_le(&desc_buf, off)?;
            let blk_count = read_u32_le(&desc_buf, off + 4)?;
            off += 8;
            // Each DiskLocation is 8 bytes: { u32 disk_access_method; u32 block_index; }
            for _ in 0..loc_count {
                if off + 8 > desc_buf.len() {
                    break;
                }
                let access_method = read_u32_le(&desc_buf, off)?;
                let blk_index = read_u32_le(&desc_buf, off + 4)?;
                off += 8;
                // 0 = DISK_BEGIN, 2 = DISK_END (relative locations handled conservatively for DISK_BEGIN)
                if access_method == 0 {
                    for b in 0..blk_count {
                        let target = blk_index.saturating_add(b);
                        block_map.insert(target, chunk_idx + b);
                        if target >= max_block {
                            max_block = target + 1;
                        }
                    }
                }
            }
            chunk_idx = chunk_idx.saturating_add(blk_count);
        }

        let payload_offset = align_up(
            write_desc_off + u64::from(write_descriptor_length),
            chunk_size,
        );
        let virtual_disk_size = u64::from(max_block) * u64::from(block_size);

        let store = StoreHeader {
            update_type,
            major_version,
            minor_version,
            full_flash_major,
            full_flash_minor,
            platform_id,
            block_size,
            write_descriptor_count,
            write_descriptor_length,
            validate_descriptor_count,
            validate_descriptor_length,
            initial_table_index,
            initial_table_count,
            flash_only_table_index,
            flash_only_table_count,
            final_table_index,
            final_table_count,
        };
        let info = FfuInfo {
            security,
            image,
            store,
            payload_offset,
            block_count: block_map.len(),
            virtual_disk_size,
        };
        Ok(Self {
            inner,
            info,
            block_map,
            pos: 0,
        })
    }

    pub fn block_size(&self) -> u64 {
        u64::from(self.info.store.block_size)
    }

    pub fn virtual_disk_size(&self) -> u64 {
        self.info.virtual_disk_size
    }
}

impl<R: Read + Seek> Read for FfuDisk<R> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if buf.is_empty() {
            return Ok(0);
        }
        let bs = self.block_size();
        let total = self.info.virtual_disk_size;
        if self.pos >= total {
            return Ok(0);
        }
        let avail = ((total - self.pos) as usize).min(buf.len());
        let mut done = 0usize;
        while done < avail {
            let cur = self.pos + done as u64;
            let blk = (cur / bs) as u32;
            let in_blk = (cur % bs) as usize;
            let take = (avail - done).min(bs as usize - in_blk);
            if let Some(&chunk_idx) = self.block_map.get(&blk) {
                let raw_off = self.info.payload_offset + u64::from(chunk_idx) * bs + in_blk as u64;
                self.inner.seek(SeekFrom::Start(raw_off))?;
                self.inner.read_exact(&mut buf[done..done + take])?;
            } else {
                // Sparse/unwritten block reads as zeroes.
                buf[done..done + take].fill(0);
            }
            done += take;
        }
        self.pos += done as u64;
        Ok(done)
    }
}

impl<R: Read + Seek> Seek for FfuDisk<R> {
    fn seek(&mut self, pos: SeekFrom) -> io::Result<u64> {
        let next: i128 = match pos {
            SeekFrom::Start(n) => i128::from(n),
            SeekFrom::Current(d) => i128::from(self.pos) + i128::from(d),
            SeekFrom::End(d) => i128::from(self.info.virtual_disk_size) + i128::from(d),
        };
        if next < 0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidInput,
                "seek before start of virtual disk",
            ));
        }
        self.pos = next as u64;
        Ok(self.pos)
    }
}
