//! Entries of the Boot Loader Specification, type 1: the `\loader\entries\*.conf` files that
//! kernel-install and the package managers of Linux write for every kernel. Only decoding and
//! sorting: `systems.rs` finds the files.
//! <https://uapi-group.org/specifications/specs/boot_loader_specification/>

use alloc::{format, string::String, vec::Vec};
use core::cmp::Ordering;

use crate::menu_config::file_path;

#[derive(Debug, Default, Eq, PartialEq)]
pub struct LoaderEntry {
    /// The name of the file without `.conf`
    name: String,
    pub title: String,
    version: String,
    machine_id: String,
    sort_key: String,
    pub program: String,
    pub initrd: Vec<String>,
    pub options: String,
}

impl LoaderEntry {
    /// None: nothing that this PC could start.
    pub fn parse(file: &str, text: &str) -> Option<Self> {
        let name = file.strip_suffix(".conf").filter(|name| !name.starts_with('.'))?;
        let mut entry = Self { name: name.into(), ..Self::default() };
        for line in text.lines() {
            let line = line.trim();
            let (key, value) = line.split_once([' ', '\t']).unwrap_or((line, ""));
            let value = value.trim();
            match key {
                "title" => entry.title = value.into(),
                "version" => entry.version = value.into(),
                "machine-id" => entry.machine_id = value.into(),
                "sort-key" => entry.sort_key = value.into(),
                "linux" | "efi" | "uki" => entry.program = file_path(value),
                "initrd" => entry.initrd.extend(words(value).map(file_path)),
                "options" => {
                    for word in words(value) {
                        if !entry.options.is_empty() {
                            entry.options.push(' ');
                        }
                        entry.options.push_str(word);
                    }
                }
                "architecture" if !value.eq_ignore_ascii_case("x64") => return None,
                _ => {}
            }
        }
        if entry.title.is_empty() {
            entry.title = name.into();
        }
        (!entry.program.is_empty()).then_some(entry)
    }

    /// The order of the menu: each system by itself, its newest kernel first.
    pub fn compare(&self, other: &Self) -> Ordering {
        // Entries with a sort-key come before those without
        match (self.sort_key.is_empty(), other.sort_key.is_empty()) {
            (false, false) => self
                .sort_key
                .cmp(&other.sort_key)
                .then_with(|| self.machine_id.cmp(&other.machine_id))
                .then_with(|| compare_versions(&other.version, &self.version)),
            (first, second) => first.cmp(&second),
        }
        .then_with(|| compare_versions(&other.name, &self.name))
    }
}

/// Kernels of one system usually have the same title: these get their version.
pub fn make_titles_different(entries: &mut [LoaderEntry]) {
    let same: Vec<bool> =
        entries.iter().map(|entry| entries.iter().filter(|other| other.title == entry.title).count() > 1).collect();
    for (entry, _) in entries.iter_mut().zip(same).filter(|(_, same)| *same) {
        let version = if entry.version.is_empty() { &entry.name } else { &entry.version };
        entry.title = format!("{} ({version})", entry.title);
    }
}

/// GRUB of Fedora has variables in these lines (`$tuned_params`): they are empty without it.
fn words(value: &str) -> impl Iterator<Item = &str> {
    value.split_whitespace().filter(|word| !word.starts_with('$'))
}

/// As RPM does it: numbers by value and above letters, `~` below everything.
fn compare_versions(a: &str, b: &str) -> Ordering {
    let (mut a, mut b) = (a, b);
    loop {
        let separator = |c: char| !c.is_ascii_alphanumeric() && c != '~';
        a = a.trim_start_matches(separator);
        b = b.trim_start_matches(separator);
        match (a.strip_prefix('~'), b.strip_prefix('~')) {
            (Some(rest_a), Some(rest_b)) => {
                (a, b) = (rest_a, rest_b);
                continue;
            }
            (Some(_), None) => return Ordering::Less,
            (None, Some(_)) => return Ordering::Greater,
            (None, None) => {}
        }
        if a.is_empty() || b.is_empty() {
            return a.len().cmp(&b.len());
        }
        let (part_a, rest_a) = first_part(a);
        let (part_b, rest_b) = first_part(b);
        let order = match (part_a.as_bytes()[0].is_ascii_digit(), part_b.as_bytes()[0].is_ascii_digit()) {
            (true, true) => {
                let (x, y) = (part_a.trim_start_matches('0'), part_b.trim_start_matches('0'));
                x.len().cmp(&y.len()).then_with(|| x.cmp(y))
            }
            (false, false) => part_a.cmp(part_b),
            (number_a, number_b) => number_a.cmp(&number_b),
        };
        if order != Ordering::Equal {
            return order;
        }
        (a, b) = (rest_a, rest_b);
    }
}

/// The digits or the letters a string starts with, and the rest.
fn first_part(text: &str) -> (&str, &str) {
    let digits = text.starts_with(|c: char| c.is_ascii_digit());
    let end = text.find(|c: char| !c.is_ascii_alphanumeric() || c.is_ascii_digit() != digits).unwrap_or(text.len());
    text.split_at(end)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn entry_of_fedora() {
        let entry = LoaderEntry::parse(
            "0123-6.17.4-200.fc43.x86_64.conf",
            "title Fedora Linux (6.17.4-200.fc43.x86_64) 43\nversion 6.17.4-200.fc43.x86_64\n\
             linux /vmlinuz-6.17.4\ninitrd /initramfs-6.17.4.img $tuned_initrd\n\
             options root=UUID=1 ro  rhgb $tuned_params\noptions quiet\ngrub_users $grub_users\n",
        )
        .unwrap();
        assert_eq!(entry.title, "Fedora Linux (6.17.4-200.fc43.x86_64) 43");
        assert_eq!(entry.program, "\\vmlinuz-6.17.4");
        assert_eq!(entry.initrd, ["\\initramfs-6.17.4.img"]);
        assert_eq!(entry.options, "root=UUID=1 ro rhgb quiet");
        assert_eq!(LoaderEntry::parse("a.conf", "architecture aa64\nlinux /a"), None);
        assert_eq!(LoaderEntry::parse("a.conf", "title A"), None);
        assert_eq!(LoaderEntry::parse("a.conf.rpmsave", "linux /a"), None);
    }

    #[test]
    fn newest_first() {
        let entry = |name: &str, key: &str, version: &str| {
            let text = format!("title T\nlinux /a\nsort-key {key}\nversion {version}");
            LoaderEntry::parse(&format!("{name}.conf"), &text).unwrap()
        };
        let mut entries = [
            entry("x-6.9.12", "", ""),
            entry("x-6.10.1", "", ""),
            entry("c", "fedora", "6.9.0"),
            entry("b", "fedora", "6.10.0~rc1"),
            entry("a", "fedora", "6.10.0"),
            entry("d", "arch", "1"),
        ];
        entries.sort_by(LoaderEntry::compare);
        assert_eq!(entries.each_ref().map(|entry| entry.name.as_str()), ["d", "a", "b", "c", "x-6.10.1", "x-6.9.12"]);
        make_titles_different(&mut entries);
        assert_eq!((entries[1].title.as_str(), entries[4].title.as_str()), ("T (6.10.0)", "T (x-6.10.1)"));
    }
}
