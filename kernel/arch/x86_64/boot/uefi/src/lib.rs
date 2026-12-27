#![no_std]

//! Loader primitives for the x86_64 UEFI producer.
//! Wire-format encoding remains separate while the UBS ABI is a design draft.

extern crate alloc;

pub mod boot_option;
pub mod descriptor_tables;
pub mod elf;
pub mod elf_loader;
pub mod exception_handlers;
pub mod graphics_discovery;
pub mod kernel_file;
pub mod loader_entry;
pub mod loader_image;
pub mod machine_state;
pub mod memory_inventory;
pub mod memory_map;
pub mod menu_config;
pub mod paging;
pub mod transition_mapping;
pub mod transition_resources;
pub mod ubs;
