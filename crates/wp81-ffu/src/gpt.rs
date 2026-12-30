//! Minimal GPT (GUID Partition Table) parser for virtual disks extracted from FFU images.

use std::io::{self, Read, Seek, SeekFrom};

pub const SECTOR_SIZE: u64 = 512;
pub const GPT_SIGNATURE: &[u8; 8] = b"EFI PART";

#[derive(Debug, Clone)]
pub struct GptPartition {
    pub name: String,
    pub type_guid: String,
    pub unique_guid: String,
    pub first_lba: u64,
    pub last_lba: u64,
    pub attributes: u64,
}

impl GptPartition {
    pub fn byte_offset(&self) -> u64 {
        self.first_lba * SECTOR_SIZE
    }

    pub fn byte_size(&self) -> u64 {
        self.last_lba
            .saturating_sub(self.first_lba)
            .saturating_add(1)
            * SECTOR_SIZE
    }
}

fn u32_le(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes(b[off..off + 4].try_into().unwrap())
}

fn u64_le(b: &[u8], off: usize) -> u64 {
    u64::from_le_bytes(b[off..off + 8].try_into().unwrap())
}

fn format_guid(b: &[u8]) -> String {
    let d1 = u32::from_le_bytes(b[0..4].try_into().unwrap());
    let d2 = u16::from_le_bytes(b[4..6].try_into().unwrap());
    let d3 = u16::from_le_bytes(b[6..8].try_into().unwrap());
    format!(
        "{:08x}-{:04x}-{:04x}-{:02x}{:02x}-{:02x}{:02x}{:02x}{:02x}{:02x}{:02x}",
        d1, d2, d3, b[8], b[9], b[10], b[11], b[12], b[13], b[14], b[15]
    )
}

fn utf16le_name(b: &[u8]) -> String {
    let mut units = Vec::with_capacity(b.len() / 2);
    for chunk in b.chunks_exact(2) {
        let u = u16::from_le_bytes([chunk[0], chunk[1]]);
        if u == 0 {
            break;
        }
        units.push(u);
    }
    String::from_utf16_lossy(&units)
}

pub fn parse_gpt<R: Read + Seek>(disk: &mut R) -> io::Result<Vec<GptPartition>> {
    disk.seek(SeekFrom::Start(SECTOR_SIZE))?;
    let mut hdr = [0u8; 92];
    disk.read_exact(&mut hdr)?;
    if &hdr[0..8] != GPT_SIGNATURE {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "GPT header signature 'EFI PART' not found at LBA 1",
        ));
    }
    let part_lba = u64_le(&hdr, 72);
    let num_entries = u32_le(&hdr, 80);
    let entry_size = u32_le(&hdr, 84);
    if entry_size < 128 || num_entries > 4096 {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid GPT partition array geometry",
        ));
    }

    disk.seek(SeekFrom::Start(part_lba * SECTOR_SIZE))?;
    let total = (num_entries as usize) * (entry_size as usize);
    let mut raw = vec![0u8; total];
    disk.read_exact(&mut raw)?;

    let mut out = Vec::new();
    for i in 0..num_entries as usize {
        let e = &raw[i * entry_size as usize..i * entry_size as usize + 128];
        if e[0..16].iter().all(|&x| x == 0) {
            continue;
        }
        let first_lba = u64_le(e, 32);
        let last_lba = u64_le(e, 40);
        if first_lba == 0 || last_lba < first_lba {
            continue;
        }
        out.push(GptPartition {
            type_guid: format_guid(&e[0..16]),
            unique_guid: format_guid(&e[16..32]),
            first_lba,
            last_lba,
            attributes: u64_le(e, 48),
            name: utf16le_name(&e[56..128]),
        });
    }
    Ok(out)
}

/// Read-only slice view over a partition byte range inside a Seek+Read disk.
pub struct SliceReader<'a, R: Read + Seek> {
    inner: &'a mut R,
    base: u64,
    len: u64,
    pos: u64,
}

impl<'a, R: Read + Seek> SliceReader<'a, R> {
    pub fn new(inner: &'a mut R, base: u64, len: u64) -> Self {
        Self {
            inner,
            base,
            len,
            pos: 0,
        }
    }
}

impl<'a, R: Read + Seek> Read for SliceReader<'a, R> {
    fn read(&mut self, buf: &mut [u8]) -> io::Result<usize> {
        if self.pos >= self.len {
            return Ok(0);
        }
        let take = ((self.len - self.pos) as usize).min(buf.len());
        self.inner.seek(SeekFrom::Start(self.base + self.pos))?;
        let n = self.inner.read(&mut buf[..take])?;
        self.pos += n as u64;
        Ok(n)
    }
}

impl<'a, R: Read + Seek> Seek for SliceReader<'a, R> {
    fn seek(&mut self, pos: SeekFrom) -> io::Result<u64> {
        let next: i128 = match pos {
            SeekFrom::Start(n) => i128::from(n),
            SeekFrom::Current(d) => i128::from(self.pos) + i128::from(d),
            SeekFrom::End(d) => i128::from(self.len) + i128::from(d),
        };
        if next < 0 {
            return Err(io::Error::new(io::ErrorKind::InvalidInput, "seek < 0"));
        }
        self.pos = next as u64;
        Ok(self.pos)
    }
}
