//! Pure-Rust read-only NTFS filesystem reader for WP8.1 MainOS extraction.

use std::collections::BTreeSet;
use std::fs::{self, File};
use std::io::{self, Read, Seek, SeekFrom, Write};
use std::path::{Component, Path, PathBuf};

const ATTR_STANDARD_INFO: u32 = 0x10;
const ATTR_FILE_NAME: u32 = 0x30;
const ATTR_DATA: u32 = 0x80;
const ATTR_INDEX_ROOT: u32 = 0x90;
const ATTR_INDEX_ALLOC: u32 = 0xA0;
const ATTR_END: u32 = 0xFFFFFFFF;
const ROOT_MFT_RECORD: u64 = 5;

#[derive(Debug, Clone)]
pub struct NtfsBootSector {
    pub bytes_per_sector: u32,
    pub sectors_per_cluster: u32,
    pub cluster_size: u64,
    pub mft_lcn: u64,
    pub mft_record_size: u32,
}

#[derive(Debug, Clone)]
pub struct DataRun {
    pub lcn: Option<u64>, // None = sparse run
    pub clusters: u64,
}

#[derive(Debug, Clone)]
pub struct FileEntry {
    pub mft_ref: u64,
    pub name: String,
    pub is_dir: bool,
    pub size: u64,
}

pub struct NtfsVolume<R: Read + Seek> {
    inner: R,
    pub boot: NtfsBootSector,
    mft_runs: Vec<DataRun>,
}

fn u16_le(b: &[u8], off: usize) -> u16 {
    u16::from_le_bytes(b[off..off + 2].try_into().unwrap())
}

fn u32_le(b: &[u8], off: usize) -> u32 {
    u32::from_le_bytes(b[off..off + 4].try_into().unwrap())
}

fn u64_le(b: &[u8], off: usize) -> u64 {
    u64::from_le_bytes(b[off..off + 8].try_into().unwrap())
}

fn read_signed_le(bytes: &[u8]) -> i64 {
    let mut val = 0i64;
    for (i, &byte) in bytes.iter().enumerate() {
        val |= i64::from(byte) << (i * 8);
    }
    if let Some(&last) = bytes.last() {
        if last & 0x80 != 0 && bytes.len() < 8 {
            val |= !0i64 << (bytes.len() * 8);
        }
    }
    val
}

fn read_unsigned_le(bytes: &[u8]) -> u64 {
    let mut val = 0u64;
    for (i, &byte) in bytes.iter().enumerate() {
        val |= u64::from(byte) << (i * 8);
    }
    val
}

pub fn decode_data_runs(data: &[u8]) -> Vec<DataRun> {
    let mut runs = Vec::new();
    let mut pos = 0usize;
    let mut cur_lcn = 0i64;
    while pos < data.len() {
        let header = data[pos];
        if header == 0 {
            break;
        }
        pos += 1;
        let len_bytes = (header & 0x0F) as usize;
        let off_bytes = (header >> 4) as usize;
        if pos + len_bytes + off_bytes > data.len() || len_bytes == 0 {
            break;
        }
        let clusters = read_unsigned_le(&data[pos..pos + len_bytes]);
        pos += len_bytes;
        let lcn = if off_bytes == 0 {
            None
        } else {
            let delta = read_signed_le(&data[pos..pos + off_bytes]);
            pos += off_bytes;
            cur_lcn = cur_lcn.saturating_add(delta);
            if cur_lcn >= 0 {
                Some(cur_lcn as u64)
            } else {
                None
            }
        };
        runs.push(DataRun { lcn, clusters });
    }
    runs
}

pub(crate) fn apply_usa_fixup(record: &mut [u8], bytes_per_sector: u32) -> io::Result<()> {
    if record.len() < 48 || (&record[0..4] != b"FILE" && &record[0..4] != b"INDX") {
        return Err(io::Error::new(
            io::ErrorKind::InvalidData,
            "invalid NTFS record signature (expected FILE or INDX)",
        ));
    }
    let usa_off = u16_le(record, 4) as usize;
    let usa_count = u16_le(record, 6) as usize;
    if usa_count == 0 || usa_off + usa_count * 2 > record.len() {
        return Ok(());
    }
    let usn = u16_le(record, usa_off);
    let sec = bytes_per_sector as usize;
    for i in 1..usa_count {
        let end_off = i * sec;
        if end_off > record.len() || end_off < 2 {
            break;
        }
        let check = u16_le(record, end_off - 2);
        if check != usn {
            // Leave untouched if synthetic records skipped fixup matching.
            return Ok(());
        }
        let orig = u16_le(record, usa_off + i * 2).to_le_bytes();
        record[end_off - 2] = orig[0];
        record[end_off - 1] = orig[1];
    }
    Ok(())
}

