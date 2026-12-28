#include "amd_internal.h"
#include <arch/x86_64/apic.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/timer.h>

/* Published before enabling MSI. Routes live until reboot, including faulted
 * routes: an in-flight interrupt must not reach an unrelated driver. */
static amd_gpu_t *owners[256];
static void amd_irq(struct regs *r) {
    if(r->int_no>=256) return;
    amd_gpu_t *g=__atomic_load_n(&owners[r->int_no],__ATOMIC_ACQUIRE);
    if(g) amd_ih_handle(g);
}
int amd_ih_msi_attach(amd_gpu_t *g) {
    pci_dev_t *d=g->dev;
    uint16_t cap=pci_find_cap(d,5);
    if(!cap || cap>0xecU || pci_find_cap(d,0x11) || g->ih_hw.vector)
        return -1;
    uint16_t ctl=pci_config_read16(d->segment,d->bus,d->dev,d->func,cap+2);
    if(ctl==0xffffU || (ctl&1U)) return -1;
    uint8_t vector=irq_alloc_vector();
    if(!vector) return -1;
    g->ih_hw.vector=vector;
    __atomic_store_n(&owners[vector],g,__ATOMIC_RELEASE);
    install_ir(vector,IDT_GATE_KERNEL,GDT_KERNEL_CODE,amd_irq);
    irq_set_name(vector,"amdgpu-ih");
    /* Keep the vector installed even if attach partially fails. */
    if(pci_enable_msi(d,vector)<0) return -1;
    ctl=pci_config_read16(d->segment,d->bus,d->dev,d->func,cap+2);
    return ctl!=0xffffU && (ctl&1U) ? 0:-1;
}
