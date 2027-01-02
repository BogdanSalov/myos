#ifndef DRIVERS_IOMMU_H
#define DRIVERS_IOMMU_H

#include <types.h>

#define IOMMU_MAX_UNITS 32

enum iommu_kind { IOMMU_INTEL = 1, IOMMU_AMD };
enum iommu_state {
    IOMMU_DISCOVERED, IOMMU_FIRMWARE_ACTIVE, IOMMU_PASSTHROUGH,
    IOMMU_UNSUPPORTED, IOMMU_FAILED
};

/* Boot-time inventory, immutable after iommu_init(). No isolation guarantee. */
typedef struct iommu_unit {
    enum iommu_kind kind;
    enum iommu_state state;
    uint64_t base;
    uint16_t segment, requester; /* requester is the AMD IOMMU function, not a client */
    uint8_t type, flags;
    uint16_t capability;         /* AMD: config offset of the IOMMU capability */
    uint8_t host_disabled;
    uint64_t cap, ecap;          /* Intel CAP/ECAP, AMD EFR if available */
} iommu_unit_t;

void iommu_init(void);
int iommu_dma_strict(void);
void iommu_poll_events(void);
int iommu_vtd_qi_status(unsigned index);
int iommu_vtd_ir_start(unsigned unit);
int iommu_vtd_ir_status(unsigned unit);
unsigned iommu_vtd_ir_count(unsigned unit);
int iommu_vtd_ir_alloc(unsigned unit,uint16_t requester,uint8_t vector,uint8_t apic,
                       unsigned *index,uint32_t *address,uint16_t *data);
int iommu_vtd_ir_retarget(unsigned unit,unsigned index,uint8_t vector,uint8_t apic);
int iommu_vtd_ir_release(unsigned unit,unsigned index);
void iommu_start(void);
unsigned iommu_unit_count(void);
const iommu_unit_t *iommu_unit_get(unsigned index);

/* Firmware routing metadata only: never treat this as an isolation group. */
typedef struct iommu_route {
    unsigned unit;
    uint16_t requester, alias;
    int explicit_scope;
    uint8_t firmware_flags; /* IVHD device data settings, zero for DMAR */
    int acpi_named; /* RID reserved by an IVHD ACPI HID descriptor */
} iommu_route_t;
int iommu_pci_route(uint16_t segment, uint8_t bus, uint8_t dev, uint8_t fn,
                    iommu_route_t *out);

/* Interrupt sources that may not appear in the PCI enumeration. Firmware
 * routing only: no interrupt remapping or interrupt delivery is enabled. */
enum iommu_irq_source_kind { IOMMU_IRQ_IOAPIC = 1, IOMMU_IRQ_HPET = 2 };
typedef struct iommu_irq_source {
    unsigned unit;
    uint16_t segment, requester;
    uint8_t kind, handle, firmware_flags;
} iommu_irq_source_t;
void iommu_irq_sources_init(void);
int iommu_irq_sources_valid(void);
unsigned iommu_irq_source_count(void);
const iommu_irq_source_t *iommu_irq_source_get(unsigned index);
int iommu_irq_source_find(unsigned kind, unsigned handle, iommu_irq_source_t *out);
int iommu_irq_requester_reserved(uint16_t segment, uint16_t requester);

/* Firmware memory constraints: last is inclusive. Return count, or -errno;
 * count may exceed capacity. No PMM ownership is implied by a descriptor. */
#define IOMMU_RESERVED_UNITY 1u
#define IOMMU_RESERVED_READ 2u
#define IOMMU_RESERVED_WRITE 4u
#define IOMMU_RESERVED_EXCLUSION 8u
#define IOMMU_RESERVED_MAX 32u /* ranges of one requester */
typedef struct iommu_reserved {
    uint64_t base, last;
    unsigned flags, kind;
    unsigned evidence; /* enum boot_dma_memory, no implicit mapping grant */
} iommu_reserved_t;
int iommu_pci_reserved(uint16_t segment, uint8_t bus, uint8_t dev, uint8_t fn,
                       iommu_reserved_t *out, unsigned capacity);

