//! UEFI page allocations retained for the x86_64 transition.
use core::{marker::PhantomData, ptr::NonNull};
use uefi::{
    Status,
    boot::{self, AllocateType, MemoryType},
};

pub const PAGE_SIZE: u64 = 4096;

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub enum AllocationError {
    ZeroPages,
    SizeOverflow,
    Firmware(Status),
}

pub struct PageAllocation {
    base: NonNull<u8>,
    pages: usize,
    _not_send: PhantomData<*mut ()>,
}

impl PageAllocation {
    pub fn allocate(pages: usize) -> Result<Self, AllocationError> {
        if pages == 0 {
            return Err(AllocationError::ZeroPages);
        }
        let base = boot::allocate_pages(AllocateType::AnyPages, MemoryType::LOADER_DATA, pages)
            .map_err(|error| AllocationError::Firmware(error.status()))?;
        Ok(Self {
            base,
            pages,
            _not_send: PhantomData,
        })
    }

    pub fn physical_start(&self) -> u64 {
        self.base.as_ptr() as u64
    }
    pub fn length(&self) -> u64 {
        (self.pages as u64) * PAGE_SIZE
    }
    pub fn pages(&self) -> usize {
        self.pages
    }
    pub fn as_mut_ptr<T>(&mut self) -> *mut T {
        self.base.as_ptr().cast()
    }

    /// Transfers this allocation into a non-freeing handle for the post-EBS
    /// phase. The returned value intentionally has no Drop implementation:
    /// UEFI Boot Services are unavailable after ExitBootServices succeeds.
    /// Call only when the caller has committed to retaining the pages.
    pub fn into_retained(self) -> RetainedPageAllocation {
        let retained = RetainedPageAllocation {
            physical_start: self.physical_start(),
            pages: self.pages,
        };
        core::mem::forget(self);
        retained
    }
}

/// Allocation identity retained across ExitBootServices. Dropping this value
/// never calls firmware and never returns the pages to an allocator.
#[derive(Clone, Copy, Debug, Eq, PartialEq)]
pub struct RetainedPageAllocation {
    physical_start: u64,
    pages: usize,
}

impl RetainedPageAllocation {
    pub const fn physical_start(self) -> u64 {
        self.physical_start
    }
    pub const fn pages(self) -> usize {
        self.pages
    }
    pub const fn length(self) -> u64 {
        (self.pages as u64) * PAGE_SIZE
    }
}

impl Drop for PageAllocation {
    fn drop(&mut self) {
        // The allocation must be intentionally leaked before a successful
        // ExitBootServices. Until then, Drop safely returns it to Boot Services.
        let _ = unsafe { boot::free_pages(self.base, self.pages) };
    }
}
