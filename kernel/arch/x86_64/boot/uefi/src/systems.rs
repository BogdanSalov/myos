//! What the boot menu can start, and starting it. The list of the other systems is the one of
//! the firmware: every installed Linux or Windows registers itself in a Boot#### variable.
//! They start as the firmware would start them, with LoadImage and StartImage, and get
//! nothing from UBS. Linux kernels on volumes the firmware reads come from the standard
//! `loader/entries` (loader_entry.rs), and `MENU.CFG` (menu_config.rs) adds entries of the user.
//!
//! MyOS is what lies in `\EFI\MyOS` beside the loader. A loader that was installed alone on the
//! disk of a PC (tools/boot-install.sh) takes MyOS from another volume, such as a USB drive.

use alloc::{format, string::String, vec::Vec};
use core::ffi::c_void;

use uefi::{
    CString16, Guid, Handle, Status,
    boot::{self, LoadImageSource, OpenProtocolAttributes, OpenProtocolParams, ScopedProtocol},
    cstr16,
    data_types::CStr16,
    fs::FileSystem,
    guid,
    proto::{
        BootPolicy, ProtocolPointer, device_path::DevicePath, loaded_image::LoadedImage,
        media::{block::BlockIO, fs::SimpleFileSystem}, unsafe_protocol,
    },
    runtime::{self, ResetType, VariableAttributes, VariableVendor},
};
use uefi_raw::protocol::{device_path::DevicePathProtocol, media::LoadFile2Protocol};
use veldan_uefi_x86_64::{
    boot_option::{BootOption, END_NODE, file_of, partition_of, path_to_file},
    loader_entry::{LoaderEntry, make_titles_different},
    menu_config::{ConfigEntry, MenuConfig},
};

const MYOS_KERNEL: &str = "\\EFI\\MyOS\\KERNEL.ELF";
/// This loader where tools/boot-install.sh puts it
const INSTALLED_LOADER: &str = "\\EFI\\MyOS\\MYOSX64.EFI";
const WINDOWS: &str = "\\EFI\\Microsoft\\Boot\\bootmgfw.efi";
/// Bit of OsIndications: show the setup of the firmware at the next start
const BOOT_TO_FIRMWARE_UI: u64 = 1;

pub enum Program {
    MyOs(Volume),
    File(File),
    FirmwareSetup,
}

pub struct File {
    volume: Volume,
    path: String,
    initrd: Vec<(Volume, String)>,
    /// The number and load options of the Boot#### entry it comes from
    firmware: Option<(u16, Vec<u8>)>,
}

pub struct Entry {
    pub title: String,
    /// The command line, for entries whose options are text
    pub options: String,
    pub program: Program,
}

impl Entry {
    pub fn has_text_options(&self) -> bool {
        match &self.program {
            Program::MyOs(_) => true,
            Program::File(file) => file.firmware.is_none(),
            Program::FirmwareSetup => false,
        }
    }

    /// Returns when the program ended or did not start.
    pub fn start(&self, options: &str) -> Status {
        let result = match &self.program {
            Program::MyOs(volume) => return crate::start_myos(volume.handle, options),
            Program::File(file) => file.start(options),
            Program::FirmwareSetup => restart_into_setup(),
        };
        result.err().unwrap_or(Status::SUCCESS)
    }
}

pub struct Systems {
    pub entries: Vec<Entry>,
    pub default: usize,
    pub timeout: Option<u32>,
    /// False: there is only one system, and no settings that ask for a menu
    pub choice: bool,
    pub notice: String,
}

