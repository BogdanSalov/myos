//! The boot menu, on the text console of the firmware (screen, USB keyboard, serial line).

use alloc::{
    format,
    string::{String, ToString},
};
use core::fmt::Write;

use uefi::{
    Status, boot,
    proto::console::text::{Color, Key, Output, ScanCode},
    system::{with_stdin, with_stdout},
};

use crate::systems::{self, Entry};

const POLL_US: usize = 20_000;
/// The row of the first entry, and the rows below the last one
const TOP: usize = 4;
const BELOW: usize = 7;
const MAX_WIDTH: usize = 76;
const MAX_OPTIONS: usize = 2000;

const ENTER: char = '\r';
const BACKSPACE: char = '\u{8}';

/// Returns if there is nothing to start: the firmware goes on with its next boot entry.
pub fn run() -> Status {
    // The firmware would restart the PC after 5 minutes in the menu
    let _ = boot::set_watchdog_timer(0, 0x10000, None);
    let Some(systems) = systems::find() else {
        with_stdout(|out| {
            let _ = out.write_str("MyOS boot menu: no system was found\n");
        });
        boot::stall(3_000_000);
        return Status::NOT_FOUND;
    };
    let mut countdown = if systems.choice { systems.timeout } else { Some(0) };
    // A key pressed before opens a menu that would not be shown
    while countdown == Some(0)
        && let Some(key) = read_key()
    {
        if key == Key::Special(ScanCode::ESCAPE) || printable(key) == Some(' ') {
            countdown = None;
        }
    }
    let mut menu = Menu { entries: &systems.entries, selected: systems.default, notice: systems.notice };
    loop {
        let options = menu.choose(countdown);
        // After an error the menu waits
        countdown = None;
        let entry = &systems.entries[menu.selected];
        with_stdout(clear);
        systems::stay_first();
        menu.notice = match entry.start(&options) {
            Status::SUCCESS => format!("{} has ended", entry.title),
            status => format!("{} did not start: {status:?}", entry.title),
        };
    }
}

struct Menu<'a> {
    entries: &'a [Entry],
    selected: usize,
    notice: String,
}

impl Menu<'_> {
    /// Returns the options to start the selected entry with.
    fn choose(&mut self, mut countdown: Option<u32>) -> String {
        if countdown == Some(0) {
            return self.entries[self.selected].options.clone();
        }
        self.draw();
        loop {
            let key = if let Some(seconds) = countdown {
                self.draw_countdown(Some(seconds));
                match wait_key(1_000_000) {
                    Some(key) => {
                        countdown = None;
                        self.draw_countdown(None);
                        key
                    }
                    None if seconds > 1 => {
                        countdown = Some(seconds - 1);
                        continue;
                    }
                    None => return self.entries[self.selected].options.clone(),
                }
            } else {
                wait_key(usize::MAX).unwrap()
            };
            let entry = &self.entries[self.selected];
            let last = self.entries.len() - 1;
            match key {
                Key::Special(ScanCode::UP) => self.selected = self.selected.checked_sub(1).unwrap_or(last),
                Key::Special(ScanCode::DOWN) => self.selected = if self.selected < last { self.selected + 1 } else { 0 },
                Key::Special(ScanCode::HOME | ScanCode::PAGE_UP) => self.selected = 0,
                Key::Special(ScanCode::END | ScanCode::PAGE_DOWN) => self.selected = last,
                _ => match printable(key) {
                    Some(ENTER) => return entry.options.clone(),
                    Some('e' | 'E') if entry.has_text_options() => {
                        if let Some(options) = edit(&entry.title, &entry.options) {
                            return options;
                        }
                        self.draw();
                    }
                    _ => {}
                },
            }
            self.draw_entries();
        }
    }

    fn draw(&self) {
        with_stdout(|out| {
            clear(out);
            let screen = Screen::of(out);
            let title = "MyOS boot menu";
            out.put((screen.columns - title.len()) / 2, 1, Color::White, title);
            let line = "─".repeat(screen.width - 2);
            let bottom = TOP + self.visible(&screen);
            out.put(screen.left, TOP - 1, Color::LightGray, &format!("┌{line}┐"));
            for row in TOP..bottom {
                out.put(screen.left, row, Color::LightGray, "│");
                out.put(screen.left + screen.width - 1, row, Color::LightGray, "│");
            }
            out.put(screen.left, bottom, Color::LightGray, &format!("└{line}┘"));
            out.put(screen.left, bottom + 4, Color::Yellow, &fit(&self.notice, screen.width));
        });
        self.draw_entries();
    }

    fn visible(&self, screen: &Screen) -> usize {
        self.entries.len().clamp(8, screen.rows - TOP - BELOW)
    }

    fn draw_entries(&self) {
        with_stdout(|out| {
            let screen = Screen::of(out);
            let visible = self.visible(&screen);
            // A longer list scrolls with the selection
            let first = (self.selected + 1).saturating_sub(visible);
            for (row, entry) in self.entries.iter().skip(first).take(visible).enumerate() {
                let background = if first + row == self.selected { Color::LightGray } else { Color::Black };
                let foreground = if first + row == self.selected { Color::Black } else { Color::LightGray };
                let _ = out.set_cursor_position(screen.left + 1, TOP + row);
                let _ = out.set_color(foreground, background);
                let _ = out.write_str(&fit(&format!(" {}", entry.title), screen.width - 2));
            }
            let mut help = "Up and Down select, Enter starts".to_string();
            if self.entries[self.selected].has_text_options() {
                help += ", E edits the options first";
            }
            out.put(screen.left, TOP + visible + 1, Color::LightGray, &fit(&help, screen.width));
        });
    }

    fn draw_countdown(&self, seconds: Option<u32>) {
        with_stdout(|out| {
            let screen = Screen::of(out);
            let text = match seconds {
                Some(seconds) => format!("The selected system starts in {seconds} s, any key stops this"),
                None => String::new(),
            };
            out.put(screen.left, TOP + self.visible(&screen) + 2, Color::LightGray, &fit(&text, screen.width));
        });
    }
}

