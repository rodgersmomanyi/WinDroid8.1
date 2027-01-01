//! wp81-ffu CLI: inspect, list, and extract Windows Phone 8.1 FFU/GPT/NTFS MainOS images.

mod ffu;
mod gpt;
mod ntfs;

#[cfg(test)]
mod tests;

use std::env;
use std::fs::File;
use std::io;
use std::path::Path;
use std::process;

use ffu::FfuDisk;
use gpt::{parse_gpt, SliceReader};
use ntfs::NtfsVolume;

fn json_escape(s: &str) -> String {
    let mut out = String::with_capacity(s.len());
    for c in s.chars() {
        match c {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\r' => out.push_str("\\r"),
            '\t' => out.push_str("\\t"),
            _ => out.push(c),
        }
    }
    out
}

fn detect_pe_machine(bytes: &[u8]) -> Option<(u16, u16, u16)> {
    if bytes.len() < 0x100 || &bytes[0..2] != b"MZ" {
        return None;
    }
    let lfanew = u32::from_le_bytes(bytes[0x3C..0x40].try_into().ok()?) as usize;
    if lfanew + 0x50 > bytes.len() || &bytes[lfanew..lfanew + 4] != b"PE\0\0" {
        return None;
    }
    let machine = u16::from_le_bytes(bytes[lfanew + 4..lfanew + 6].try_into().ok()?);
    let opt = lfanew + 24;
    let os_major = u16::from_le_bytes(bytes[opt + 0x28..opt + 0x2A].try_into().ok()?);
    let os_minor = u16::from_le_bytes(bytes[opt + 0x2A..opt + 0x2C].try_into().ok()?);
    Some((machine, os_major, os_minor))
}

fn cmd_inspect(path: &str, as_json: bool) -> io::Result<()> {
    let file = File::open(path)?;
    let mut disk = FfuDisk::open(file)?;
    let parts = parse_gpt(&mut disk).unwrap_or_default();

    let mut ntdll_info: Option<(u16, u16, u16)> = None;
    if let Some(main_os) = parts.iter().find(|p| p.name.eq_ignore_ascii_case("MainOS")) {
        let slice = SliceReader::new(&mut disk, main_os.byte_offset(), main_os.byte_size());
        if let Ok(mut vol) = NtfsVolume::open(slice) {
            if let Ok(Some(entry)) = vol.find_path("Windows/System32/ntdll.dll") {
                if let Ok(bytes) = vol.read_file_by_ref(entry.mft_ref) {
                    ntdll_info = detect_pe_machine(&bytes);
                }
            }
        }
    }

    if as_json {
        let part_json: Vec<String> = parts
            .iter()
            .map(|p| {
                format!(
                    "{{\"name\":\"{}\",\"first_lba\":{},\"last_lba\":{},\"size_bytes\":{}}}",
                    json_escape(&p.name),
                    p.first_lba,
                    p.last_lba,
                    p.byte_size()
                )
            })
            .collect();
        let ntdll_json = match ntdll_info {
            Some((m, maj, min)) => format!(
                "{{\"machine\":\"0x{:04x}\",\"os_major\":{},\"os_minor\":{},\"is_wp81\":{}}}",
                m,
                maj,
                min,
                m == 0x01C4 && maj == 6 && min == 3
            ),
            None => "null".to_string(),
        };
        println!(
            "{{\"platform_id\":\"{}\",\"os_version\":\"{}\",\"build_number\":\"{}\",\"device_name\":\"{}\",\"block_size\":{},\"block_count\":{},\"virtual_disk_size\":{},\"partitions\":[{}],\"ntdll\":{}}}",
            json_escape(if !disk.info.image.platform_id.is_empty() {
                &disk.info.image.platform_id
            } else {
                &disk.info.store.platform_id
            }),
            json_escape(&disk.info.image.os_version),
            json_escape(&disk.info.image.build_number),
            json_escape(&disk.info.image.device_name),
            disk.info.store.block_size,
            disk.info.block_count,
            disk.info.virtual_disk_size,
            part_json.join(","),
            ntdll_json
        );
    } else {
        println!("FFU Platform: {}", disk.info.store.platform_id);
        println!("OS Version  : {} (build {})", disk.info.image.os_version, disk.info.image.build_number);
        println!("Block Size  : {} bytes ({} blocks)", disk.info.store.block_size, disk.info.block_count);
        println!("Virtual Disk: {} bytes", disk.info.virtual_disk_size);
        println!("Partitions  : {}", parts.len());
        for p in &parts {
            println!("  - {:16} LBA {}..{} ({} bytes)", p.name, p.first_lba, p.last_lba, p.byte_size());
        }
        if let Some((m, maj, min)) = ntdll_info {
            println!("ntdll.dll   : machine=0x{:04x} OS={}.{} (WP8.1={})", m, maj, min, m == 0x01C4 && maj == 6 && min == 3);
        }
    }
    Ok(())
}

