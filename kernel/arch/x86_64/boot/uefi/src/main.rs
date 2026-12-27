#![no_main]
#![no_std]

extern crate alloc;

mod enter;
mod handoff;
mod menu;
mod systems;

use uefi::{Handle, Status, prelude::*};

/// For the menu. Nothing may be allocated or freed after ExitBootServices.
#[global_allocator]
static ALLOCATOR: uefi::allocator::Allocator = uefi::allocator::Allocator;

// Keep the panic implementation in the UEFI executable rather than the
// reusable library dependency. This lets the library's host unit-test harness
// link std without a duplicate panic_impl lang item.
#[panic_handler]
fn panic(_info: &core::panic::PanicInfo<'_>) -> ! {
    loop {
        unsafe {
            core::arch::asm!("cli; hlt", options(nomem, nostack));
        }
    }
}

use veldan_uefi_x86_64::{
    descriptor_tables::{DescriptorTableExtents, EarlyDescriptorTables, StackRange},
    elf::ElfImage,
    elf_loader::ElfLoadPlan,
    exception_handlers,
    kernel_file::{KERNEL_PATH, load_kernel},
    machine_state::{DescriptorTableRegister, MachineStateSnapshot},
    memory_map::{MemoryMapSnapshot, ReservationKind, TransitionMemoryPlan},
    paging::{PagePermissions, PageTableBuilder, active_pat_is_usable, validated_mtrr_state},
    transition_mapping::{MappingKind, TransitionMappingPlan},
    transition_resources::PageAllocation,
    ubs::{
        initial::InitialValidationScratch,
        x86_64::{ArchitectureStateMetadata, encode_architecture_state},
    },
};

#[entry]
fn main() -> Status {
    menu::run()
}