/// Everything the menu offers. None: there is no system at all.
pub fn find() -> Option<Systems> {
    let mut notice = String::new();
    let own = own_device();
    let (settings, config) = match own.ok_or(Status::NOT_FOUND).and_then(|own| read_file(own, "\\EFI\\MyOS\\MENU.CFG")) {
        Ok(Some(text)) => (true, MenuConfig::parse(&text)),
        Ok(None) => (false, MenuConfig::default()),
        Err(status) => {
            notice = format!("MENU.CFG cannot be read: {status:?}");
            (false, MenuConfig::default())
        }
    };
    if let Some(error) = &config.error {
        notice = error.clone();
    }

    let registered = boot_options();
    let mut volumes = volumes(own);
    if registered.iter().any(|(_, option)| find_option(&volumes, option).is_none())
        || config.entries.iter().filter_map(|entry| entry.program.as_ref()).any(|path| find_file(&volumes, path).is_none())
    {
        // SATA, NVMe, RAID: with a fast start the firmware prepares only the drive it starts from
        connect_controllers(|class| class >> 24 == 0x01);
        volumes = self::volumes(own);
    }
    if find_file(&volumes, MYOS_KERNEL).is_none() {
        // The USB drive with MyOS
        connect_controllers(|class| class >> 16 == 0x0c03);
        volumes = self::volumes(own);
    }

    let mut entries = Vec::new();
    let myos = find_file(&volumes, MYOS_KERNEL).map(|volume| {
        let arguments = read_file(volume.handle, "\\EFI\\MyOS\\BOOT.CFG").unwrap_or_else(|status| {
            notice = format!("BOOT.CFG cannot be read: {status:?}");
            None
        });
        (volume.clone(), String::from(arguments.unwrap_or_default().trim_end_matches(['\r', '\n'])))
    });
    if let Some((volume, arguments)) = &myos {
        entries.push(Entry { title: "MyOS".into(), options: arguments.clone(), program: Program::MyOs(volume.clone()) });
    }
    for entry in config.entries.iter() {
        match configured(&volumes, entry, myos.as_ref()) {
            Ok(entry) => entries.extend(entry),
            Err(path) => notice = format!("{}: there is no file {path}", entry.title),
        }
    }
    entries.extend(loader_entries(&volumes));
    for (number, option) in registered {
        if let Some(volume) = find_option(&volumes, &option) {
            let file = File {
                volume: volume.clone(),
                path: option.path,
                initrd: Vec::new(),
                firmware: Some((number, option.data)),
            };
            entries.push(Entry { title: option.title, options: String::new(), program: Program::File(file) });
        }
    }
    if entries.is_empty() {
        return None;
    }
    let choice = settings || entries.len() > 1;
    if setup_supported() {
        entries.push(Entry {
            title: "Firmware settings".into(),
            options: String::new(),
            program: Program::FirmwareSetup,
        });
    }
    let mut default = 0;
    if !config.default.is_empty() {
        match config.find_default(entries.iter().map(|entry| entry.title.as_str())) {
            Some(position) => default = position,
            None => notice = format!("MENU.CFG: there is no entry {}", config.default),
        }
    }
    Some(Systems { entries, default, timeout: config.timeout, choice, notice })
}

/// An entry of MENU.CFG, or the file it lacks. None: it is for MyOS, which is not there.
fn configured(volumes: &[Volume], entry: &ConfigEntry, myos: Option<&(Volume, String)>) -> Result<Option<Entry>, String> {
    let title = entry.title.clone();
    let Some(path) = &entry.program else {
        return Ok(myos.map(|(volume, arguments)| {
            let options = format!("{arguments} {}", entry.options).trim().into();
            Entry { title, options, program: Program::MyOs(volume.clone()) }
        }));
    };
    let volume = find_file(volumes, path).ok_or(path)?;
    let mut initrd = Vec::new();
    for path in &entry.initrd {
        // Beside the kernel first
        let beside = volume.has(path).then_some(volume);
        initrd.push((beside.or_else(|| find_file(volumes, path)).ok_or(path)?.clone(), path.clone()));
    }
    let file = File { volume: volume.clone(), path: path.clone(), initrd, firmware: None };
    Ok(Some(Entry { title, options: entry.options.clone(), program: Program::File(file) }))
}

