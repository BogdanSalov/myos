# AMD GPU bootstrap

## Daily use: `amdgpu=on` (Lucienne)

The one mode meant for a running system; everything else below is a probe or an
experiment. Not validated on hardware yet, so it is opt-in.

1. **Guard** (`core/guard.c`): `/config/amdgpu/starting` is written to the disk
   before the hardware is touched and removed after the start, also after one that
   failed in order. If it is there already, the last start hung the machine: the GPU
   stays off until the file is removed or `amdgpu=force` is given. Without a
   writable `/config` the GPU isn't started.
2. **DMA domain** (`memory/dma_domain.c`): translated when the kernel runs the
   IOMMU. If the IOMMU code found every unit idle and left it off (its startup
   policy: IVMD ranges, firmware DMA protection), direct DMA like all other
   devices. A unit that is active, failed or unknown stops the start, and so does
   direct DMA with `iommu=strict`.
   Then the bring-up: SMU (GFXOFF disallowed), GART, PSP, TMR, SDMA firmware, the
   SDMA boot test. VRAM has to be inside the system aperture, which must end one
   256 KiB granule after it (`vmhub/gart_active.c`, the Renoir workaround of Linux).
3. **Copy queue** (`sdma/queue.c`): the SDMA0 ring stays enabled. Jobs are
   asynchronous, complete in order and are known by the fence value. A timeout or a
   DMA fault halts the engine and quarantines the GPU until the next boot.
4. **Screen** (`core/screen.c`): a system memory buffer as large as the firmware
   framebuffer (up to 16 MiB). The CPU writes a pattern to the last rows and the GPU
   must read it there before it may write; then the whole picture goes there and back.
   Only then `screen_blit_register` offers it to `/dev/fb` (`FBIO_BLIT`, `fb.h`) and
   the compositor draws in it. On EIO the compositor copies with the CPU again. The
   display engine is untouched: mode and refresh rate are the firmware's, no VBlank.
5. **Vulkan transfers** ([vulkan.md](vulkan.md)) use the same queue, with translated
   DMA only.

Power off and restart stop the queue and bus mastering (`amd_gpu_shutdown`). State:
`copy_queue`, `copy_jobs`, `copy_failures`, `screen_copies` in `diag drivers`.

## Default: the probe

This first kernel driver is a non-destructive probe, not a replacement for the
firmware framebuffer. It runs after PCI enumeration, before userspace, and uses
the existing PCI matching, MMIO and driver diagnostics infrastructure.

- All AMD display-class functions (vendor 1002, class 03) are reported in the
  kernel log. The matched PCI IDs are 1002:67df (Polaris10), 1002:67ef
  (Polaris11), and 1002:164c (Lucienne, including Ryzen 5 5500U).
  Other AMD GPUs remain unclaimed.
- BAR0 is the CPU-visible VRAM aperture and BAR5 contains MMIO registers. Both
  must be assigned and valid. BAR5 is mapped uncached, not BAR0.
- By default only the GPU containing the current boot framebuffer is probed.
  The device must already have PCI memory decoding enabled and be in D0 when
  it exposes a power-management capability. An ASIC-specific profile selects
  the register: Polaris uses BIF CONFIG_MEMSIZE (byte offset 0x5428);
  Lucienne uses SOC15 NBIO RCC_CONFIG_MEMSIZE (byte offset 0x378c).
  Both report MiB. Zero and implausible sizes are rejected. The BAR0 size is
  not assumed to equal total VRAM. On Lucienne the reported VRAM is
  firmware-reserved system RAM (UMA), not dedicated memory or the total
  amount of system RAM that the GPU could eventually access.
  If the firmware framebuffer is outside BAR0, the default probe skips the
  device; use amdgpu=probe only if the GPU is known to be firmware-initialized.
- Successful probes claim the PCI function and appear in `diag drivers`.
  Failed probes leave the device unclaimed. The driver uses the existing
  lifetime MMIO mapping API (no unmap); it performs no retry loop.
- The boot parameter `amdgpu=off` disables this driver. `amdgpu=probe` also
  permits probing a supported, accessible GPU without the boot framebuffer;
  use only on a device known to have been initialized by firmware.
  The existing `userdrv=1002:67df`/equivalent override is respected by PCI.

No GPU register writes, power transitions, resets, bus-master changes, firmware
uploads, interrupts, VRAM allocations, display modesetting or acceleration.
Existing /dev/fb, console, seatd and compositor paths are unchanged.

## Validation on hardware

1. Boot an existing QEMU configuration without AMD hardware: display and boot
   should be unchanged and no AMD device should be claimed.
2. Boot on a supported Polaris or Lucienne GPU with UEFI GOP enabled. Check the kernel log
   for the PCI ID and "bootstrap ready", and inspect `diag drivers` for the
   reported family, VRAM and BAR sizes. Compare VRAM to known hardware.
   On Ryzen 5 5500U verify family Lucienne, architecture GFX9, integrated=1,
   memory_model UMA, memsize_register 0x378c and uma_reported_vram_bytes.
   Compare the reserved amount with the firmware UMA setting, not total RAM.
3. Boot the same machine with `amdgpu=off`: the firmware framebuffer must still
   function, and the AMD driver must not claim the device.
4. An unsupported AMD GPU should only produce an identification log, not MMIO
   access or a claim. A powered-down device should be skipped.

Register and ASIC references (Linux AMDGPU, for register definitions only):
- drivers/gpu/drm/amd/include/asic_reg/bif/bif_5_0_d.h (CONFIG_MEMSIZE)
- drivers/gpu/drm/amd/amdgpu/gmc_v8_0.c (VRAM size units)
- drivers/gpu/drm/amd/amdgpu/amdgpu_device.c (BAR5 register aperture)
- drivers/gpu/drm/amd/amdgpu/amdgpu_drv.c (Polaris and Lucienne PCI IDs)
- drivers/gpu/drm/amd/amdgpu/soc15.c (Renoir register base initialization)
- drivers/gpu/drm/amd/include/vega10_ip_offset.h (NBIO segment 2 base)
- drivers/gpu/drm/amd/include/asic_reg/nbio/nbio_7_0_offset.h (RCC_CONFIG_MEMSIZE)
- drivers/gpu/drm/amd/amdgpu/nbio_v7_0.c and gmc_v9_0.c (register read and MiB units)