/// Starts the MyOS kernel of this volume through UBS. Returns only if that failed; then everything it
/// allocated is free again.
fn start_myos(volume: Handle, arguments: &str) -> Status {
    // The limits of the UBS record of the command line
    if arguments.len() > 255 {
        return Status::BAD_BUFFER_SIZE;
    }
    if !arguments.bytes().all(|byte| (b' '..=b'~').contains(&byte)) {
        return Status::INVALID_PARAMETER;
    }
    let rsdp = uefi::system::with_config_table(|tables| {
        let table = tables
            .iter()
            .find(|t| t.guid == uefi::table::cfg::ACPI2_GUID)?;
        if table.address.is_null() {
            return None;
        }
        // UEFI ACPI 2.0 configuration table points to a firmware-owned RSDP.
        let bytes = unsafe { core::slice::from_raw_parts(table.address.cast::<u8>(), 36) };
        veldan_uefi_x86_64::ubs::initial::checked_rsdp(bytes)
    });
    let graphics = veldan_uefi_x86_64::graphics_discovery::observe();
    let kernel = match load_kernel(volume, KERNEL_PATH) {
        Ok(kernel) => kernel,
        Err(status) => return status,
    };

    let image = match ElfImage::parse(kernel.as_bytes()) {
        Ok(image) => image,
        Err(_) => return Status::LOAD_ERROR,
    };

    // Enforce the initial relocation-free, identity-linked, W^X load policy.
    // The plan is bounded and rejects relocation, W^X, and page-overlap hazards.
    let plan = match ElfLoadPlan::build(&image) {
        Ok(plan) => plan,
        Err(_) => return Status::LOAD_ERROR,
    };

    // Allocate each PT_LOAD at its specified identity-mapped physical address,
    // copy its file bytes, and zero the remainder of its memory extent.
    // Failure paths before ExitBootServices release all segment allocations.
    let _loaded_image = match plan.allocate_and_load(kernel.as_bytes()) {
        Ok(image) => image,
        Err(status) => return status,
    };

    // The ELF bytes are no longer needed after all PT_LOAD segments have
    // been copied into their final allocations. Free this pool before taking
    // the observational memory-map snapshot.
    drop(kernel);

    // Allocate stable backing pages for the initial stack and descriptor state.
    // The descriptor table object is placed in its own page; its TSS descriptor
    // is built against the actual TSS field address inside that allocation.
    let entry_stack_allocation = match PageAllocation::allocate(64) {
        Ok(allocation) => allocation,
        Err(_) => return Status::OUT_OF_RESOURCES,
    };
    let entry_stack = StackRange {
        base: entry_stack_allocation.physical_start(),
        length: entry_stack_allocation.length(),
    };

    let ist_allocations = [
        match PageAllocation::allocate(1) {
            Ok(a) => a,
            Err(_) => return Status::OUT_OF_RESOURCES,
        },
        match PageAllocation::allocate(1) {
            Ok(a) => a,
            Err(_) => return Status::OUT_OF_RESOURCES,
        },
        match PageAllocation::allocate(1) {
            Ok(a) => a,
            Err(_) => return Status::OUT_OF_RESOURCES,
        },
        match PageAllocation::allocate(1) {
            Ok(a) => a,
            Err(_) => return Status::OUT_OF_RESOURCES,
        },
    ];
    let ist_stacks = [
        StackRange {
            base: ist_allocations[0].physical_start(),
            length: ist_allocations[0].length(),
        },
        StackRange {
            base: ist_allocations[1].physical_start(),
            length: ist_allocations[1].length(),
        },
        StackRange {
            base: ist_allocations[2].physical_start(),
            length: ist_allocations[2].length(),
        },
        StackRange {
            base: ist_allocations[3].physical_start(),
            length: ist_allocations[3].length(),
        },
    ];

    let mut descriptor_allocation = match PageAllocation::allocate(1) {
        Ok(allocation) => allocation,
        Err(_) => return Status::OUT_OF_RESOURCES,
    };
    let descriptor_base = descriptor_allocation.physical_start();
    let descriptor_extents = match DescriptorTableExtents::for_allocation(descriptor_base) {
        Some(extents) => extents,
        None => return Status::LOAD_ERROR,
    };
    let tss_address = descriptor_extents.tss_base;
    let handler_addresses = exception_handlers::handler_addresses();
    let descriptors =
        match EarlyDescriptorTables::build(tss_address, entry_stack, ist_stacks, handler_addresses)
        {
            Ok(tables) => tables,
            Err(_) => return Status::LOAD_ERROR,
        };
    if descriptors
        .validate_encoding(
            tss_address,
            entry_stack,
            ist_stacks,
            handler_addresses,
            false,
        )
        .is_err()
    {
        return Status::LOAD_ERROR;
    }
    unsafe {
        descriptor_allocation
            .as_mut_ptr::<EarlyDescriptorTables>()
            .write(descriptors);
    }

    let mut handoff_allocation = match PageAllocation::allocate(handoff::PAGES) {
        Ok(allocation) => allocation,
        Err(_) => return Status::OUT_OF_RESOURCES,
    };
    let handoff_base = handoff_allocation.physical_start();
    let handoff_length = handoff_allocation.length();
    let scratch_pages = core::mem::size_of::<InitialValidationScratch<'_>>().div_ceil(4096);
    let mut validation_allocation = match PageAllocation::allocate(scratch_pages) {
        Ok(allocation) => allocation,
        Err(_) => return Status::OUT_OF_RESOURCES,
    };
    let scratch = validation_allocation.as_mut_ptr::<u8>();
    // Capture and structurally validate the firmware memory map after all
    // current loader allocations. This is only a snapshot: any later
    // allocation/protocol call can invalidate it, so it is not an EBS map key.
    let firmware_map = match uefi::boot::memory_map(uefi::boot::MemoryType::LOADER_DATA) {
        Ok(map) => map,
        Err(_) => return Status::OUT_OF_RESOURCES,
    };
    let memory_snapshot = match MemoryMapSnapshot::capture(&firmware_map) {
        Ok(snapshot) => snapshot,
        Err(_) => return Status::LOAD_ERROR,
    };

    // Capture the live firmware RSP before any further calls can obscure
    // which descriptor backs the active UEFI stack. UEFI does not expose an
    // exact stack extent, so the entire containing BootServicesData descriptor
    // is the conservative mapping and reservation unit.
    let active_rsp: u64;
    unsafe {
        core::arch::asm!("mov {}, rsp", out(reg) active_rsp, options(nomem, nostack, preserves_flags));
    }
    let active_stack_region = match memory_snapshot.region_containing(active_rsp) {
        Some(region)
            if region.kind
                == veldan_uefi_x86_64::memory_map::MemoryRegionKind::BootServicesData =>
        {
            region
        }
        _ => return Status::LOAD_ERROR,
    };

    // Record every live resource that must survive the transition.
    let mut transition_plan = TransitionMemoryPlan::new();
    for index in 0.._loaded_image.segment_count() {
        let Some((physical_start, length)) = _loaded_image.allocation_range(index) else {
            return Status::LOAD_ERROR;
        };
        if transition_plan
            .reserve(
                &memory_snapshot,
                ReservationKind::KernelImage,
                physical_start,
                length,
            )
            .is_err()
        {
            return Status::LOAD_ERROR;
        }
    }

    for (kind, allocation) in [
        (ReservationKind::KernelEntryStack, &entry_stack_allocation),
        (ReservationKind::DescriptorTables, &descriptor_allocation),
        (ReservationKind::HandoffRecords, &handoff_allocation),
    ] {
        if transition_plan
            .reserve(
                &memory_snapshot,
                kind,
                allocation.physical_start(),
                allocation.length(),
            )
            .is_err()
        {
            return Status::LOAD_ERROR;
        }
    }
    for allocation in &ist_allocations {
        if transition_plan
            .reserve(
                &memory_snapshot,
                ReservationKind::ExceptionStack,
                allocation.physical_start(),
                allocation.length(),
            )
            .is_err()
        {
            return Status::LOAD_ERROR;
        }
    }

    // Preserve the complete firmware stack descriptor. The exact stack
    // bounds are not published by UEFI; retaining the whole descriptor avoids
    // an unsafe guessed lower bound and keeps the memory allocator from
    // reclaiming adjacent pages that may be used by firmware stack growth.
    if transition_plan
        .reserve(
            &memory_snapshot,
            ReservationKind::ActiveStack,
            active_stack_region.physical_start,
            active_stack_region.length,
        )
        .is_err()
    {
        return Status::LOAD_ERROR;
    }

    // Discover the currently executing PE/COFF image through the standard
    // EFI_LOADED_IMAGE_PROTOCOL. The image must remain mapped after the CR3
    // transition because this code contains the final transition and fault stubs.
    let loaded_image_protocol = match uefi::boot::open_protocol_exclusive::<
        uefi::proto::loaded_image::LoadedImage,
    >(uefi::boot::image_handle())
    {
        Ok(protocol) => protocol,
        Err(_) => return Status::LOAD_ERROR,
    };
    let (loader_image_base, loader_image_size) = loaded_image_protocol.info();
    drop(loaded_image_protocol);
    let loader_image = match unsafe {
        veldan_uefi_x86_64::loader_image::LoaderImageLayout::parse(
            loader_image_base.cast::<u8>(),
            loader_image_size,
        )
    } {
        Ok(layout) => layout,
        Err(_) => return Status::LOAD_ERROR,
    };

    // Build the currently-known identity mapping inventory. This remains
    // deliberately separate from PageTableBuilder until every live firmware
    // dependency and the final handoff buffers have explicit extents.
    let mut transition_mappings = TransitionMappingPlan::new();
    for index in 0..plan.segment_count() {
        let Some(segment) = plan.segment(index) else {
            return Status::LOAD_ERROR;
        };
        let rounded = match (segment.memory_size as u64).checked_add(4095) {
            Some(value) => value & !4095,
            None => return Status::LOAD_ERROR,
        };
        let permissions = if segment.flags & 1 != 0 {
            PagePermissions::READ_EXECUTE
        } else if segment.flags & 2 != 0 {
            PagePermissions::READ_WRITE
        } else {
            PagePermissions::READ_ONLY
        };
        let kind = if segment.flags & 1 != 0 {
            MappingKind::KernelText
        } else if segment.flags & 2 != 0 {
            MappingKind::KernelData
        } else {
            MappingKind::KernelReadOnly
        };
        if transition_mappings
            .add_identity(segment.virtual_address, rounded, permissions, kind)
            .is_err()
        {
            return Status::LOAD_ERROR;
        }
    }

    if transition_mappings
        .add_identity(
            entry_stack.base,
            entry_stack.length,
            PagePermissions::READ_WRITE,
            MappingKind::KernelEntryStack,
        )
        .is_err()
    {
        return Status::LOAD_ERROR;
    }
    if transition_mappings
        .add_identity(
            descriptor_allocation.physical_start(),
            descriptor_allocation.length(),
            PagePermissions::READ_ONLY,
            MappingKind::DescriptorTables,
        )
        .is_err()
    {
        return Status::LOAD_ERROR;
    }
    for allocation in &ist_allocations {
        if transition_mappings
            .add_identity(
                allocation.physical_start(),
                allocation.length(),
                PagePermissions::READ_WRITE,
                MappingKind::ExceptionStack,
            )
            .is_err()
        {
            return Status::LOAD_ERROR;
        }
    }

    // The active UEFI stack is firmware-owned writable data. Map the full
    // containing descriptor because its exact stack extent is not discoverable.
    if transition_mappings
        .add_identity(
            active_stack_region.physical_start,
            active_stack_region.length,
            PagePermissions::READ_WRITE,
            MappingKind::ActiveStack,
        )
        .is_err()
    {
        return Status::LOAD_ERROR;
    }

    // Map every page of the executing UEFI image using permissions derived
    // from its in-memory PE section table. The parser rejects shared-page
    // ambiguity and writable-executable sections rather than weakening W^X.
    if loader_image
        .add_to_transition_plan(&mut transition_mappings)
        .is_err()
    {
        return Status::LOAD_ERROR;
    }
    for index in 0..loader_image.len() {
        let Some(section) = loader_image.section(index) else {
            return Status::LOAD_ERROR;
        };
        if transition_plan
            .reserve(
                &memory_snapshot,
                ReservationKind::LoaderImage,
                section.virtual_start,
                section.length,
            )
            .is_err()
        {
            return Status::LOAD_ERROR;
        }
    }

    if transition_mappings
        .add_identity(
            handoff_base,
            handoff_length,
            PagePermissions::READ_ONLY,
            MappingKind::HandoffData,
        )
        .is_err()
    {
        return Status::LOAD_ERROR;
    }
    let Some(handler_section) = (0..loader_image.len())
        .filter_map(|index| loader_image.section(index))
        .find(|section| {
            section.permissions.executable
                && handler_addresses.iter().all(|&address| {
                    address >= section.virtual_start
                        && address < section.virtual_start + section.length
                })
        })
    else {
        return Status::LOAD_ERROR;
    };
    // This feature selects a specific, explicitly configured QEMU/OVMF
    // machine contract. Generic UEFI does not promise GOP memory lifetime.
    let framebuffer = if cfg!(feature = "qemu-framebuffer") {
        graphics.filter(|fb| fb.base.is_multiple_of(4096) && fb.size.is_multiple_of(4096))
    } else {
        None
    };
    if let Some(fb) = framebuffer
        && transition_mappings
            .add_identity(
                fb.base,
                fb.size,
                PagePermissions::READ_WRITE,
                MappingKind::Framebuffer,
            )
            .is_err()
    {
        return Status::UNSUPPORTED;
    }

    // Size the page-table arena to a fixed point that includes the tables
    // required to identity-map the arena itself. This avoids an undersized
    // arena caused by the self-hosting dependency.
    let page_table_pages = match transition_mappings.required_table_pages_with_arena_upper_bound() {
        Ok(pages) if pages > 0 => pages,
        _ => return Status::LOAD_ERROR,
    };
    let mut page_table_allocation = match PageAllocation::allocate(page_table_pages) {
        Ok(allocation) => allocation,
        Err(_) => return Status::OUT_OF_RESOURCES,
    };
    if transition_mappings
        .add_identity(
            page_table_allocation.physical_start(),
            page_table_allocation.length(),
            PagePermissions::READ_WRITE,
            MappingKind::PageTableArena,
        )
        .is_err()
    {
        return Status::LOAD_ERROR;
    }

    // The earlier snapshot predates the arena allocation. Take a fresh
    // observational snapshot so its new LoaderData extent is validated against
    // the actual current firmware map before it enters the reservation ledger.
    let arena_firmware_map = match uefi::boot::memory_map(uefi::boot::MemoryType::LOADER_DATA) {
        Ok(map) => map,
        Err(_) => return Status::OUT_OF_RESOURCES,
    };
    let arena_memory_snapshot = match MemoryMapSnapshot::capture(&arena_firmware_map) {
        Ok(snapshot) => snapshot,
        Err(_) => return Status::LOAD_ERROR,
    };
    if transition_plan
        .reserve(
            &arena_memory_snapshot,
            ReservationKind::PageTables,
            page_table_allocation.physical_start(),
            page_table_allocation.length(),
        )
        .is_err()
    {
        return Status::LOAD_ERROR;
    }

    // Build the complete currently-known four-level hierarchy in the retained
    // arena. NX must already be supported and enabled by firmware; this stage
    // deliberately refuses to modify EFER or CR3 while firmware dependencies
    // and the final UBS handoff are still being closed.
    if !veldan_uefi_x86_64::paging::four_level_paging_is_active()
        || !veldan_uefi_x86_64::paging::nx_is_enabled()
        || !active_pat_is_usable()
        || validated_mtrr_state().is_none()
    {
        return Status::UNSUPPORTED;
    }
    let physical_address_bits = match veldan_uefi_x86_64::paging::physical_address_bits() {
        Some(bits) => bits,
        None => return Status::UNSUPPORTED,
    };
    if transition_mappings
        .validate_physical_address_bits(physical_address_bits)
        .is_err()
    {
        return Status::LOAD_ERROR;
    }
    let arena_words = match page_table_pages.checked_mul(512) {
        Some(words) => words,
        None => return Status::OUT_OF_RESOURCES,
    };
    // SAFETY: PageAllocation owns a contiguous, page-aligned allocation of
    // page_table_pages pages and the mutable borrow is unique.
    let arena_slice = unsafe {
        let base = page_table_allocation.as_mut_ptr::<u64>();
        base.write_bytes(0, arena_words);
        core::slice::from_raw_parts_mut(base, arena_words)
    };
    let mut page_table_builder =
        match PageTableBuilder::new(arena_slice, page_table_allocation.physical_start(), true) {
            Ok(builder) => builder,
            Err(_) => return Status::LOAD_ERROR,
        };
    if transition_mappings
        .populate(&mut page_table_builder)
        .is_err()
    {
        return Status::LOAD_ERROR;
    }
    let page_table_layout = page_table_builder.layout();
    if page_table_layout.used_pages == 0
        || page_table_layout.used_pages > page_table_pages
        || page_table_layout.capacity_pages != page_table_pages
        || page_table_layout.root_physical_address != page_table_allocation.physical_start()
        || page_table_layout
            .used_length()
            .is_none_or(|length| length > page_table_allocation.length())
    {
        return Status::LOAD_ERROR;
    }

    // The hierarchy's exact used extent and CR3 root are now known. The
    // allocation remains larger when the fixed-point upper bound exceeded
    // actual use; the complete arena is still reserved and mapped, while a
    // future RDR can describe the used table extent precisely.
    let mut state = unsafe { MachineStateSnapshot::capture() };
    let Some(bridge) = enter::Bridge::new(state.cs, descriptors.idt) else {
        return Status::UNSUPPORTED;
    };
    if !enter::cpu_supported(state.cr4) {
        return Status::UNSUPPORTED;
    }
    let Some(apic_id) = enter::boot_apic_id() else {
        return Status::UNSUPPORTED;
    };
    let Some(mtrr) = veldan_uefi_x86_64::paging::read_mtrr_snapshot() else {
        return Status::UNSUPPORTED;
    };
    state.cr0 = (state.cr0 & !0x6004_000c) | 0x8001_0033;
    state.cr3 = page_table_layout.root_physical_address;
    state.cr4 = 0x60;
    state.efer &= 0xd00;
    state.rflags = 2;
    state.gdtr = DescriptorTableRegister {
        base: descriptor_extents.gdt_base,
        limit: 31,
    };
    state.idtr = DescriptorTableRegister {
        base: descriptor_extents.idt_base,
        limit: 511,
    };
    state.cs = 8;
    state.tr = 16;
    state.ss = 0;
    state.ds = 0;
    state.es = 0;
    state.fs = 0;
    state.gs = 0;
    let wire = match encode_architecture_state(
        &state,
        ArchitectureStateMetadata {
            physical_address_bits,
            mtrr_state: if mtrr.enabled { 2 } else { 1 },
            nmi_routing_state: 1,
        },
    ) {
        Ok(wire) => wire,
        Err(_) => return Status::UNSUPPORTED,
    };
    // The wire type is entirely byte arrays and has compile-time assertions
    // for its length and offsets.
    let architecture: [u8; 128] = unsafe { core::mem::transmute(wire) };
    let handoff = handoff::Handoff {
        root: handoff_base,
        stack: entry_stack,
        ist: ist_stacks,
        descriptors: descriptor_extents,
        handler: StackRange {
            base: handler_section.virtual_start,
            length: handler_section.length,
        },
        tables: StackRange {
            base: state.cr3,
            length: page_table_layout.used_length().unwrap(),
        },
        kernel: &plan,
        architecture: &architecture,
        mtrr: &mtrr,
        pat: state.pat,
        apic_id,
        rsdp,
        arguments: arguments.as_bytes(),
        graphics_present: graphics.is_some(),
        framebuffer,
    };
    let output = unsafe {
        let base = handoff_allocation.as_mut_ptr::<u8>();
        base.write_bytes(0, handoff_length as usize);
        core::slice::from_raw_parts_mut(base, handoff_length as usize)
    };

    match handoff.encode(output, &arena_memory_snapshot, &transition_plan) {
        Ok(length) if unsafe { validate_records(scratch, &output[..length]) } => {}
        result => {
            enter::diagnostic(b"UBS preflight: ");
            enter::diagnostic(result.err().unwrap_or(b"record validation"));
            enter::diagnostic(b"\r\n");
            return Status::LOAD_ERROR;
        }
    }

    // Release observational maps before acquiring the final map. The helper
    // retries a stale map key without exposing a partially exited UEFI state.
    drop(firmware_map);
    drop(arena_firmware_map);
    let final_map = core::mem::ManuallyDrop::new(unsafe {
        uefi::boot::exit_boot_services(uefi::boot::MemoryType::LOADER_DATA)
    });
    let snapshot =
        MemoryMapSnapshot::capture(&final_map).unwrap_or_else(|_| enter::fail(b"final memory map"));
    let length = handoff
        .encode(output, &snapshot, &transition_plan)
        .unwrap_or_else(|reason| enter::fail(reason));
    if !unsafe { validate_records(scratch, &output[..length]) } {
        enter::fail(b"final record validation");
    }

    // This path diverges and none of the UEFI-backed allocation guards run
    // their destructors after a successful ExitBootServices.
    let [bridge_gdt, incoming_idt, bridge_idt] = bridge.registers();
    unsafe {
        enter::jump(&enter::Entry {
            gdt: state.gdtr,
            idt: state.idtr,
            bridge_gdt,
            incoming_idt,
            bridge_idt,
            cr0: state.cr0,
            cr3: state.cr3,
            cr4: state.cr4,
            root: handoff_base,
            stack: entry_stack.base + entry_stack.length,
            rip: plan.entry,
        })
    }
}

/// Scratch points to an exclusive page allocation large enough for validation.
unsafe fn validate_records(scratch: *mut u8, bytes: &[u8]) -> bool {
    let scratch = scratch.cast::<InitialValidationScratch<'_>>();
    unsafe {
        InitialValidationScratch::initialize(scratch);
        let valid = (*scratch).validate(bytes).is_ok();
        // Remove borrowed record views before the caller reuses the output.
        InitialValidationScratch::initialize(scratch);
        valid
    }
}