/// One line that scrolls sideways. None: the user went back.
fn edit(title: &str, options: &str) -> Option<String> {
    let mut text: alloc::vec::Vec<char> = options.chars().collect();
    let mut cursor = text.len();
    with_stdout(|out| {
        clear(out);
        let screen = Screen::of(out);
        out.put(screen.left, 1, Color::White, &fit(&format!("Options of {title}, for this start only"), screen.width));
        out.put(screen.left, 5, Color::LightGray, "Enter starts, Esc goes back");
        let _ = out.enable_cursor(true);
    });
    let result = loop {
        with_stdout(|out| {
            let screen = Screen::of(out);
            let first = (cursor + 1).saturating_sub(screen.width);
            let part: String = text[first..].iter().collect();
            out.put(screen.left, 3, Color::White, &fit(&part, screen.width));
            let _ = out.set_cursor_position(screen.left + cursor - first, 3);
        });
        let key = wait_key(usize::MAX).unwrap();
        match key {
            Key::Special(ScanCode::ESCAPE) => break None,
            Key::Special(ScanCode::LEFT) => cursor = cursor.saturating_sub(1),
            Key::Special(ScanCode::RIGHT) => cursor = (cursor + 1).min(text.len()),
            Key::Special(ScanCode::HOME) => cursor = 0,
            Key::Special(ScanCode::END) => cursor = text.len(),
            Key::Special(ScanCode::DELETE) if cursor < text.len() => {
                text.remove(cursor);
            }
            _ => match printable(key) {
                Some(ENTER) => break Some(text.iter().collect::<String>().trim().into()),
                Some(BACKSPACE) if cursor > 0 => {
                    cursor -= 1;
                    text.remove(cursor);
                }
                Some(character @ ' '..='~') if text.len() < MAX_OPTIONS => {
                    text.insert(cursor, character);
                    cursor += 1;
                }
                _ => {}
            },
        }
    };
    with_stdout(|out| {
        let _ = out.enable_cursor(false);
    });
    result
}

// --- Console ------------------------------------------------------------------
// A console that fails is no reason to stop: its errors are ignored.

struct Screen {
    columns: usize,
    rows: usize,
    left: usize,
    width: usize,
}

impl Screen {
    fn of(out: &Output) -> Self {
        // Every console has 80x25
        let (columns, rows) =
            out.current_mode().ok().flatten().map_or((80, 25), |mode| (mode.columns().max(40), mode.rows().max(20)));
        let width = (columns - 4).min(MAX_WIDTH);
        Self { columns, rows, left: (columns - width) / 2, width }
    }
}

trait Put {
    fn put(&mut self, column: usize, row: usize, color: Color, text: &str);
}

impl Put for Output {
    fn put(&mut self, column: usize, row: usize, color: Color, text: &str) {
        let _ = self.set_color(color, Color::Black);
        let _ = self.set_cursor_position(column, row);
        let _ = self.write_str(text);
    }
}

fn clear(out: &mut Output) {
    let _ = out.set_color(Color::LightGray, Color::Black);
    let _ = out.clear();
    let _ = out.enable_cursor(false);
}

/// Exactly `width` characters, so that it covers what was there.
fn fit(text: &str, width: usize) -> String {
    let text: String = text.chars().take(width).collect();
    format!("{text:<width$}")
}

fn read_key() -> Option<Key> {
    with_stdin(|input| input.read_key().ok().flatten())
}

fn wait_key(mut microseconds: usize) -> Option<Key> {
    loop {
        if let Some(key) = read_key() {
            return Some(key);
        }
        if microseconds < POLL_US {
            return None;
        }
        boot::stall(POLL_US);
        // usize::MAX: for ever
        if microseconds != usize::MAX {
            microseconds -= POLL_US;
        }
    }
}

fn printable(key: Key) -> Option<char> {
    match key {
        Key::Printable(character) => Some(character.into()),
        Key::Special(_) => None,
    }
}