Next steps: determine the target ASIC, obtain/validate VBIOS, then implement
generation-specific initialization and firmware handling before enabling DMA
or command submission. Keep the firmware display as a fallback.

## Discovery stage and source layout

The driver lives in `kernel/drivers/video/amd/`. Its core owns devices;
asic.c defines expected ASIC profiles; pci.c and regs.c handle safe resource
and register access; memory.c records VRAM and BAR2 doorbell aperture;
atom.c and vfct.c parse firmware tables; ip.c executes ordered discovery;
firmware.c and fw_format.c check microcode; diagnostics.c reports results.
No register write or DMA was added. IP states distinguish discovery from
initialization. A missing/invalid VFCT is nonfatal, and no ATOM command runs.
Only segment-zero, exact PCI BDF/vendor/device VFCT matches are accepted.
The ATOM master data-table accessor validates each requested table's bounds.
Expected IP families are static profile metadata, not measured hardware IP
versions or CU masks. GPU MC address ranges and GART remain unconfigured.

After root mount, Lucienne checks `/system/firmware/amdgpu/renoir_sdma.bin`
(the Renoir firmware family for PCI ID 164c). Install the uncompressed file
from a trusted linux-firmware package in the system image at that path.
Missing firmware is nonfatal. Only common-header/payload bounds are checked;
no CRC/authentication, block-specific validation, persistence or upload.
Polaris firmware selection remains unimplemented. The firmware file is not
bundled. Verify the new fields using `diag drivers`; report firmware status,
VFCT state, expected IP families, and discovered/remaining blocks.

Reference layouts: Linux v6.12 atombios.h (VFCT and ATOM ROM header),
amdgpu_bios.c, amdgpu_ucode.h (common firmware header),
amdgpu_ucode.c (Renoir firmware selection), sdma_v4_0.c.

Run the host-side parser tests with `sh test/amd-gpu-host-test.sh` (Clang, ASan/UBSan). Tests cover valid and truncated ATOM/VFCT data, PCI matching, firmware bounds and ASIC profiles; they do not exercise real hardware.

## Offline GPU resource preparation (Lucienne)

GMC v9 now reads the posted framebuffer location from MMHUB and the framebuffer
offset from GFXHUB. These are GPU controller addresses, not CPU physical
addresses. An invalid or inaccessible layout is nonfatal. All reported VRAM
remains reserved until firmware, scanout, and PSP reservations can be proven;
no VRAM is allocated or mapped. The generic range allocator backs a software
GPU virtual offset allocator (not multi-level GPUVM yet).

Pass the optional boot flag `amdgpu_prepare` to allocate an **offline** 64 MiB
GART aperture (128 KiB of CPU-owned PTEs), a 16 KiB IH ring, and a scratch page.
The scratch page is mapped and unmapped in software, then freed. No register
programming, bus master changes, GPU TLB invalidation, or interrupts occur.
Failure releases partial allocations. The SDMA firmware, when present and
structurally valid, is copied to a CPU-owned coherent staging buffer for
future PSP work; no authentication or upload is attempted. Missing firmware
does not fail GART/IH preparation. No addresses are handed to the GPU.
This is preparation, not active GART, GPUVM, IH or PSP support.

`diag drivers` reports the MC layout, reserved VRAM, preparation status,
GART table size, IH ring size, and staged bytes. Normal boot leaves all
offline preparation buffers unallocated. The old firmware display stays
untouched. References: Linux v6.12 gmc_v9_0.c, mmhub_v1_0.c,
gfxhub_v1_0.c, mmhub_1_0_offset.h, gc_9_0_offset.h, vega10_ip_offset.h,
amdgpu_vm.h, vega10_enum.h, amdgpu_ih.c and vega10_ih.c.

The host test script also checks range allocation, GART PTE permissions and atomic span rejection, GFX9 DMA bounds, IH vector decoding, GMC range arithmetic, and the conservative VRAM reservation policy. It uses fake coherent memory, not a live GPU.

## First hardware VM hub diagnostic

With `amdgpu_prepare`, read the GFXHUB/MMHUB context control registers,
VMID 15 table registers, IH ring 0 state and PSP v10 mailbox. No register
writes occur by default. An additional explicit `amdgpu_hw=tlb` requests
a bounded invalidation test for disabled VMID 15 using engine 17. This is
experimental: use only on Lucienne and keep a boot entry without the flag.
The test refuses active client VMIDs, invalid GMC, unavailable registers,
and unconfigured full-range invalidation registers. MMHUB acquires/releases
its semaphore; GFXHUB reads back the request before polling ACK. All polling
is bounded by iterations, not calibrated time. No context is enabled, no
page-table base is written, no GPU memory is accessed and VMID 0 is untouched.
An ACK indicates a register handshake, not working address translation.
If either hub fails, stop the test; no automatic retry or reset.

IH and PSP snapshots do not claim rings, attach interrupts or send PSP
commands. Actual GART activation needs verified GPU-visible table placement
(the CPU DMA address alone does not establish the GMC page-table address),
system aperture/cache setup, and hardware ownership/power sequencing.
Firmware scanout stays unchanged by design, but experimental MMIO may still
hang hardware; use amdgpu=off if required.

Register references: Linux v6.12 gfxhub_v1_0.c, mmhub_v1_0.c,
gmc_v9_0.c (engine 17 and semaphore), gc_9_0_offset.h,
mmhub_1_0_offset.h, osssys_4_0_offset.h, mp_10_0_offset.h, psp_v10_0.c.

The host test script includes mock MMIO tests for engine 17 request encoding, ACK timeout, MMHUB semaphore acquisition/release, and refusing active contexts or unavailable registers. They are not a physical hardware test.

## GART root and aperture planning