/* Conservative boot-time PCI groups (not an untrusted-device security ABI). */
#define IOMMU_GROUP_NO_ROUTE 1u
#define IOMMU_GROUP_ALIAS 2u
#define IOMMU_GROUP_NO_ACS 4u
#define IOMMU_GROUP_RESERVED 8u
#define IOMMU_GROUP_UNKNOWN 16u
#define IOMMU_GROUP_FW_POLICY 32u
#define IOMMU_GROUP_MEMORY_CONFLICT 64u
#define IOMMU_GROUP_MEMORY_UNVERIFIED 128u
#define IOMMU_GROUP_LEGACY_PCI 256u /* no PCIe capability, but directly on a root bus */
#define IOMMU_GROUP_IRQ_SOURCE 512u /* requester shared with an IOAPIC/HPET, or that is unknown */
/* What a driver of the kernel may ignore: it is trusted, and a domain gives
 * its device less than the direct DMA it would get otherwise. */
#define IOMMU_GROUP_TRUSTED (IOMMU_GROUP_NO_ACS | IOMMU_GROUP_RESERVED | IOMMU_GROUP_FW_POLICY | \
    IOMMU_GROUP_MEMORY_CONFLICT | IOMMU_GROUP_MEMORY_UNVERIFIED | IOMMU_GROUP_LEGACY_PCI | \
    IOMMU_GROUP_IRQ_SOURCE)
typedef struct iommu_group_info {
    unsigned id, members, flags, member_flags;
    iommu_route_t route;
} iommu_group_info_t;
void iommu_groups_init(void);
int iommu_pci_group(uint16_t segment, uint8_t bus, uint8_t dev, uint8_t fn,
                    iommu_group_info_t *out);

/* Domain API. Caller serializes operations, owns source PMM frames until
 * map returns, and quiesces the device before bind/unbind. */
#define IOMMU_READ  1u /* device reads memory */
#define IOMMU_WRITE 2u /* device writes memory */
typedef struct iommu_domain iommu_domain_t;
iommu_domain_t *iommu_domain_create(enum iommu_kind kind);
void iommu_domain_destroy(iommu_domain_t *d);
int iommu_domain_map(iommu_domain_t *d, const uint64_t *frames, size_t pages,
                     uint64_t mask, unsigned prot, uint64_t *iova);
/* Alignment is a power of two in bytes, at least PAGE_SIZE. */
int iommu_domain_map_aligned(iommu_domain_t *d,const uint64_t *frames,size_t pages,
                     uint64_t mask,unsigned prot,uint64_t alignment,uint64_t *iova);
int iommu_domain_unmap(iommu_domain_t *d, uint64_t iova, size_t pages);
int iommu_domain_lookup(iommu_domain_t *d, uint64_t iova, uint64_t *phys,
                        unsigned *prot);

int iommu_translation_requested(void);
int iommu_reserved_requested(void);
int iommu_translation_available(void);
int iommu_translation_unit_available(unsigned index);
int iommu_domain_bind(iommu_domain_t *d, const iommu_route_t *route);
/* For a driver of the kernel: every memory range the firmware names for this
 * requester is mapped, also one the boot memory map doesn't confirm. */
int iommu_domain_bind_trusted(iommu_domain_t *d, const iommu_route_t *route);
/* Returns a stopped requester to direct DMA. The domain and all its pages
 * stay allocated: nobody can prove that the device has forgotten them. */
int iommu_domain_abandon(iommu_domain_t *d);
int iommu_domain_unbind(iommu_domain_t *d);
int iommu_domain_healthy(const iommu_domain_t *d);
/* The remapper refused an access of this requester since it was bound. The
 * access did nothing, so the domain itself is still healthy. */
int iommu_domain_faulted(const iommu_domain_t *d);
void iommu_domain_quarantine(iommu_domain_t *d);

/* Runtime diagnostics use existing MX_INFO_DRIVER_STATE properties. */
typedef struct iommu_stats {
    uint64_t maps, unmaps, mapped_pages, reserved_pages, invalidations, failures, faults, overflows;
    uint64_t large_2m, large_1g;
    unsigned domains, failed;
    uint16_t last_requester;
    unsigned last_reason;
    uint64_t last_address;
} iommu_stats_t;
/* fatal: not a refused access but tables the hardware can't use. Returns
 * whether to log it: a device in a loop must not fill the kernel log. */
int iommu_fault_record(unsigned unit, uint16_t rid, unsigned reason, uint64_t address, int fatal);
void iommu_fault_overflow(unsigned unit);
int iommu_stats(unsigned unit, iommu_stats_t *out);
struct info_buf;
void iommu_inspect(struct info_buf *b);

#endif
