//! `\EFI\MyOS\MENU.CFG`, the optional settings of the boot menu:
//!
//! ```text
//! # Seconds; 0: start at once, -1: wait for a key
//! timeout=5
//! # The title of an entry, or how it begins with *; without it the first one
//! default=Fedora*
//!
//! # MyOS with more words on its command line
//! [MyOS, one CPU]
//! options=nosmp bootdebug
//!
//! # A kernel with an EFI stub; initrd may be repeated
//! [Linux]
//! linux=/vmlinuz
//! initrd=/initramfs.img
//! options=root=/dev/sda2 ro
//!
//! # Any other EFI program
//! [Shell]
//! efi=/EFI/tools/shell.efi
//! ```
//!
//! The files may be on any volume the firmware reads.

use alloc::{format, string::String, vec::Vec};

pub const DEFAULT_TIMEOUT: u32 = 5;

#[derive(Debug, Default, Eq, PartialEq)]
pub struct ConfigEntry {
    pub title: String,
    /// The EFI program; None: MyOS
    pub program: Option<String>,
    pub initrd: Vec<String>,
    pub options: String,
}

#[derive(Debug, Eq, PartialEq)]
pub struct MenuConfig {
    /// None: no countdown
    pub timeout: Option<u32>,
    pub default: String,
    pub entries: Vec<ConfigEntry>,
    /// The first line that was not understood; the others count
    pub error: Option<String>,
}

impl Default for MenuConfig {
    fn default() -> Self {
        Self { timeout: Some(DEFAULT_TIMEOUT), default: String::new(), entries: Vec::new(), error: None }
    }
}

impl MenuConfig {
    /// The place of the default among these titles.
    pub fn find_default<'a>(&self, mut titles: impl Iterator<Item = &'a str>) -> Option<usize> {
        titles.position(|title| match self.default.strip_suffix('*') {
            Some(begin) => title.get(..begin.len()).is_some_and(|part| part.eq_ignore_ascii_case(begin)),
            None => title.eq_ignore_ascii_case(&self.default),
        })
    }

    pub fn parse(text: &str) -> Self {
        let mut config = Self::default();
        for (number, line) in text.trim_start_matches('\u{feff}').lines().enumerate() {
            let line = line.trim();
            if line.is_empty() || line.starts_with('#') {
                continue;
            }
            if config.line(line).is_none() && config.error.is_none() {
                config.error = Some(format!("MENU.CFG, line {}: {line}", number + 1));
            }
        }
        config
    }

    fn line(&mut self, line: &str) -> Option<()> {
        if let Some(title) = line.strip_prefix('[') {
            let title = title.strip_suffix(']')?.trim();
            self.entries.push(ConfigEntry { title: title.into(), ..Default::default() });
            return Some(());
        }
        let (name, value) = line.split_once('=')?;
        let (name, value) = (name.trim(), value.trim());
        let Some(entry) = self.entries.last_mut() else {
            match name {
                "timeout" if value == "-1" => self.timeout = None,
                "timeout" => self.timeout = Some(value.parse().ok()?),
                "default" => self.default = value.into(),
                _ => return None,
            }
            return Some(());
        };
        match name {
            // A kernel with an EFI stub is an EFI program too
            "efi" | "linux" => entry.program = Some(file_path(value)),
            "initrd" => entry.initrd.push(file_path(value)),
            "options" => entry.options = value.into(),
            _ => return None,
        }
        Some(())
    }
}

/// As the firmware wants it: from the root of the volume, with backslashes.
pub(crate) fn file_path(value: &str) -> String {
    format!("\\{}", value.replace('/', "\\").trim_start_matches('\\'))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn settings_and_entries() {
        let config = MenuConfig::parse(
            "timeout = -1\r\ndefault=Linux\r\n# comment\r\n\r\n[MyOS, safe]\r\noptions=nosmp\r\n\
             [Linux]\nlinux=/vmlinuz\ninitrd=/a.img\ninitrd=EFI\\b.img\noptions=root=UUID=1 ro\n\
             [Shell]\nefi=/shell.efi\n",
        );
        assert_eq!((config.timeout, config.default.as_str(), &config.error), (None, "Linux", &None));
        let [safe, linux, shell] = &config.entries[..] else { panic!() };
        assert_eq!((safe.title.as_str(), &safe.program, safe.options.as_str()), ("MyOS, safe", &None, "nosmp"));
        assert_eq!(linux.program.as_deref(), Some("\\vmlinuz"));
        assert_eq!(linux.initrd, ["\\a.img", "\\EFI\\b.img"]);
        assert_eq!(linux.options, "root=UUID=1 ro");
        assert_eq!(shell.program.as_deref(), Some("\\shell.efi"));
    }

    #[test]
    fn default_by_the_begin_of_its_title() {
        let find = |default: &str| {
            let config = MenuConfig { default: default.into(), ..Default::default() };
            config.find_default(["MyOS", "Fedora Linux (6.10)", "Fedora Linux (6.9)", "Fedora"].into_iter())
        };
        assert_eq!((find("fedora*"), find("Fedora"), find("Fed")), (Some(1), Some(3), None));
    }

    #[test]
    fn a_wrong_line_does_not_hide_the_others() {
        let config = MenuConfig::parse("timeout=soon\nwhat\ntimeout=3\n[X\n[A]\nefi=/a.efi\n");
        assert_eq!(config.error.as_deref(), Some("MENU.CFG, line 1: timeout=soon"));
        assert_eq!((config.timeout, config.entries.len()), (Some(3), 1));
    }
}