GFX9 page-directory encoding now distinguishes the coherent system DMA address
from GPU VA: root = DMA address | VALID | SYSTEM | SNOOPED, as for a cached
TT page-directory BO. The planner uses a 4 GiB-aligned range in the low
canonical GPU VA half, outside the discovered framebuffer range, and checks
the full table DMA extent. It reads each hub's AGP and system aperture and
L1/L2 control. It does not change those global registers.

`amdgpu_prepare amdgpu_hw=root` is an experimental disabled-VMID15 register
round trip followed by the existing TLB test. It refuses if the planned VA
overlaps either hub's posted apertures. The original six page-table registers
are restored and checked, even on partial write failure. It does not enable
the VMID, run an engine, or prove actual page walks. A restore failure stops
further tests; keep a fallback boot entry. VMID0, global cache/aperture
settings and display are not changed. The driver still requires verified
GPU ownership, coherency and a real mapping test before activating GART.

IH coherent ring allocation includes separate 32-bit read/write-pointer
shadows; they remain CPU-owned until the hardware ring and MSI are enabled.
References: Linux v6.12 amdgpu_gmc.c (pd_addr), amdgpu_ttm.c (PDE flags),
gmc_v9_0.c (PDE conversion), amdgpu_gart.c (RAM table), amdgpu_ih.c.

The offline PSP GPCOM queue uses a coherent 12 KiB allocation (ring, command,
fence pages) and software GART mappings for those pages and the SDMA staging
buffer. It serializes the SDMA0 LOAD_IP_FW command and a 64-byte ring frame
using planned GPU VAs. These are not yet usable hardware addresses; no
mailbox is written and the fence remains untouched. The payload is still
only structurally validated, not authenticated. PSP ring creation, TMR
setup and hardware submission remain unimplemented.
Host tests cover root encoding, aperture collision, partial-write rollback,
and PSP wire format. Reference: Linux v6.12 psp_gfx_if.h, amdgpu_psp.c.

## Subsystem directories

AMD source files now live under `core/`, `bios/`, `firmware/`, `memory/`, `vmhub/`, `irq/`, and `psp/` inside `kernel/drivers/video/amd/`. Private shared headers remain at the AMD root. Build and host-test paths are updated; no hardware behavior changes in this move.

## Review fixes

The review removed the duplicate Lucienne memory-size register lookup, uses
one named Lucienne PCI ID, and allocates GPU state only for devices probed.
Late init runs once; `amdgpu_prepare=0` no longer enables preparation.
Kernel VFS opens firmware without requiring a userspace subject. ATOM/MOTA,
VFCT and firmware parsers clear stale output; invalid/truncated structures
and inconsistent GART page counts are rejected. VM hub tests report skipped
separately, and any failed register restoration/semaphore release latches
an unsafe state: do not continue hardware writes or free potentially
referenced buffers. The UMA size is a reported amount, not verified
firmware reservation. MMIO mappings retain the existing kernel lifetime.
The root-test remains experimental and does not activate GART or PSP.

Optional uncompressed firmware files may be placed in
`kernel/drivers/video/amd/firmware/blobs/amdgpu/`. The image staging script
copies .bin files to /system/firmware/amdgpu/ and tracks them as image
dependencies. Binaries are not redistributed by this change.

`sh test/amd-gpu-host-test.sh` now syntax-checks every driver C file, then
runs the four host tests. An AMD-specific CI workflow runs these checks
on the development branch. Neither host syntax nor mock MMIO tests
establish hardware behavior.

## NBIO and bounded context-enable experiment

NBIO 7.0 discovery reads the revision strap, framebuffer read/write access,
doorbell aperture, IH control and doorbell range. Extended NBIO discovery
is optional for basic PCI probing. All of these shared registers remain
unchanged. The boot-only lifecycle transitions NEW -> DISCOVERED ->
PREPARING -> PREPARED (or FAILED), with a terminal QUARANTINED state after
a failed hardware restore. There is still no runtime detach/suspend/resume
or multi-client locking. TLB waits now use the monotonic clock plus an
iteration limit, without requiring the scheduler.

For physical Lucienne testing, a separate experimental boot parameter
`amdgpu_prepare amdgpu_hw=context` attempts a transient VMID15 enable with an
empty system-memory root. Both hubs must have no active VMIDs (including
VMID0), valid NBIO/GMC/aperture snapshots, no overlapping planned range,
and posted L1/L2 cache enables. Each hub is tested sequentially: check TLB,
program and read back root/start/end, enable depth-zero context, read back
control, disable and verify, restore the original registers and invalidate
again. No GPU command or memory access is submitted. This tests control
registers, not actual address translation. It leaves GART inactive; global
cache settings, PSP, DMA engines and the display are unchanged. On failure
to restore, keep buffers pinned and stop hardware tests for this boot.
Experimental MMIO can still hang a real GPU; keep a boot entry with
`amdgpu=off`.

IH now has a bounded vector consumer with wraparound, pointer alignment and
range checks, and a DMA read barrier. It is not yet attached to an ISR:
NBIO routing, IH ring ownership, MSI setup, DMA enable/disable and interrupt
quiescing must be implemented together. No MSI or DMA is enabled here.

Host checks include lifecycle transitions, timeout bounds, context
enable/disable/restore failure and IH vector consumption. The complete
MyOS image workflow also runs on the development branch.

## Experimental IH ring and native MSI

`amdgpu_prepare amdgpu_hw=ih` requests an opt-in IH v4 ring-0 startup on
Lucienne. It uses the kernel's native MSI vector allocation and ISR
dispatch. Requires posted PCI bus mastering, accessible NBIO, all three
IH rings disabled/idle, and an unused MSI capability (MSI-X not supported
in this experiment). It does not enable bus mastering globally or take
over an active ring. MyOS coherent DMA assumes direct bus addressing
(no remapping by an active IOMMU); this must be verified on real hardware.

The ring uses coherent system memory in GPA space, a dedicated writeback
address, an NBIO dummy-read buffer and direct MMIO RPTR (no doorbell).
The driver installs the handler before enabling the source, counts MSI
deliveries and decoded vectors separately, and rejects overflow or invalid
producer offsets. The handler does not submit work or dispatch other IP
clients yet. Faults mask/disable the ring and report whether the disable
register readback succeeded; they do not prove DMA quiescence. All involved
buffers and MSI vectors remain pinned until reboot, even after partial
activation failure. Prior to enabling the ring, failed configuration
writes trigger register rollback. A rollback failure quarantines the GPU.
There is no runtime teardown or safe DMA reclaim yet. The default boot
does not activate IH. Use a fallback boot entry without this parameter
(or amdgpu=off). Experimental MMIO can still hang real hardware.