/// The kernels that installed systems announce in `loader/entries`. Their files are on the
/// volume of the entry; entries that lack one are left out.
fn loader_entries(volumes: &[Volume]) -> Vec<Entry> {
    let mut result = Vec::new();
    for volume in volumes {
        let directory = cstr16!("\\loader\\entries");
        let Some(files) = volume.files().and_then(|mut files| files.read_dir(directory).ok()) else { continue };
        let mut entries: Vec<LoaderEntry> = files
            .flatten()
            .filter(|info| info.is_regular_file())
            .filter_map(|info| {
                let name = format!("{}", info.file_name());
                let text = read_file(volume.handle, &format!("{directory}\\{name}")).ok()??;
                LoaderEntry::parse(&name, &text)
            })
            .filter(|entry| volume.has(&entry.program) && entry.initrd.iter().all(|path| volume.has(path)))
            .collect();
        entries.sort_by(LoaderEntry::compare);
        make_titles_different(&mut entries);
        result.extend(entries.into_iter().map(|entry| {
            let initrd = entry.initrd.into_iter().map(|path| (volume.clone(), path)).collect();
            let file = File { volume: volume.clone(), path: entry.program, initrd, firmware: None };
            Entry { title: entry.title, options: entry.options, program: Program::File(file) }
        }));
    }
    result
}

// --- Files --------------------------------------------------------------------

/// A filesystem the firmware can read.
#[derive(Clone)]
pub struct Volume {
    handle: Handle,
    device_path: Vec<u8>,
}

impl Volume {
    fn files(&self) -> Option<FileSystem> {
        open::<SimpleFileSystem>(self.handle).ok().map(FileSystem::new)
    }

    fn has(&self, path: &str) -> bool {
        let Ok(path) = CString16::try_from(path) else { return false };
        self.files().is_some_and(|mut files| files.metadata(&*path).is_ok_and(|info| info.is_regular_file()))
    }
}

/// All of them, the one the loader comes from first.
fn volumes(own: Option<Handle>) -> Vec<Volume> {
    let mut volumes: Vec<Volume> = boot::find_handles::<SimpleFileSystem>()
        .unwrap_or_default()
        .into_iter()
        .filter_map(|handle| Some(Volume { handle, device_path: open::<DevicePath>(handle).ok()?.as_bytes().to_vec() }))
        .collect();
    volumes.sort_by_key(|volume| Some(volume.handle) != own);
    volumes
}

fn find_file<'a>(volumes: &'a [Volume], path: &str) -> Option<&'a Volume> {
    volumes.iter().find(|volume| volume.has(path))
}

fn find_option<'a>(volumes: &'a [Volume], option: &BootOption) -> Option<&'a Volume> {
    volumes.iter().find(|volume| partition_of(&volume.device_path) == Some(option.partition) && volume.has(&option.path))
}

fn own_device() -> Option<Handle> {
    open::<LoadedImage>(boot::image_handle()).ok()?.device()
}

/// A text file; None if there is none.
fn read_file(volume: Handle, path: &str) -> Result<Option<String>, Status> {
    let path = CString16::try_from(path).map_err(|_| Status::INVALID_PARAMETER)?;
    let mut files = FileSystem::new(open::<SimpleFileSystem>(volume).map_err(|error| error.status())?);
    match files.read(&*path) {
        Ok(bytes) => Ok(Some(String::from_utf8_lossy(&bytes).into_owned())),
        Err(uefi::fs::Error::Io(error)) if error.uefi_error.status() == Status::NOT_FOUND => Ok(None),
        Err(uefi::fs::Error::Io(error)) => Err(error.uefi_error.status()),
        Err(_) => Err(Status::LOAD_ERROR),
    }
}

/// Shares the protocol with the drivers of the firmware. An exclusive open would stop them.
fn open<P: ProtocolPointer + ?Sized>(handle: Handle) -> uefi::Result<ScopedProtocol<P>> {
    // SAFETY: the loader is the only program that runs, and it disconnects no driver.
    unsafe {
        boot::open_protocol(
            OpenProtocolParams { handle, agent: boot::image_handle(), controller: None },
            OpenProtocolAttributes::GetProtocol,
        )
    }
}