fn utf16le_string(b: &[u8]) -> String {
    let units: Vec<u16> = b
        .chunks_exact(2)
        .map(|c| u16::from_le_bytes([c[0], c[1]]))
        .collect();
    String::from_utf16_lossy(&units)
}

fn safe_relative_join(root: &Path, rel: &Path) -> Option<PathBuf> {
    let mut out = root.to_path_buf();
    for comp in rel.components() {
        match comp {
            Component::Normal(s) => out.push(s),
            Component::CurDir => {}
            _ => return None,
        }
    }
    Some(out)
}

enum AttrBody {
    Resident(Vec<u8>),
    NonResident { real_size: u64, runs: Vec<DataRun> },
}

struct ParsedAttr {
    attr_type: u32,
    name: String,
    body: AttrBody,
}

fn parse_attributes(record: &[u8]) -> Vec<ParsedAttr> {
    let mut attrs = Vec::new();
    if record.len() < 24 {
        return attrs;
    }
    let mut off = u16_le(record, 20) as usize;
    while off + 16 <= record.len() {
        let attr_type = u32_le(record, off);
        if attr_type == ATTR_END || attr_type == 0 {
            break;
        }
        let attr_len = u32_le(record, off + 4) as usize;
        if attr_len < 16 || off + attr_len > record.len() {
            break;
        }
        let non_resident = record[off + 8] != 0;
        let name_len = record[off + 9] as usize;
        let name_off = u16_le(record, off + 10) as usize;
        let name = if name_len > 0 && off + name_off + name_len * 2 <= off + attr_len {
            utf16le_string(&record[off + name_off..off + name_off + name_len * 2])
        } else {
            String::new()
        };

        let body = if !non_resident {
            if off + 24 <= off + attr_len {
                let val_len = u32_le(record, off + 16) as usize;
                let val_off = u16_le(record, off + 20) as usize;
                if off + val_off + val_len <= off + attr_len {
                    AttrBody::Resident(record[off + val_off..off + val_off + val_len].to_vec())
                } else {
                    off += attr_len;
                    continue;
                }
            } else {
                off += attr_len;
                continue;
            }
        } else if off + 56 <= off + attr_len {
            let runs_off = u16_le(record, off + 32) as usize;
            let real_size = u64_le(record, off + 48);
            if off + runs_off <= off + attr_len {
                let runs = decode_data_runs(&record[off + runs_off..off + attr_len]);
                AttrBody::NonResident { real_size, runs }
            } else {
                off += attr_len;
                continue;
            }
        } else {
            off += attr_len;
            continue;
        };
        attrs.push(ParsedAttr {
            attr_type,
            name,
            body,
        });
        off += attr_len;
    }
    attrs
}