`diag drivers`: ih_active, ih_msi_vector, ih_interrupts, ih_vectors,
ih_last_source, ih_fault, ih_stop_register_verified. A nonzero vector
or an active register is not proof that a GPU interrupt was received.
No actual GPU memory access or SDMA command is generated by this mode.
Reference registers: Linux v6.12 vega10_ih.c, osssys_4_0_offset.h,
osssys_4_0_sh_mask.h and nbio_v7_0.c. Implementation uses native MyOS APIs.

The mock IH test covers register encoding, busy/refusal, partial rollback,
MSI attach failure, activation, ISR consumption and overflow shutdown.

## SDMA v4 software ring and test job

`amdgpu_prepare amdgpu_hw=sdma` snapshots SDMA0 status, halt, RB/IB control
and 64-bit pointers and constructs a CPU-owned SDMA job. It does not write
SDMA registers. Four coherent pages contain commands, source, destination
and fence. The offline GART maps these buffers. The job encodes a linear
WRITE, a linear COPY, a FENCE, then NOPs to 256-byte alignment. Ring cursors
use monotonic DWORD counts, hardware pointer units are bytes. Commands
are bounded, checked for address overflow, and never overwrite unretired
entries. The result verifier checks the fence then both data words.
No doorbell/WPTR is published and no actual GPU write is performed.

SDMA firmware now requires a v1.0/v1.1 SDMA header, IP major 4 and
bounded jump-table range, in addition to the common structural checks.
No cryptographic validation or upload is implemented. Diagnostic fields
separate preparation from actual submission. Native activation still needs
confirmed hardware ownership, PSP firmware loading, an active verified GPU
address space and safe engine teardown. The mock tests simulate the fence
and data values; they do not demonstrate hardware execution.
Packet references: Linux v6.12 vega10_sdma_pkt_open.h, sdma_v4_0.c,
sdma0_4_2_offset.h, amdgpu_ucode.h.

## Experimental VMID0 GART and PSP 12 GPCOM ring

Corrected Lucienne's expected PSP IP family to 12 (Renoir), replacing the
v10-only diagnostic. Older references to PSP 10 above are superseded.
The MP0 snapshot now includes bootloader response, secure OS sign-of-life,
and the posted GPCOM ring address/size/WPTR.

`amdgpu_prepare amdgpu_hw=gart` is an explicit boot-only experiment:
prepare the SDMA job, require accessible posted NBIO, PCI bus mastering,
disabled IH rings, idle SDMA0, both VM hubs' cache enable bits and no active
VMID (including VMID0). It programs the flat system root and address range
in both VMID0 contexts, invalidates, enables and invalidates again. The
table remains frozen and pinned. If either hub fails, restore both roots
and controls; if restoration fails quarantine and retain all buffers.
This does not program global cache/aperture registers or prove page walks.
Do not use on a GPU whose firmware still owns active contexts. A missing
ownership or coherency prerequisite is a blocker, not permission to reset.

`amdgpu_prepare amdgpu_hw=psp-ring` additionally requires the staged SDMA
firmware/PSP buffers, a posted secure OS and empty ring descriptor
registers. After GART activation it clears the ring, writes the GPCOM
address and size, issues INIT_GPCOM, and waits with a bounded timeout.
No firmware load frame or TMR command is submitted. It does not destroy
an existing ring or reset PSP. Uncertain results pin resources and
quarantine. The register handshake alone does not verify memory access.
TMR placement/protection and successful firmware loading remain required
before SDMA can execute; SETUP_TMR and response formats are implemented
but not submitted. Runtime teardown remains unsupported.
Both modes require the platform's direct DMA-address assumption and
are disabled by default. They are unverified on hardware and may hang;
keep a fallback boot entry with amdgpu=off.

Diagnostics: gart_active, gart_table_frozen, gart_activation,
psp_ring_active, psp_ring_result, psp_sign_of_life,
psp_ring_registers_empty. Test suite mocks success, busy contexts,
second-hub failure, rollback failure, PSP refusal and timeout.
References: Linux v6.12 psp_v12_0.c, mp_12_0_0_offset.h,
psp_gfx_if.h, amdgpu_psp.c, gfxhub_v1_0.c, mmhub_v1_0.c.

## PSP command submission and TMR ownership

The new opt-in `amdgpu_prepare amdgpu_hw=psp-query` follows the GART/PSP
ring creation path and submits the read-only GET_FW_ATTESTATION command.
The driver verifies the DWORD WPTR, encodes one frame, clears the fence,
sets a fresh sequence and sentinel response status, publishes WPTR after
a DMA barrier, waits with a bounded timeout and checks both the fence and
response. The returned attestation database GPU address is not dereferenced.
Unsupported/rejected commands and uncertain transport failures are distinct.
On timeout, unexpected fence or malformed response the driver quarantines
and retains buffers. This is a hardware experiment, not attestation of
firmware integrity; the query may be unsupported by a given PSP version.
A staged SDMA firmware file is currently required for this queue path.

A TMR reservation uses a 4 MiB-aligned, 4 MiB range from a verified VRAM
free pool, converting framebuffer offset to GMC virtual and physical
addresses. SETUP_TMR and LOAD_IP_FW for SDMA0 use the same submission
path; a successful firmware response must report placement within TMR.
However the current VRAM allocator deliberately has no available region,
and a separate trusted ownership handoff must verify that an existing
PSP TMR may be replaced. Therefore `amdgpu_hw=psp-load` refuses on the
current bootstrap, before GART/ring activation. Do not enable the ownership
flag by hand, infer free VRAM from total size, or use arbitrary CPU RAM
as a substitute. No TMR destroy/reset command is issued.

