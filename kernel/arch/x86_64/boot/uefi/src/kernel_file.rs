//! Bounded kernel-file loading from the filesystem hosting this UEFI image.
//!
//! This stage keeps file bytes in UEFI LoaderData memory. The caller must
//! finish parsing/copying required data before ExitBootServices.

use core::ptr::NonNull;

use uefi::{
    Status,
    boot::{self, MemoryType},
    cstr16,
    proto::media::file::{File, FileInfo, FileType},
};

pub const KERNEL_PATH: &uefi::CStr16 = cstr16!("\\EFI\\MyOS\\KERNEL.ELF");
pub const MAX_KERNEL_FILE_SIZE: usize = 64 * 1024 * 1024;
const FILE_INFO_BUFFER_SIZE: usize = 1024;

/// Owns a kernel file buffer allocated as EFI_LOADER_DATA.
/// It must be dropped before ExitBootServices.
pub struct LoadedKernel {
    ptr: NonNull<u8>,
    len: usize,
}

impl LoadedKernel {
    pub fn as_bytes(&self) -> &[u8] {
        // SAFETY: initialized allocation remains owned by self.
        unsafe { core::slice::from_raw_parts(self.ptr.as_ptr(), self.len) }
    }

    pub const fn len(&self) -> usize {
        self.len
    }
    pub const fn is_empty(&self) -> bool {
        self.len == 0
    }
}

impl Drop for LoadedKernel {
    fn drop(&mut self) {
        // SAFETY: pointer came from allocate_pool and is freed exactly once,
        // while UEFI Boot Services are active.
        let _ = unsafe { boot::free_pool(self.ptr) };
    }
}

/// Loads a regular file from the filesystem associated with BOOTX64.EFI.
pub fn load_kernel(path: &uefi::CStr16) -> Result<LoadedKernel, Status> {
    let mut filesystem =
        boot::get_image_file_system(boot::image_handle()).map_err(|_| Status::NOT_FOUND)?;
    let mut root = filesystem.open_volume().map_err(|_| Status::DEVICE_ERROR)?;
    let handle = root
        .open(
            path,
            uefi::proto::media::file::FileMode::Read,
            uefi::proto::media::file::FileAttribute::empty(),
        )
        .map_err(|_| Status::NOT_FOUND)?;

    let mut file = match handle.into_type().map_err(|_| Status::LOAD_ERROR)? {
        FileType::Regular(file) => file,
        FileType::Dir(_) => return Err(Status::LOAD_ERROR),
    };

    // FileInfo requires 8-byte alignment; this u64-backed buffer provides it.
    let mut info_storage = [0u64; FILE_INFO_BUFFER_SIZE / 8];
    let info_buffer = unsafe {
        core::slice::from_raw_parts_mut(
            info_storage.as_mut_ptr().cast::<u8>(),
            FILE_INFO_BUFFER_SIZE,
        )
    };
    let info = file
        .get_info::<FileInfo>(info_buffer)
        .map_err(|_| Status::LOAD_ERROR)?;

    let file_size = usize::try_from(info.file_size()).map_err(|_| Status::LOAD_ERROR)?;
    if !(64..=MAX_KERNEL_FILE_SIZE).contains(&file_size) {
        return Err(Status::LOAD_ERROR);
    }

    let buffer = boot::allocate_pool(MemoryType::LOADER_DATA, file_size)
        .map_err(|_| Status::OUT_OF_RESOURCES)?;
    let loaded = LoadedKernel {
        ptr: buffer,
        len: file_size,
    };

    let destination = unsafe {
        loaded.ptr.as_ptr().write_bytes(0, loaded.len);
        core::slice::from_raw_parts_mut(loaded.ptr.as_ptr(), loaded.len)
    };
    let mut offset = 0usize;
    while offset < destination.len() {
        let count = file
            .read(&mut destination[offset..])
            .map_err(|_| Status::DEVICE_ERROR)?;
        if count == 0 {
            return Err(Status::LOAD_ERROR);
        }
        offset = offset.checked_add(count).ok_or(Status::LOAD_ERROR)?;
    }

    Ok(loaded)
}

/// Read the optional bounded MyOS command line beside the kernel.
pub fn load_arguments() -> Result<([u8; 256], usize), Status> {
    let mut fs = boot::get_image_file_system(boot::image_handle()).map_err(|_| Status::NOT_FOUND)?;
    let mut root = fs.open_volume().map_err(|_| Status::DEVICE_ERROR)?;
    use uefi::proto::media::file::{FileAttribute, FileMode};
    let mut bytes = [0; 256];
    let handle = match root.open(cstr16!("\\EFI\\MyOS\\BOOT.CFG"), FileMode::Read, FileAttribute::empty()) {
        Ok(handle) => handle,
        Err(error) if error.status() == Status::NOT_FOUND => return Ok((bytes, 0)),
        Err(error) => return Err(error.status()),
    };
    let FileType::Regular(mut file) = handle.into_type().map_err(|_| Status::LOAD_ERROR)? else {
        return Err(Status::LOAD_ERROR);
    };
    let mut len = 0;
    while len < bytes.len() {
        let count = file.read(&mut bytes[len..]).map_err(|_| Status::DEVICE_ERROR)?;
        if count == 0 { break; }
        len += count;
    }
    if len == bytes.len() { return Err(Status::BAD_BUFFER_SIZE); }
    while len > 0 && matches!(bytes[len - 1], b'\r' | b'\n') { len -= 1; }
    if !bytes[..len].iter().all(|b| (b' '..=b'~').contains(b)) {
        return Err(Status::LOAD_ERROR);
    }
    Ok((bytes, len))
}