/// The start of EFI_PCI_IO_PROTOCOL up to the reader of the configuration space.
#[repr(C)]
#[unsafe_protocol("4cf5b200-68b8-4ca5-9eec-b23e3f50029a")]
struct PciIo {
    poll_and_bars: [usize; 6],
    read_config: unsafe extern "efiapi" fn(*const PciIo, u32, u32, usize, *mut c_void) -> Status,
}

/// Lets the firmware find the drives of PCI controllers with a fitting class code. Never all
/// devices: that takes long and may switch on another screen.
fn connect_controllers(wanted: fn(u32) -> bool) {
    const WIDTH_32: u32 = 2;
    const CLASS: u32 = 8;
    for handle in boot::find_handles::<PciIo>().unwrap_or_default() {
        let Ok(device) = open::<PciIo>(handle) else { continue };
        let mut class = 0u32;
        // SAFETY: reads one register into a variable of its size.
        let status = unsafe { (device.read_config)(&*device, WIDTH_32, CLASS, 1, (&raw mut class).cast()) };
        drop(device);
        if status == Status::SUCCESS && wanted(class) {
            let _ = boot::connect_controller(handle, None, None, true);
        }
    }
}

// --- Entries of the firmware --------------------------------------------------

/// The installed systems in the order of the firmware, without this loader, wherever it is.
fn boot_options() -> Vec<(u16, BootOption)> {
    let own = open::<LoadedImage>(boot::image_handle()).ok().and_then(|image| {
        let device = open::<DevicePath>(image.device()?).ok()?;
        Some((partition_of(device.as_bytes())?, file_of(image.file_path()?.as_bytes())))
    });
    let mut options: Vec<(u16, BootOption)> = Vec::new();
    for number in variable(cstr16!("BootOrder")).unwrap_or_default().chunks_exact(2) {
        let number = u16::from_le_bytes([number[0], number[1]]);
        let Some(option) = boot_option(number) else { continue };
        let is_own = own.as_ref().is_some_and(|(partition, path)| {
            *partition == option.partition && path.eq_ignore_ascii_case(&option.path)
        });
        let is_loader = is_own || option.path.eq_ignore_ascii_case(INSTALLED_LOADER);
        if !is_loader && !options.iter().any(|(_, other)| *other == option) {
            options.push((number, option));
        }
    }
    options
}

/// Some firmware moves the boot entries of others down at every start. An installed loader that
/// is not the first one asks to be started next time too. Called when a system starts, so a
/// loader that fails before that leaves the way to the next boot entry open.
pub fn stay_first() {
    let Some(own) = variable(cstr16!("BootCurrent")) else { return };
    let first = variable(cstr16!("BootOrder")).is_some_and(|order| order.starts_with(&own));
    if own.len() != 2 || first || variable(cstr16!("BootNext")).is_some() {
        return;
    }
    let number = u16::from_le_bytes([own[0], own[1]]);
    // Not when it runs from a USB drive: that is the choice of one start
    if boot_option(number).is_some_and(|option| option.path.eq_ignore_ascii_case(INSTALLED_LOADER)) {
        let _ = set_variable(cstr16!("BootNext"), &own);
    }
}

fn boot_option(number: u16) -> Option<BootOption> {
    let name = CString16::try_from(format!("Boot{number:04X}").as_str()).ok()?;
    BootOption::parse(&variable(&name)?)
}

fn variable(name: &CStr16) -> Option<Vec<u8>> {
    runtime::get_variable_boxed(name, &VariableVendor::GLOBAL_VARIABLE).ok().map(|(bytes, _)| bytes.into_vec())
}