SDMA ring configuration is encoded separately: GPU VA base, read-pointer
writeback address, ring size, privileged VMID0 and byte WPTR. RB_ENABLE
remains clear; no SDMA register write or execution is added. Host tests
exercise the synthetic TMR ownership path, fresh fences, timeout, rejection,
and the SDMA register plan. Hardware execution and HDP/coherency validation
remain outstanding. Reference: Linux v6.12 amdgpu_psp.c, psp_gfx_if.h,
sdma_v4_0.c and sdma0_4_0_sh_mask.h.

## VRAM inventory and SDMA0 execution path

The VRAM inventory records the firmware GOP scanout within BAR0 and the
ATOM VRAM_UsageByFirmware v2.1/v2.2 table (master index 11). Sizes and
addresses are validated, page-rounded, and overlapping observations are
counted once. The v2.1 driver scratch size does not provide an independent
address. Firmware hints are not a full ownership map. Boot RAM ranges
describe CPU-usable memory, not an exclusive GPU VRAM grant; unobserved
VRAM remains unavailable. A future verified free pool may use first-fit
allocation excluding every observed range; the existing boot path never
sets available or tmr_owner_verified. No raw address boot override is
provided.

`amdgpu_prepare amdgpu_hw=sdma-run` selects the complete experimental
GART / PSP / TMR / firmware / SDMA0 path. The existing ownership gate
refuses before GART activation on current hardware boot. If the gate is
satisfied by a future verified handoff, SDMA0 must be halted and idle,
all other SDMA0 queues disabled, and the ring pointers zero. The driver
programs ring base, size and RPTR writeback, disables doorbell and WPTR
polling, enables the ring, unhalts, and publishes byte WPTR. It validates
the fence, both data words and idle/RPTR completion, then halts, disables,
resets the owned pointers and restores the saved registers. Failures after
arming quarantine the device and retain memory. No GPU reset, IB, or
runtime reclaim is performed. The mocks cover refusal, register rollback,
simulated successful execution and timeout/data failure. Neither mock
fences nor register programming prove physical GPU execution.
Reference: Linux v6.12 atomfirmware.h, atombios.h, amdgpu_atomfirmware.c,
sdma_v4_0.c and sdma0_4_0 register definitions.

## System-memory buffer objects, HDP and SMU12

The internal boot-owned BO API owns a coherent allocation, a GPU virtual
range reservation and the exact GART entries. Allocation rounds the
requested size to pages, checks bounds and rolls back partial failure.
Release validates the VM reservation and all expected PTEs before
unbinding/freeing. Frozen tables cannot be edited; inconsistent ownership
quarantines the GPU and retains the memory. GPU address queries check
the object's full mapping and requested subrange. The GART scratch test
and SDMA test job use this API. This is not yet a runtime BO handle
manager, per-process GPUVM, VRAM BO or a user-facing mapping API.

HDP v4 discovery reads the nonsurface base, host path and miscellaneous
control. It reports whether the posted base agrees with GMC and whether
flush invalidates the cache. It does not reprogram shared framebuffer
mapping or enable a new cache policy. Coherent system-memory BOs do not
establish correctness of CPU access to VRAM; HDP flush/invalidate and
platform DMA/IOMMU ownership still need hardware validation.

`amdgpu_hw=smu-query` is an independent explicit experiment, not
requiring amdgpu_prepare. It uses the SMU12 MP1 mailbox to request firmware
version and driver-interface version. A non-success initial response
refuses the command. The response is cleared before publication and
waited on using a bounded timer; errors and timeouts are distinguished,
and repeated requests in the same boot are refused. The normal discovery
only reads response state. No DPM, clock, voltage, fan or thermal
configuration is changed. A successful response does not give ownership
of firmware-managed VRAM or TMR. Experimental MMIO remains unverified
on physical Lucienne; use a normal boot entry if needed.
Reference: Linux v6.12 hdp_v4_0.c, hdp_4_0_offset.h, renoir_ppt.c,
smu_v12_0_ppsmc.h and mp_12_0_0_offset.h.

## Initial GFX9 GPUVM

Separate offline four-level 4 KiB page tables (512 entries per level, depth 3, block size 9), restricted to the low canonical 47-bit half of the 48-bit format. System-memory PDEs use valid/system/snooped flags; leaf mappings use the existing GFX9 PTE encoding with explicit R/W/X and no W+X. Range mapping is transactional, duplicate mappings rejected, empty tables reclaimed, and frozen tables cannot be changed or freed. Backing memory ownership is external; no active VMID, TLB invalidation, PASID or runtime clients yet. Bounded to 64 directory/table pages per address space for initial bring-up. Reference: Linux v6.12 gmc_v9_0.c and amdgpu_vm.h.

`amdgpu_prepare amdgpu_hw=gfx` builds an offline GFX9 test: a system BO with command and data pages, a separate four-level GPUVM with read-only commands and read/write output, and a kernel-generated PM4 WRITE_DATA packet followed by PACKET2 NOPs. Diagnostics show the posted CP/GRBM state, table and mapping counts, and command length; gfx_submitted remains false. No CP firmware, ring or VMID is programmed. The test validates CPU-side encoding, not GPU execution. No arbitrary userspace PM4 is accepted. Actual SDMA still requires verified TMR ownership and authenticated firmware, plus physical DMA/address translation validation. GFX firmware bring-up, command processor queues, active VMIDs and hardware fences are subsequent prerequisites for RADV. Reference: Linux v6.12 gfx_v9_0.c, soc15d.h and gc_9_0_offset.h.

The PSP query/ring modes no longer require an SDMA firmware file. The informational queue uses a system-memory BO with an optional separate read-only firmware mapping; it starts empty and only the actual submit path builds a frame. Firmware load still requires a valid mapped payload and verified TMR ownership. This supersedes the earlier note that psp-query needs staged SDMA firmware. No new hardware ownership is granted.

## TMR ownership and platform handoff

PSP12 needs a driver-allocated 4 MiB TMR on this APU, rather than
adopting an arbitrary firmware area. The initial conservative exclusions
reserve the first 8 MiB (legacy/stolen), the last at least 1 MiB
(PSP runtime database/discovery), and the larger top reservation declared
by supported ATOM FirmwareInfo v3.4/v3.5. Existing GOP and ATOM usage
exclusions are retained. These do not establish exclusive ownership.

