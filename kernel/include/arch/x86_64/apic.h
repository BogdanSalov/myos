#ifndef APIC_H
#define APIC_H

#include <types.h>

/*
 * Interrupt controllers: the local APIC of the CPU and the I/O APIC
 * (kernel/arch/x86_64/apic.c), described by the ACPI MADT: without them the kernel stops.
 * The ISA interrupts keep their vectors (32 + IRQ); PCI devices use MSI or
 * MSI-X with vectors from IRQ_MSI_FIRST
 */
#define IRQ_VECTOR_BASE     0x20
#define IRQ_MSI_FIRST       0x50
#define IRQ_MSI_LAST        0x6F
#define IRQ_LOCAL_TIMER     0x30        // local APIC timer (kernel/arch/x86_64/timer.c)
#define IRQ_YIELD           0x31        // software interrupt: run the scheduler now
#define IRQ_IPI_FIRST       0xF0        // inter-processor interrupts
#define IRQ_IPI_RESCHED     0xF0        // run the scheduler (a process woke up)
#define IRQ_IPI_TEST        0xF1        // self test at boot
#define IRQ_IPI_TLB         0xF2        // flush a TLB entry (tlb_flush_kernel)
#define IRQ_IPI_LAST        0xF7
#define IRQ_SPURIOUS        0xFF

// Local APIC registers (kernel/arch/x86_64/timer.c programs the timer)
#define LAPIC_LVT_TIMER     0x320
#define LAPIC_TIMER_INIT    0x380
#define LAPIC_TIMER_CUR     0x390
#define LAPIC_TIMER_DIV     0x3E0

void apic_init();
int apic_enabled();             // 0 before apic_init
uint32_t apic_id();
// End of interrupt for a hardware vector
void irq_eoi(uint64_t vector);
// An ISA interrupt got a handler: routes it through the I/O APIC
void irq_enable_isa(int irq);
// A free vector for MSI/MSI-X, 0 if none is left
uint8_t irq_alloc_vector();
// Gives it back: the device must not send it any more (one still on its way may arrive)
void irq_free_vector(uint8_t vector);
void irq_quarantine_vector(uint8_t vector); /* failed remapping invalidation */
int irq_is_hardware(uint64_t vector);
/*
 * Which CPU takes a device interrupt. Until irq_balance (after the scheduler
 * runs on every CPU) all go to the boot CPU; then the device vectors are
 * spread over the CPUs, physical cores first, and new ones take the next CPU.
 * Kernel command line "noirqbalance": all stay on CPU 0
 */
void irq_balance();
int irq_set_cpu(uint8_t vector, int cpu);   // 0, -1 if not a device vector or no such CPU
// irq_balance gives the vector to this CPU, not to the next one (a queue of this CPU). Set
// it before the vector is given to the device
void irq_set_home(uint8_t vector, int cpu);
int irq_get_cpu(uint8_t vector);            // -1: not a routed device vector
uint8_t irq_vector_apic(uint8_t vector);    // local APIC id a new MSI vector is sent to
void irq_msi_register(uint8_t vector);      // kernel/drivers/pci/pci.c: an MSI/MSI-X vector is in use
int apic_is_x2apic();      // the local APICs are in x2APIC mode (MSRs)
uint32_t lapic_read(uint32_t reg);
void lapic_write(uint32_t reg, uint32_t v);
int ioapic_has_gsi(uint32_t gsi);
int ioapic_gsi_free(uint32_t gsi);
void ioapic_route_nmi(uint32_t gsi);
void lapic_send_ipi(uint32_t apic_id, uint8_t vector);
void lapic_send_self_ipi(uint8_t vector);
void lapic_send_nmi_others();
// Starting the other CPUs (kernel/arch/x86_64/smp.c)
void lapic_send_init(uint32_t apic_id);
void lapic_send_sipi(uint32_t apic_id, uint8_t page);
void lapic_init_ap();           // on the AP
uint32_t lapic_id();             // of this CPU

#endif
