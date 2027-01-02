# Native MyOS Vulkan prototype 0.1

This is an experimental, **non-conformant** implementation of a subset of the
Vulkan C ABI. It uses Khronos headers, not Mesa or the Khronos loader. It
does not implement or advertise a complete Vulkan version. The experimental
CPU device reports apiVersion=0 and is not enumerated unless
MYOS_VULKAN_EXPERIMENTAL_CPU=1. No AMD or other GPU is exposed yet.

The public frontend owns instances, physical and logical devices, queue,
buffers, memory bindings, command pools and command-buffer state. Dispatch
only returns implemented functions. The backend registry probes each
registered implementation independently. The private ABI v1 table owns
opaque backend contexts and allocations and performs synchronous byte
copies/fills. The CPU reference backend executes actual transfers; it is
not a renderer. Future versions should add capability query, per-device
enumeration, async submission, completion objects, GPU VM and shader/pipeline
operations to that interface, rather than exposing AMD packet formats.

Build: normal MyOS build stages /system/libs/libvulkan.so. The official
pinned Vulkan-Headers are installed in the build sysroot and exported by the
native Clang SDK. Link with -lvulkan. Host smoke: run
sh test/vulkan-host-test.sh (requires fetched headers and a C compiler).

Limitations: no graphics or compute queues, images, shaders, pipelines,
descriptors, WSI, fences/semaphores, extensions, custom allocator callbacks
or secondary command buffers. Only one coherent host-visible heap and one
synchronous transfer queue are supported. Valid Vulkan object lifetimes and
external synchronization are the caller's responsibility. This is not yet
suitable for running unmodified Vulkan applications. Unimplemented entry
points are absent rather than fake successes.

AMD integration: current kernel AMD GPUVM, context and fixed triangle
submission are private bootstrap mechanisms. Introduce a vendor-neutral,
versioned kernel GPU object/handle ABI with feature discovery, per-process
context, BO allocation and mapping, validated command submission, completion
and reset reporting. Implement kernel-side AMD adapter using existing GPUVM
and IOMMU-backed allocations; the userspace backend must never access raw
physical addresses, MMIO or program the IOMMU itself. Do not enumerate a
hardware device before the required capability and isolation checks pass.
Future Intel/NVIDIA/other adapters use the same object contract. WSI should
use MyOS compositor surfaces, not direct firmware framebuffer writes.

## AMDGPU transfer backend

Boot with `amdgpu=on` (or `amdgpu_vulkan=1`, without the screen and the
boot guard) to request SDMA bring-up and a fixed GART
transfer pool. A /dev/gpuN node is published only after translated DMA,
the SDMA boot test and a separate 64 KiB pool transfer/readback pass.
The library enumerates ready nodes as AMD integrated/discrete devices,
with a single transfer queue, 16 allocations of up to 64 KiB and a
1 MiB heap. vkCmdCopyBuffer and vkCmdFillBuffer run through SDMA;
fill uses a kernel-owned pattern staging area. Host maps use a shadow
synchronized at map/unmap and synchronous queue operations. This is an
experimental private ABI, not full Vulkan 1.0 conformance, graphics,
compute, image or WSI support. No physical or GPU virtual addresses or
raw command streams are accepted from userspace. One writer per GPU.
On timeout the pool stays pinned and the device becomes unavailable.
The IOMMU/PSP/SDMA prerequisite failures must still be resolved on real
hardware before a node can appear. No DMA policy change is made here.