A trusted device-specific boot producer can transfer a single TMR extent
using the optional MyOS UBS vendor record type 0x80004d54, version 1,
header 24 bytes, flags 0, total size 64. Payload:
- +24 u16 PCI segment, +26 u8 bus, +27 u8 devfn.
- +28 u32 flags exactly 3: exclusive ownership transferred and no
  conflicting live PSP TMR; producer is responsible for establishing both.
- +32 u64 VRAM offset, +40 u64 physical address, +48 u64 size (4 MiB).
- +56 u64 reserved zero.

The consumer rejects duplicate/invalid records and CPU-allocatable RAM
overlap. The TMR module checks PCI identity, GMC VA and physical address,
alignment, full span, scanout, firmware exclusions and RAM overlap again.
Only the exact granted extent becomes allocatable, not the rest of VRAM.
No command line override. The ordinary bundled UEFI producer **does not**
emit this record: generic GOP or a reserved memory descriptor cannot
prove no live PSP TMR. A real producer requires platform-specific
ownership/reset/handoff evidence. The normal boot therefore still refuses
TMR setup. This is a consumer implementation, not an implemented producer.

`amdgpu_prepare amdgpu_hw=tmr` attempts ownership validation, reservation,
GART/PSP ring initialization, informational query and SETUP_TMR, but no
firmware load. It refuses before activation without a valid grant.
The separate psp-load and sdma-run modes use the same ownership checks.
No TMR is freed after setup was attempted, and the reported attestation
address must not fall inside the proposed TMR.
Reference: Linux v6.12 amdgpu_psp.c, amdgpu_psp.h, amdgpu_ttm.c,
amdgpu_gmc.c and atomfirmware.h. The conservative exclusions are MyOS
policy, not claims of exact firmware allocation sizes.

## PSP12 physical bring-up diagnostics

PSP snapshot reads every mailbox field independently. The log reports
`read` (successful MMIO accesses), `all-ones` (read returned 0xffffffff),
raw registers and descriptor stability. Bit positions 0..7 respectively:
C2PMSG_35 bootloader, 64 command, 67 WPTR, 68 RPTR, 69 base low,
70 base high, 71 size, 81 secure OS sign of life. Missing bootloader
status alone no longer blocks a posted secure OS; all seven other fields
must be accessible and stable. Both ring pointers must be zero before
initialization. An inaccessible descriptor is never interpreted as empty.
No indirect MMIO writes, register guessing, firmware reload or reset is
performed. The Renoir MP0 segment (0x16000 DWORDs) and offsets agree
with Linux v6.12 Renoir register definitions. The reported physical
failure has not yet identified which register failed.

`amdgpu_prepare=1 amdgpu_hw=gart-check` exercises the guarded VMID0
activation on both hubs, then restores their original registers and
invalidates the owned VMID0 before returning to the normal boot path.
It does not submit commands or start PSP, IH or SDMA. It reports the
first blocking condition and hub (0=GFXHUB, 1=MMHUB, 2=global), or the
restore outcome. Unknown restore state quarantines the device and keeps
DMA pages pinned. The check remains experimental on physical hardware;
it tests register programming/restore, not actual GPU memory access.

## GFX9 firmware loading

The Lucienne profile uses Renoir PFP, ME, CE, MEC and RLC firmware.
CP v1.0 headers and RLC v2.0/v2.1 are supported. MEC code and its
trailing jump table are separate PSP components; RLC v2.1 optional
CNTL/GPM/SRM payloads are independently bounded. Each component has an
immutable GART BO and its own GPU VA. The whole set is staged before
activation; failure unwinds the staged BOs. The explicit gfx-load mode
issues real LOAD_IP_FW commands sequentially after verified TMR setup,
checks status/fence and returned TMR placement, and stops on first
failure. Authenticated firmware remains pinned. This is not CP engine
initialization or shader execution. RLC v2.2+ and MEC2 are not supported
by this initial Lucienne path. The ordinary boot still has no TMR grant;
actual firmware upload therefore remains gated. Reference: Linux v6.12
amdgpu_ucode.h, amdgpu_ucode.c, amdgpu_psp.c and gfx_v9_0.c.

## Compute command generation

The internal GFX9 PM4 builder now emits RELEASE_MEM 64-bit completion
fences, memory WAIT_REG_MEM, MEC INDIRECT_BUFFER with VMID and a typed
wave64 compute dispatch. The compute builder programs shader base,
register/LDS allocation, workgroup dimensions, user SGPRs, DISPATCH_DIRECT
and completion fence. It requires a mapped executable shader span and
writable fence span in the selected GPUVM; partial command generation is
rejected before emission. The initial implementation has no scratch,
trap handler, indirect dispatch or userspace-provided raw PM4. The caller
must provide trusted compiled ISA and matching user SGPR ABI, and keep
its mappings pinned. The shader itself is not validated by this encoder.
No hardware queue publication is implemented by this change. Reference:
Linux v6.12 soc15d.h, sid.h, gfx_v9_0.c and GC9 register masks.

## Private GPU contexts and native BO handles

A kernel-owned context has a four-level GPUVM, virtual address allocator
and up to 32 independently allocated coherent system-memory buffers.
Handles are monotonic within a context; RX shader, RO command and RW data
mappings use explicit permissions. Release validates exact DMA ownership
and every mapped PTE before freeing backing memory. These objects do not
consume VMID0 GART ranges. They are not yet exported to userspace.

The VMID1 binding API programs the private root and range on GFXHUB and
MMHUB, with depth 3 and block field 0, no retry/default-page redirection.
It requires active owned GART and authenticated GFX firmware, verifies all
nonzero contexts disabled, freezes the private VM, invalidates VMID1 and
restores saved state on failure. Unbind before command publication
restores both hubs and invalidates translations; published contexts stay
pinned until a future queue scheduler can prove quiescence. The API is
not automatically activated during boot and no hardware submission or
fault recovery is implemented. Direct system-memory DMA remains subject
to the platform IOMMU/ownership limitation of the bootstrap driver.