fn number_variable(name: &CStr16) -> u64 {
    variable(name).and_then(|bytes| Some(u64::from_le_bytes(bytes.get(..8)?.try_into().ok()?))).unwrap_or(0)
}

fn set_variable(name: &CStr16, bytes: &[u8]) -> uefi::Result {
    let attributes =
        VariableAttributes::NON_VOLATILE | VariableAttributes::BOOTSERVICE_ACCESS | VariableAttributes::RUNTIME_ACCESS;
    runtime::set_variable(name, &VariableVendor::GLOBAL_VARIABLE, attributes, bytes)
}

fn setup_supported() -> bool {
    number_variable(cstr16!("OsIndicationsSupported")) & BOOT_TO_FIRMWARE_UI != 0
}

fn restart_into_setup() -> Result<(), Status> {
    let wishes = number_variable(cstr16!("OsIndications")) | BOOT_TO_FIRMWARE_UI;
    set_variable(cstr16!("OsIndications"), &wishes.to_le_bytes()).map_err(|error| error.status())?;
    runtime::reset(ResetType::COLD, Status::SUCCESS, None)
}

// --- Starting -----------------------------------------------------------------

impl File {
    fn start(&self, options: &str) -> Result<(), Status> {
        if let Some((number, _)) = self.firmware
            && self.path.eq_ignore_ascii_case(WINDOWS)
            && bitlocker_in_use()
        {
            // The TPM gives the key of the drive only if nothing else ran before Windows, else
            // Windows asks for the recovery key. So the firmware starts it, once.
            set_variable(cstr16!("BootNext"), &number.to_le_bytes()).map_err(|error| error.status())?;
            runtime::reset(ResetType::COLD, Status::SUCCESS, None);
        }

        let initrd = self.read_initrd()?;
        let path = path_to_file(&self.volume.device_path, &self.path).ok_or(Status::INVALID_PARAMETER)?;
        let device_path = <&DevicePath>::try_from(&path[..]).map_err(|_| Status::INVALID_PARAMETER)?;
        let source = LoadImageSource::FromDevicePath { device_path, boot_policy: BootPolicy::BootSelection };
        let image = boot::load_image(boot::image_handle(), source).map_err(|error| error.status())?;

        let data = match &self.firmware {
            Some((_, data)) => data.clone(),
            None if options.is_empty() => Vec::new(),
            None => options.encode_utf16().chain([0]).flat_map(u16::to_le_bytes).collect(),
        };
        if !data.is_empty() {
            let mut loaded = open::<LoadedImage>(image).map_err(|error| error.status())?;
            // SAFETY: data lives until the program has ended.
            unsafe { loaded.set_load_options(data.as_ptr(), data.len() as u32) };
        }
        let _initrd = initrd.as_deref().map(InitrdProtocol::install).transpose()?;
        boot::start_image(image).map_err(|error| error.status())
    }

    /// All initrd files in a row, each on a boundary of 4 bytes, as the kernel expects them.
    fn read_initrd(&self) -> Result<Option<Vec<u8>>, Status> {
        let mut all = Vec::new();
        for (volume, path) in &self.initrd {
            let path = CString16::try_from(path.as_str()).map_err(|_| Status::INVALID_PARAMETER)?;
            let bytes = volume.files().and_then(|mut files| files.read(&*path).ok()).ok_or(Status::DEVICE_ERROR)?;
            if all.is_empty() {
                all = bytes;
            } else {
                all.extend_from_slice(&bytes);
            }
            all.resize(all.len().next_multiple_of(4), 0);
        }
        Ok((!all.is_empty()).then_some(all))
    }
}