fn cmd_list(path: &str, partition: &str) -> io::Result<()> {
    let file = File::open(path)?;
    let mut disk = FfuDisk::open(file)?;
    let parts = parse_gpt(&mut disk)?;
    let part = parts
        .iter()
        .find(|p| p.name.eq_ignore_ascii_case(partition))
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, format!("partition '{}' not found", partition)))?;
    let slice = SliceReader::new(&mut disk, part.byte_offset(), part.byte_size());
    let mut vol = NtfsVolume::open(slice)?;
    for (rel, is_dir, size) in vol.list_all_paths()? {
        if is_dir {
            println!("DIR  {}", rel);
        } else {
            println!("FILE {} ({} bytes)", rel, size);
        }
    }
    Ok(())
}

fn cmd_extract(path: &str, out_dir: &str, partition: &str) -> io::Result<()> {
    let file = File::open(path)?;
    let mut disk = FfuDisk::open(file)?;
    let parts = parse_gpt(&mut disk)?;
    let part = parts
        .iter()
        .find(|p| p.name.eq_ignore_ascii_case(partition))
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, format!("partition '{}' not found", partition)))?;
    let slice = SliceReader::new(&mut disk, part.byte_offset(), part.byte_size());
    let mut vol = NtfsVolume::open(slice)?;
    let count = vol.extract_all(Path::new(out_dir), |done, rel| {
        if done <= 20 || done % 100 == 0 {
            println!("PROGRESS {} {}", done, rel);
        }
    })?;
    println!("DONE {} files extracted from {}", count, partition);
    Ok(())
}

fn cmd_extract_file(path: &str, rel_path: &str, out_file: &str, partition: &str) -> io::Result<()> {
    let file = File::open(path)?;
    let mut disk = FfuDisk::open(file)?;
    let parts = parse_gpt(&mut disk)?;
    let part = parts
        .iter()
        .find(|p| p.name.eq_ignore_ascii_case(partition))
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, format!("partition '{}' not found", partition)))?;
    let slice = SliceReader::new(&mut disk, part.byte_offset(), part.byte_size());
    let mut vol = NtfsVolume::open(slice)?;
    let norm = rel_path.replace('\\', "/");
    let entry = vol
        .find_path(norm.trim_start_matches('/'))?
        .ok_or_else(|| io::Error::new(io::ErrorKind::NotFound, format!("file '{}' not found in {}", rel_path, partition)))?;
    let bytes = vol.read_file_by_ref(entry.mft_ref)?;
    if let Some(parent) = Path::new(out_file).parent() {
        if !parent.as_os_str().is_empty() {
            std::fs::create_dir_all(parent)?;
        }
    }
    std::fs::write(out_file, &bytes)?;
    println!("EXTRACTED {} ({} bytes) -> {}", rel_path, bytes.len(), out_file);
    Ok(())
}

fn usage() {
    eprintln!("usage: wp81-ffu <inspect|list|extract|extract-file> <image.ffu> [args]");
    eprintln!("  inspect <file.ffu> [--json]");
    eprintln!("  list <file.ffu> [partition=MainOS]");
    eprintln!("  extract <file.ffu> <out_dir> [--partition MainOS]");
    eprintln!("  extract-file <file.ffu> <rel_path> <out_file> [--partition MainOS]");
}

fn main() {
    let args: Vec<String> = env::args().collect();
    if args.len() < 3 {
        usage();
        process::exit(2);
    }
    let res = match args[1].as_str() {
        "inspect" => {
            let as_json = args.iter().any(|a| a == "--json");
            cmd_inspect(&args[2], as_json)
        }
        "list" => {
            let part = args.get(3).map(String::as_str).unwrap_or("MainOS");
            cmd_list(&args[2], part)
        }
        "extract" => {
            if args.len() < 4 {
                usage();
                process::exit(2);
            }
            let mut part = "MainOS";
            let mut i = 4;
            while i < args.len() {
                if args[i] == "--partition" && i + 1 < args.len() {
                    part = &args[i + 1];
                    i += 2;
                } else {
                    i += 1;
                }
            }
            cmd_extract(&args[2], &args[3], part)
        }
        "extract-file" => {
            if args.len() < 5 {
                usage();
                process::exit(2);
            }
            let mut part = "MainOS";
            let mut i = 5;
            while i < args.len() {
                if args[i] == "--partition" && i + 1 < args.len() {
                    part = &args[i + 1];
                    i += 2;
                } else {
                    i += 1;
                }
            }
            cmd_extract_file(&args[2], &args[3], &args[4], part)
        }
        _ => {
            usage();
            process::exit(2);
        }
    };
    if let Err(err) = res {
        eprintln!("wp81-ffu error: {}", err);
        process::exit(1);
    }
}