## Native PSP12 TMR allocation

Supersedes the earlier requirement for an exclusive UBS grant on every
boot. PSP12 (MP0 12.0.1) uses driver-created TMR, not boot-time TMR.
Explicit tmr, psp-load, sdma-run and gfx-load modes now use native UMA
reservation if no grant exists. The native path checks the boot GPU,
posted idle PSP ring, GMC carveout, full carveout exclusion from CPU RAM,
GOP/ATOM/legacy/top reservations and natural alignment; only a single
4 MiB range is made available. No memory contents are touched by the CPU.
A supplied but invalid grant is never silently replaced. The native
policy relies on normal cold-boot ownership of dedicated UMA and known
firmware reservations, not proof of an exhaustive firmware memory map.
PSP SETUP_TMR is issued directly after ring creation, independent of the
optional attestation query (which can be unsupported on older firmware).
Successful PSP status and fence, not reservation, mark TMR active.
The PSP12 KM protocol uses WPTR; an unavailable RPTR is supplemental,
while a readable nonzero RPTR still prevents ring takeover. The standard
boot remains read-only. Physical bring-up and IOMMU constraints remain.

## Initial MEC queue and compute dispatch

The explicit compute mode extends gfx-load with an owned MQD, HQD ring,
EOP and writeback allocation, VMID1 binding, direct MEC1 pipe0 queue0
programming and typed compute IB submission. It checks all 32 MEC1 HQDs
idle before taking the queue, uses MMIO WPTR (no doorbell), waits for
RELEASE_MEM and RPTR consumption, dequeues and restores registers, then
unbinds the private VM. Timeouts retain all referenced resources. Its
first client executes a minimal wave64 s_endpgm kernel. This is a real
hardware submission path but has not been validated on physical hardware.
It assumes a posted running RLC, no GFXOFF/clock gating interference,
working GART and PSP, and valid signed firmware. No generic userspace
submission, scheduler or graphics pipeline is exposed. Normal boot is
unchanged. Reference: Linux v6.12 gfx_v9_0.c, amdgpu_amdkfd_gfx_v9.c,
v9_structs.h and GC9 register definitions.

The explicit PSP-backed modes now initialize the host TLB invalidation
engine 17 address range on both hubs. If L1/L2 were disabled, they program
non-translate-further GFX9 cache control before VMID0 activation. Native
GART also enables PCI bus mastering after both domains are ready if
firmware left BME disabled. These settings are saved for rollback before
engine publication; framebuffer and aperture registers are not changed.
The conservative gart-check mode remains unchanged. This does not
configure an IOMMU or guarantee that firmware-owned clients are idle.

### Bring-up lifecycle hardening

PSP heartbeat changes no longer invalidate a stable ring descriptor.
Before publishing a frame, verify the consumer pointer when supported;
a malformed completion cannot release an in-flight command. Failed
pre-publication ring programming can be retried only after restoration.
Staged firmware unmapping checks exact PTE ownership. PSP and GFX no
longer require allocating a dummy SDMA job to enable native GART (SDMA
hardware idle is still checked). VMID0 clears inherited fault redirect
and retry bits. TLB timeout retains the frozen mappings. Firmware uploads
check aggregate TMR capacity and reject overlapping reported placements.
These checks do not replace physical hardware validation.

MEC pre-activation failure now restores inactive HQD programming; after
confirmed dequeue it can be started again with fresh ring/EOP/WB pages.
Submission count, completion count and fence timeline are distinct.
Private VM bind verifies every owned BO and rejects extra mappings;
compute submission validates exact IB, RX shader and fence ownership.
A pre-publication refusal unwinds HQD, VMID and BOs in that order. An
uncertain TLB or DMA timeout retains resources rather than attempting
speculative cleanup. The same boot-thread queue remains trusted-only.

### PSP/TMR teardown

DESTROY_TMR (command 7) and PSP12 DESTROY_RINGS (mailbox 0x30000)
are implemented for the owned no-firmware path. After confirmed TMR
release and ring stop, GART is restored and host resources are freed.
The explicit tmr-cycle mode exercises that full lifetime. If firmware
has been loaded or a consumer has used the TMR, teardown refuses until
engine shutdown/firmware eviction is implemented. A timeout quarantines
resources. A subsequent ring creation requires an empty firmware
producer pointer; restart is not guaranteed on hardware retaining WPTR.

GPUVM update_begin/end provide a queue-idle edit interval: unbind both
hubs and invalidate, edit BO mappings offline, then rebind. No concurrent
fault-replay or live PTE modification with running work is allowed.
SDMA copy_bo is a synchronous, validated GART BO transfer on the copy
queue (see daily use above). The boot pattern check remains separate and
runs before the queue starts. TMR setup can be reissued after an
acknowledged DESTROY_TMR; final teardown returns the local VRAM grant.

IH now recognizes SOC15 VMC and UTCL2 source 0 faults, records the page
address, VMID, PASID, write/retry flags and cumulative count without
attempting ISR-side fault replay. HDP exposes direct NBIO flush and HDP
read-cache invalidate for owned active VRAM access. SMU12 can query GFX
and fabric clocks and their GFX bounds (smu-clocks); the explicit
amdgpu_power=awake parameter disallows GFXOFF and waits for SMUIO state 2.
It does not change clock/voltage limits, and does not assume the original
firmware policy can be recovered from the instantaneous state. These
interfaces are not a complete DPM, page fault recovery or display driver.

MEC queue configuration supports selection of any of 32 idle MEC1 HQDs
with one owned backing queue, and optional 64-bit BAR2 doorbell publication
(amdgpu_doorbell=1). The NBIO aperture is restored after confirmed dequeue.
This is not concurrent multi-queue scheduling or wave save/restore. A
recorded GPU VM fault prevents further MEC dispatch and aborts polling.
Before activating GART/IH, the driver inspects ACPI IVRS units in its
PCI segment and reads the live IOMMU enable bit. An enabled or unknown
remapper blocks DMA activation. No IVRS with no advertised remapper is
accepted as identity; this is a conservative boot policy, not a general
IOMMU domain manager. The system-wide DMA allocator still needs per-device
IOVA mapping and invalidation support for active IOMMU hardware.