impl<R: Read + Seek> NtfsVolume<R> {
    pub fn open(mut inner: R) -> io::Result<Self> {
        inner.seek(SeekFrom::Start(0))?;
        let mut bs = [0u8; 512];
        inner.read_exact(&mut bs)?;
        if &bs[3..11] != b"NTFS    " {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "partition is not NTFS (missing OEM ID 'NTFS    ')",
            ));
        }
        let bytes_per_sector = u32::from(u16_le(&bs, 11));
        let sectors_per_cluster = u32::from(bs[13]);
        if bytes_per_sector == 0 || sectors_per_cluster == 0 {
            return Err(io::Error::new(
                io::ErrorKind::InvalidData,
                "invalid NTFS cluster geometry",
            ));
        }
        let cluster_size = u64::from(bytes_per_sector) * u64::from(sectors_per_cluster);
        let mft_lcn = u64_le(&bs, 48);
        let clusters_per_mft = bs[64] as i8;
        let mft_record_size = if clusters_per_mft > 0 {
            (clusters_per_mft as u32) * (cluster_size as u32)
        } else {
            1u32 << ((-clusters_per_mft) as u32)
        };
        let boot = NtfsBootSector {
            bytes_per_sector,
            sectors_per_cluster,
            cluster_size,
            mft_lcn,
            mft_record_size,
        };

        // Read MFT record #0 to obtain full $MFT data runs.
        inner.seek(SeekFrom::Start(mft_lcn * cluster_size))?;
        let mut rec0 = vec![0u8; mft_record_size as usize];
        inner.read_exact(&mut rec0)?;
        apply_usa_fixup(&mut rec0, bytes_per_sector)?;
        let mft_runs = parse_attributes(&rec0)
            .into_iter()
            .find(|a| a.attr_type == ATTR_DATA && a.name.is_empty())
            .and_then(|a| match a.body {
                AttrBody::NonResident { runs, .. } => Some(runs),
                _ => None,
            })
            .unwrap_or_else(|| {
                vec![DataRun {
                    lcn: Some(mft_lcn),
                    clusters: 1,
                }]
            });

        Ok(Self {
            inner,
            boot,
            mft_runs,
        })
    }

    fn read_runs(&mut self, runs: &[DataRun], real_size: u64) -> io::Result<Vec<u8>> {
        let mut out = Vec::with_capacity(real_size as usize);
        let cs = self.boot.cluster_size;
        let mut remain = real_size;
        for run in runs {
            if remain == 0 {
                break;
            }
            let run_bytes = run.clusters.saturating_mul(cs).min(remain);
            let chunk_start = out.len();
            out.resize(chunk_start + run_bytes as usize, 0);
            if let Some(lcn) = run.lcn {
                self.inner.seek(SeekFrom::Start(lcn * cs))?;
                self.inner.read_exact(&mut out[chunk_start..])?;
            }
            remain -= run_bytes;
        }
        Ok(out)
    }

    fn read_mft_record(&mut self, index: u64) -> io::Result<Vec<u8>> {
        let rec_sz = u64::from(self.boot.mft_record_size);
        let target_off = index.saturating_mul(rec_sz);
        let cs = self.boot.cluster_size;
        let mut cur_off = 0u64;
        for run in &self.mft_runs {
            let run_bytes = run.clusters.saturating_mul(cs);
            if target_off + rec_sz <= cur_off + run_bytes {
                let in_run = target_off - cur_off;
                let mut buf = vec![0u8; rec_sz as usize];
                if let Some(lcn) = run.lcn {
                    self.inner.seek(SeekFrom::Start(lcn * cs + in_run))?;
                    self.inner.read_exact(&mut buf)?;
                }
                apply_usa_fixup(&mut buf, self.boot.bytes_per_sector)?;
                return Ok(buf);
            }
            cur_off += run_bytes;
        }
        Err(io::Error::new(
            io::ErrorKind::NotFound,
            format!("MFT record {} out of range", index),
        ))
    }

    fn parse_index_entries(&self, data: &[u8], out: &mut Vec<FileEntry>, seen: &mut BTreeSet<u64>) {
        let mut pos = 0usize;
        while pos + 16 <= data.len() {
            let file_ref = u64_le(data, pos) & 0x0000_FFFF_FFFF_FFFF;
            let entry_len = u16_le(data, pos + 8) as usize;
            let content_len = u16_le(data, pos + 10) as usize;
            let flags = u32_le(data, pos + 12);
            if entry_len < 16 || pos + entry_len > data.len() {
                break;
            }
            if flags & 0x02 != 0 {
                break; // last entry marker
            }
            if content_len >= 66 && pos + 16 + content_len <= data.len() {
                let fn_attr = &data[pos + 16..pos + 16 + content_len];
                let file_flags = u32_le(fn_attr, 56);
                let name_len = fn_attr[64] as usize;
                let namespace = fn_attr[65];
                if namespace != 2 && 66 + name_len * 2 <= fn_attr.len() {
                    let name = utf16le_string(&fn_attr[66..66 + name_len * 2]);
                    if name != "." && !name.is_empty() && seen.insert(file_ref) {
                        out.push(FileEntry {
                            mft_ref: file_ref,
                            name,
                            is_dir: (file_flags & 0x1000_0000) != 0,
                            size: u64_le(fn_attr, 48),
                        });
                    }
                }
            }
            pos += entry_len;
        }
    }

    pub fn list_dir(&mut self, dir_ref: u64) -> io::Result<Vec<FileEntry>> {
        let record = self.read_mft_record(dir_ref)?;
        let attrs = parse_attributes(&record);
        let mut entries = Vec::new();
        let mut seen = BTreeSet::new();
        let mut alloc_runs = Vec::new();
        let mut alloc_size = 0u64;

        for a in attrs {
            match a.attr_type {
                ATTR_INDEX_ROOT if a.name == "$I30" => {
                    if let AttrBody::Resident(ref buf) = a.body {
                        if buf.len() >= 32 {
                            let first_entry = u32_le(buf, 16) as usize;
                            let hdr_base = 16usize;
                            if hdr_base + first_entry < buf.len() {
                                self.parse_index_entries(
                                    &buf[hdr_base + first_entry..],
                                    &mut entries,
                                    &mut seen,
                                );
                            }
                        }
                    }
                }
                ATTR_INDEX_ALLOC if a.name == "$I30" => {
                    if let AttrBody::NonResident { real_size, runs } = a.body {
                        alloc_size = real_size;
                        alloc_runs = runs;
                    }
                }
                _ => {}
            }
        }

        if !alloc_runs.is_empty() && alloc_size > 0 {
            let indx_data = self.read_runs(&alloc_runs, alloc_size)?;
            let block_sz = 4096usize;
            for chunk in indx_data.chunks(block_sz) {
                if chunk.len() >= 40 && &chunk[0..4] == b"INDX" {
                    let mut blk = chunk.to_vec();
                    let _ = apply_usa_fixup(&mut blk, self.boot.bytes_per_sector);
                    let first = u32_le(&blk, 24) as usize;
                    if 24 + first < blk.len() {
                        self.parse_index_entries(&blk[24 + first..], &mut entries, &mut seen);
                    }
                }
            }
        }
        Ok(entries)
    }

    pub fn read_file_by_ref(&mut self, file_ref: u64) -> io::Result<Vec<u8>> {
        let record = self.read_mft_record(file_ref)?;
        let attrs = parse_attributes(&record);
        for a in attrs {
            if a.attr_type == ATTR_DATA && a.name.is_empty() {
                return match a.body {
                    AttrBody::Resident(v) => Ok(v),
                    AttrBody::NonResident { real_size, runs } => self.read_runs(&runs, real_size),
                };
            }
        }
        Ok(Vec::new())
    }

    pub fn list_all_paths(&mut self) -> io::Result<Vec<(String, bool, u64)>> {
        let mut out = Vec::new();
        self.walk_paths(ROOT_MFT_RECORD, "", &mut out, 0)?;
        Ok(out)
    }

    fn walk_paths(
        &mut self,
        dir_ref: u64,
        prefix: &str,
        out: &mut Vec<(String, bool, u64)>,
        depth: usize,
    ) -> io::Result<()> {
        if depth > 64 {
            return Ok(());
        }
        let entries = self.list_dir(dir_ref)?;
        for e in entries {
            let rel = if prefix.is_empty() {
                e.name.clone()
            } else {
                format!("{}/{}", prefix, e.name)
            };
            out.push((rel.clone(), e.is_dir, e.size));
            if e.is_dir && e.mft_ref != dir_ref && e.mft_ref >= 16 {
                let _ = self.walk_paths(e.mft_ref, &rel, out, depth + 1);
            }
        }
        Ok(())
    }

    pub fn find_path(&mut self, path: &str) -> io::Result<Option<FileEntry>> {
        let parts: Vec<&str> = path
            .split(|c| c == '/' || c == '\\')
            .filter(|p| !p.is_empty())
            .collect();
        let mut cur_dir = ROOT_MFT_RECORD;
        for (idx, part) in parts.iter().enumerate() {
            let entries = self.list_dir(cur_dir)?;
            let matched = entries
                .into_iter()
                .find(|e| e.name.eq_ignore_ascii_case(part));
            match matched {
                Some(entry) if idx + 1 == parts.len() => return Ok(Some(entry)),
                Some(entry) if entry.is_dir => cur_dir = entry.mft_ref,
                _ => return Ok(None),
            }
        }
        Ok(None)
    }

    pub fn extract_all<F: FnMut(u64, &str)>(&mut self, out_dir: &Path, mut on_progress: F) -> io::Result<u64> {
        fs::create_dir_all(out_dir)?;
        let mut extracted = 0u64;
        self.extract_dir(ROOT_MFT_RECORD, Path::new(""), out_dir, &mut extracted, &mut on_progress, 0)?;
        Ok(extracted)
    }

    fn extract_dir<F: FnMut(u64, &str)>(
        &mut self,
        dir_ref: u64,
        rel_dir: &Path,
        out_root: &Path,
        count: &mut u64,
        on_progress: &mut F,
        depth: usize,
    ) -> io::Result<()> {
        if depth > 64 {
            return Ok(());
        }
        let entries = self.list_dir(dir_ref)?;
        for e in entries {
            if e.name.starts_with('$') || e.mft_ref < 16 {
                continue;
            }
            let rel = rel_dir.join(&e.name);
            let Some(dst) = safe_relative_join(out_root, &rel) else {
                continue;
            };
            if e.is_dir {
                fs::create_dir_all(&dst)?;
                if e.mft_ref != dir_ref && e.mft_ref >= 16 {
                    let _ = self.extract_dir(e.mft_ref, &rel, out_root, count, on_progress, depth + 1);
                }
            } else {
                if let Some(parent) = dst.parent() {
                    fs::create_dir_all(parent)?;
                }
                if let Ok(data) = self.read_file_by_ref(e.mft_ref) {
                    let mut f = File::create(&dst)?;
                    f.write_all(&data)?;
                    *count += 1;
                    on_progress(*count, &rel.to_string_lossy());
                }
            }
        }
        Ok(())
    }

    #[allow(dead_code)]
    fn _ignore_unused() -> u32 {
        ATTR_STANDARD_INFO + ATTR_FILE_NAME
    }
}
