//! The boot entries of the firmware (EFI_LOAD_OPTION in the Boot#### variables) and the
//! device paths they are made of. Only decoding: `systems.rs` finds and starts the files.

use alloc::{string::String, vec::Vec};

const ACTIVE: u32 = 0x1;
const HIDDEN: u32 = 0x8;
const CATEGORY: u32 = 0x1f00;

const MEDIA: u8 = 4;
const HARD_DRIVE: u8 = 1;
const FILE_PATH: u8 = 4;
const END: u8 = 0x7f;
/// Ends a whole device path
pub const END_NODE: [u8; 4] = [END, 0xff, 4, 0];

/// What names a partition in its HARD_DRIVE node: the signature (for GPT the GUID of the
/// partition), the kind of the partition table and of the signature.
pub type PartitionId = [u8; 18];

/// An entry for a file on a partition: how an installed system registers itself.
#[derive(Debug, Eq, PartialEq)]
pub struct BootOption {
    pub title: String,
    pub partition: PartitionId,
    pub path: String,
    /// The load options for the program
    pub data: Vec<u8>,
}

impl BootOption {
    /// None for entries that are off, hidden or no boot choice, and for those without a
    /// file on a partition (a whole drive, the network, applications of the firmware).
    pub fn parse(bytes: &[u8]) -> Option<Self> {
        let attributes = u32::from_le_bytes(bytes.get(..4)?.try_into().ok()?);
        if attributes & ACTIVE == 0 || attributes & (HIDDEN | CATEGORY) != 0 {
            return None;
        }
        let paths_length = usize::from(u16::from_le_bytes(bytes.get(4..6)?.try_into().ok()?));
        let (title, title_length) = utf16(bytes.get(6..)?)?;
        let paths = bytes.get(6 + title_length..)?;
        let data = paths.get(paths_length..)?.to_vec();
        let mut partition = None;
        let mut path = String::new();
        // The list may hold more paths after the end node: they belong to the vendor
        for (kind, subkind, node) in nodes(&paths[..paths_length]) {
            match (kind, subkind) {
                (MEDIA, HARD_DRIVE) => partition = partition_id(node),
                (MEDIA, FILE_PATH) => push_path(&mut path, &utf16(node)?.0),
                _ => {}
            }
        }
        (!path.is_empty()).then_some(())?;
        Some(Self { title, partition: partition?, path, data })
    }
}

/// The partition a device path leads to.
pub fn partition_of(device_path: &[u8]) -> Option<PartitionId> {
    nodes(device_path)
        .filter(|&(kind, subkind, _)| (kind, subkind) == (MEDIA, HARD_DRIVE))
        .last()
        .and_then(|(_, _, node)| partition_id(node))
}

/// The file of a device path: empty if it has none.
pub fn file_of(device_path: &[u8]) -> String {
    let mut path = String::new();
    for (kind, subkind, node) in nodes(device_path) {
        if (kind, subkind) == (MEDIA, FILE_PATH)
            && let Some((part, _)) = utf16(node)
        {
            push_path(&mut path, &part);
        }
    }
    path
}

/// The device path of a file: the path of its volume followed by its name.
pub fn path_to_file(volume: &[u8], path: &str) -> Option<Vec<u8>> {
    let mut result = Vec::new();
    for (kind, subkind, node) in nodes(volume) {
        result.extend_from_slice(&[kind, subkind]);
        result.extend_from_slice(&u16::try_from(node.len() + 4).ok()?.to_le_bytes());
        result.extend_from_slice(node);
    }
    let name: Vec<u8> = path.encode_utf16().chain([0]).flat_map(u16::to_le_bytes).collect();
    result.extend_from_slice(&[MEDIA, FILE_PATH]);
    result.extend_from_slice(&u16::try_from(name.len() + 4).ok()?.to_le_bytes());
    result.extend_from_slice(&name);
    result.extend_from_slice(&END_NODE);
    Some(result)
}

/// Type, subtype and data of every node before the end; a broken node ends the path.
fn nodes(mut bytes: &[u8]) -> impl Iterator<Item = (u8, u8, &[u8])> {
    core::iter::from_fn(move || {
        let header = bytes.get(..4)?;
        let length = usize::from(u16::from_le_bytes([header[2], header[3]]));
        if header[0] == END || length < 4 {
            return None;
        }
        let node = bytes.get(4..length)?;
        bytes = &bytes[length..];
        Some((header[0], header[1], node))
    })
}

fn partition_id(node: &[u8]) -> Option<PartitionId> {
    node.get(20..38)?.try_into().ok()
}

fn push_path(path: &mut String, part: &str) {
    if !path.is_empty() && !path.ends_with('\\') && !part.starts_with('\\') {
        path.push('\\');
    }
    path.push_str(part);
}

/// A string up to its zero, and the bytes it takes with it.
fn utf16(bytes: &[u8]) -> Option<(String, usize)> {
    let mut units = Vec::new();
    for pair in bytes.chunks_exact(2) {
        match u16::from_le_bytes([pair[0], pair[1]]) {
            0 => return Some((String::from_utf16_lossy(&units), units.len() * 2 + 2)),
            unit => units.push(unit),
        }
    }
    None
}

#[cfg(test)]
mod tests {
    use super::*;

    fn volume(guid: u8) -> Vec<u8> {
        let mut bytes = alloc::vec![2, 1, 12, 0, 0xd0, 0x41, 3, 0x0a, 0, 0, 0, 0];
        bytes.extend_from_slice(&[MEDIA, HARD_DRIVE, 42, 0]);
        bytes.extend_from_slice(&[0; 20]);
        bytes.extend_from_slice(&[guid; 16]);
        bytes.extend_from_slice(&[2, 2]);
        bytes.extend_from_slice(&END_NODE);
        bytes
    }

    fn option(attributes: u32, title: &str, path: &[u8], data: &[u8]) -> Vec<u8> {
        let mut bytes = attributes.to_le_bytes().to_vec();
        bytes.extend_from_slice(&(path.len() as u16).to_le_bytes());
        bytes.extend(title.encode_utf16().chain([0]).flat_map(u16::to_le_bytes));
        bytes.extend_from_slice(path);
        bytes.extend_from_slice(data);
        bytes
    }

    #[test]
    fn entry_of_an_installed_system() {
        let path = path_to_file(&volume(7), "\\EFI\\fedora\\shimx64.efi").unwrap();
        let entry = BootOption::parse(&option(1, "Fedora", &path, b"xy")).unwrap();
        assert_eq!(entry.title, "Fedora");
        assert_eq!(entry.path, "\\EFI\\fedora\\shimx64.efi");
        assert_eq!(entry.data, b"xy");
        assert_eq!(Some(entry.partition), partition_of(&volume(7)));
        assert_ne!(Some(entry.partition), partition_of(&volume(8)));
        assert_eq!(file_of(&path), entry.path);
    }

    #[test]
    fn entries_that_are_no_installed_system() {
        let path = path_to_file(&volume(7), "\\a.efi").unwrap();
        for attributes in [0, 1 | HIDDEN, 1 | 0x100] {
            assert_eq!(BootOption::parse(&option(attributes, "x", &path, b"")), None);
        }
        assert_eq!(BootOption::parse(&option(1, "Whole drive", &volume(7), b"")), None);
        let whole = option(1, "x", &path, b"");
        for length in 0..whole.len() {
            assert_eq!(BootOption::parse(&whole[..length]), None);
        }
    }
}