### RLC clear state and compute-only startup

The driver now allocates a dedicated immutable CSIB in GART and builds a
904-DWORD clear-state PM4 sequence from the MIT-licensed AMD GFX9
register reset data (Linux v6.12 clearstate_gfx9.h, original license
retained). MyOS implements allocation, validation and packet encoding.
A stopped RLC can be started with authenticated firmware and explicit
amdgpu_power=awake, with CG/SRM disabled and owned CSIB registers. A
preposted running RLC is preserved. Failed setup before enable restores
registers; after enable the CSIB stays pinned. Full RLC save/restore,
clock/power gating and topology-aware stop/reset remain unimplemented.
MEC acquisition now verifies all 64 HQD slots on both MECs inactive
before changing shared poll and doorbell controls.

### SMU first-command bring-up

Wait for a previous command rather than requiring response 1 immediately.
Known completed error responses permit a new command. An all-zero
mailbox after a bounded wait permits only the informational GET_SMU_VERSION
bootstrap; a nonzero pending message is never overwritten. GFXOFF requires
successful version handshake first. A known pre-publication refusal or
rejection no longer prevents guarded GART/PSP/TMR initialization, but
MEC is skipped when explicitly requested awake policy fails. Uncertain
SMU transactions still defer hardware activation. The physical Lucienne
response was not yet captured, so this is not proof of hardware recovery.


### Maximum guarded boot profile

Append `amdgpu=max` to the kernel command line on a supported, posted
Lucienne boot GPU. This selects resource preparation, SMU version/clock
queries, the explicit GFXOFF-disallow policy, offline GFX and SDMA jobs,
GART, PSP ring, TMR ownership/setup, authenticated
SDMA and GFX firmware uploads, MEC compute dispatch and SDMA execution.
IH/MSI is attempted last, only with active GART/TMR and no uncertain PSP
transaction. The MEC doorbell is requested by default; append
`amdgpu_doorbell=0` for MMIO WPTR instead. `amdgpu_hw=max` is an alias.
The attestation query is not part of it: the PSP firmware of APUs does
not support that command (`amdgpu_hw=psp-query` still sends it).
Maximum mode takes precedence over individual hardware test selectors
and implies preparation and awake policy. It does not opt into probing
secondary GPUs; `amdgpu=off` remains the recovery option.

This is a best-effort experimental profile, not a guarantee of successful
hardware initialization. It preserves firmware validation, DMA identity
domain checks, ownership checks, quarantine and timeout behavior. Missing
optional firmware/test resources can still allow independent PSP/TMR
bring-up. The transient VMID/TLB and GART rollback tests and destructive
TMR-cycle are deliberately not selected; they are independent diagnostic
modes rather than active acceleration features. No firmware framebuffer
or display mode is deliberately replaced. Physical hardware may still
hang or reject initialization. Full graphics, display, Vulkan, active
IOMMU DMA integration and general userspace submission are not provided
by this profile.


### Per-device IOMMU DMA

The AMDGPU boot client now acquires the PCI function's translated DMA domain
before allocating any GPU-visible host buffer when IOMMU translation is
requested. GART and GPUVM roots/leaves contain PCI DMA addresses (IOVAs),
not raw host physical addresses. PSP staging, GART BOs, MEC/RLC/SDMA,
IH rings/writeback/dummy page, and compute contexts share that backend.
VRAM-local TMR MC and physical UMA addresses remain separate from host IOVAs.
Failed IOMMU unmaps quarantine the GPU/domain and retain pages. The domain
is retained for the boot lifetime; runtime detach/reset is not implemented.

Use `iommu=auto amdgpu=max` (auto is the default). The trusted kernel AMD GPU
can attach with a distinct requester on a known multifunction or non-ACS
group. This does not establish peer isolation; userspace attachment remains
singleton-only. Aliases, unknown routing, firmware policy, enabled ATS/PRI/
PASID, SR-IOV/ARI and invalid reserved ranges still block translated attach.
No direct fallback is allowed on an active or requested-but-unsupported
remapper. Direct DMA is available when the platform has no remapper or an
explicit recovery mode leaves it confirmed inactive. Physical validation of
PSP/IH/GPUVM with remapping enabled remains necessary.


### First graphics triangle (experimental Lucienne / gfx90c)

Use `amdgpu_hw=triangle` (implies preparation, awake policy, GART,
PSP and TMR), or `amdgpu=max amdgpu_triangle=1` for the other boot
experiments too. Graphics is deliberately a separate opt-in.
The legacy graphics ring uses VMID0, while the trusted triangle IB uses
VMID1 and a domain-backed context. Two LLVM 19 generated gfx90c shaders
export position and constant RGBA; no vertex buffer or descriptor table.
The 64x64 linear RGBA8 target starts zeroed. The graphics CP consumes the
clear-state preamble and a fixed state/draw IB (three vertices); a polled
fence, empty ring, and pixel readback must agree before success.
The target is offscreen: GOP/display state is untouched. Ring and context
remain pinned until reboot because graphics reset/teardown is not provided.
A posted nonempty or running graphics ring is refused, not reset.
Stages: 1 ring memory, 2 RLC, 3 shaders/target/IB, 4 VMID1,
5 CP, 6 VMID0 ring writeback verified, 7 draw publication, 8 fence/idle,
9 verified image. The verifier checks strict interior and exterior pixels,
not just a completion flag or a count of writes.
Hardware validation of color layout, cache flush and CP bring-up remains
necessary. PSP failure or unavailable IOMMU attachment stops the path.

Graphics CP refusal reports a blocker number and register/value: 1 prerequisite,
2 firmware, 3 CP state, 4 occupied ring, 5 MMIO, 6 backing BO. The command
stream also invalidates shader caches before executing the new shader text.

Translated boot submissions now drain IOMMU fault events at publication and
completion boundaries, and periodically while waiting for a GPU fence.
A faulting requester or an event-log overflow prevents additional DMA;
its pages remain pinned. The graphics preamble validates CLEAR_STATE
and initializes the index-type state before the first draw.