/// BitLocker marks the first block of its partition.
fn bitlocker_in_use() -> bool {
    boot::find_handles::<BlockIO>().unwrap_or_default().into_iter().any(|handle| {
        let Ok(device) = open::<BlockIO>(handle) else { return false };
        let media = device.media();
        let size = media.block_size() as usize;
        if !media.is_logical_partition() || !media.is_media_present() || !(512..=4096).contains(&size) {
            return false;
        }
        // Whole pages, for the alignment some controllers want
        let Ok(page) = boot::allocate_pages(boot::AllocateType::AnyPages, boot::MemoryType::LOADER_DATA, 1) else {
            return false;
        };
        let block = unsafe {
            page.as_ptr().write_bytes(0, 4096);
            core::slice::from_raw_parts_mut(page.as_ptr(), size)
        };
        let found = device.read_blocks(media.media_id(), 0, block).is_ok() && block[3..11] == *b"-FVE-FS-";
        let _ = unsafe { boot::free_pages(page, 1) };
        found
    })
}

/// How the EFI stub of Linux (5.8 or newer) gets its initrd: LoadFile2 on a handle whose
/// device path is a well-known vendor node.
#[repr(C)]
struct InitrdProtocol {
    protocol: LoadFile2Protocol,
    data: *const u8,
    length: usize,
}

#[repr(C)]
struct InitrdPath {
    header: [u8; 4],
    vendor: Guid,
    end: [u8; 4],
}

static INITRD_PATH: InitrdPath =
    InitrdPath { header: [4, 3, 20, 0], vendor: guid!("5568e427-68fc-4f3d-ac74-ca555231cc68"), end: END_NODE };

/// The protocols stay until this is dropped; the initrd must live longer.
struct InstalledInitrd<'a> {
    handle: Handle,
    protocol: alloc::boxed::Box<InitrdProtocol>,
    _data: core::marker::PhantomData<&'a [u8]>,
}

impl InitrdProtocol {
    fn install(data: &[u8]) -> Result<InstalledInitrd<'_>, Status> {
        let protocol = alloc::boxed::Box::new(Self {
            protocol: LoadFile2Protocol { load_file: load_initrd },
            data: data.as_ptr(),
            length: data.len(),
        });
        // SAFETY: both interfaces live until InstalledInitrd takes them off the handle.
        unsafe {
            let path = (&raw const INITRD_PATH).cast();
            let handle = boot::install_protocol_interface(None, &DevicePathProtocol::GUID, path)
                .map_err(|error| error.status())?;
            let interface = (&raw const *protocol).cast();
            if let Err(error) = boot::install_protocol_interface(Some(handle), &LoadFile2Protocol::GUID, interface) {
                let _ = boot::uninstall_protocol_interface(handle, &DevicePathProtocol::GUID, path);
                return Err(error.status());
            }
            Ok(InstalledInitrd { handle, protocol, _data: core::marker::PhantomData })
        }
    }
}

impl Drop for InstalledInitrd<'_> {
    fn drop(&mut self) {
        let interface = (&raw const *self.protocol).cast();
        // SAFETY: the interfaces that install() put there.
        unsafe {
            let _ = boot::uninstall_protocol_interface(self.handle, &LoadFile2Protocol::GUID, interface);
            let path = (&raw const INITRD_PATH).cast();
            let _ = boot::uninstall_protocol_interface(self.handle, &DevicePathProtocol::GUID, path);
        }
    }
}

unsafe extern "efiapi" fn load_initrd(
    this: *mut LoadFile2Protocol,
    _path: *const DevicePathProtocol,
    boot_policy: bool,
    size: *mut usize,
    buffer: *mut c_void,
) -> Status {
    if boot_policy {
        return Status::UNSUPPORTED;
    }
    if this.is_null() || size.is_null() {
        return Status::INVALID_PARAMETER;
    }
    // SAFETY: `this` is the first field of the installed InitrdProtocol, and the caller
    // gives a buffer of *size bytes.
    unsafe {
        let initrd = &*this.cast::<InitrdProtocol>();
        let room = size.replace(initrd.length);
        if buffer.is_null() || room < initrd.length {
            return Status::BUFFER_TOO_SMALL;
        }
        core::ptr::copy_nonoverlapping(initrd.data, buffer.cast(), initrd.length);
    }
    Status::SUCCESS
}
