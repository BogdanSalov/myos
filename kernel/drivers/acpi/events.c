#include <drivers/acpi_events.h>
#include <drivers/acpi_ec.h>
#include <drivers/acpi_devices.h>
#include <drivers/acpi.h>
#include <drivers/io.h>
#include <arch/x86_64/apic.h>
#include <arch/x86_64/idt.h>
#include <arch/x86_64/gdt.h>
#include <arch/x86_64/timer.h>
#include <boot_info.h>
#include <shared/string.h>
#include <shared/handle.h>
#include <proc/info.h>

static uint16_t status_port, enable_port;
static uint8_t mask;
static unsigned pending, active;

static uint32_t le32(const uint8_t *p) {
    return p[0] | ((uint32_t)p[1]<<8) | ((uint32_t)p[2]<<16) | ((uint32_t)p[3]<<24);
}
static int valid_range(uint32_t port, unsigned size) {
    return port && size && port <= 0x10000u-size;
}
static void sci(struct regs *r) {
    (void)r;
    if(!(inportb(status_port) & inportb(enable_port) & mask))
        return;
    /* Level GPE: mask until EC query methods have run; status is W1C. */
    outportb(enable_port,inportb(enable_port) & ~mask);
    __atomic_store_n(&pending,1,__ATOMIC_RELEASE);
    system_news(H_SIGNAL_POWER_CHANGED);
}

int acpi_events_start(void) {
    char opt[8];
    if(!cmdline_get("acpi_ec_sci",opt,sizeof(opt)) || strcmp(opt,"1") ||
       !acpi_ec_owned())
        return AML_UNSUPPORTED;
    acpi_info_t *a = acpi_get_info();
    acpi_table_t *t = acpi_find("FACP");
    if(!t || !t->checksum_ok || t->length < 116 || a->sci_irq >= 16 ||
       a->sci_irq == 2 || a->sci_irq == 0)
        return AML_UNSUPPORTED;
    unsigned irq = a->sci_irq;
    /* Only routes already explicitly described as level/active-low. */
    if((a->isa_flags[irq] & 15) != 15 || !ioapic_has_gsi(a->isa_gsi[irq]) ||
       !ioapic_gsi_free(a->isa_gsi[irq]) || idt_has_handler(IRQ_VECTOR_BASE+irq))
        return AML_UNSUPPORTED;
    const uint8_t *p=t->data;
    struct aml_value gpe;
    if(acpi_device_eval(acpi_ec_path(),"_GPE",NULL,&gpe) ||
       gpe.type != AML_INTEGER || gpe.integer > 255)
        return AML_UNSUPPORTED;
    unsigned g=(unsigned)gpe.integer;
    /* Do not take over shared fixed events or unknown GPE sources. */
    unsigned evtlen=p[88];
    if(evtlen != 4)
        return AML_UNSUPPORTED;
    for(unsigned i=0;i<2;++i) {
        uint32_t port=le32(p+56+4*i);
        if(!port) continue;
        if(!valid_range(port,evtlen) || inportw(port+2))
            return AML_UNSUPPORTED;
    }
    int found=0;
    for(unsigned i=0;i<2;++i) {
        uint32_t port=le32(p+80+4*i);
        unsigned len=p[92+i], first=i ? p[94] : 0;
        if(!len) continue;
        if((len&1) || !valid_range(port,len) || first+len*4 > 256)
            return AML_UNSUPPORTED;
        unsigned half=len/2;
        for(unsigned j=0;j<half;++j) {
            unsigned wanted=(g>=first+j*8 && g<first+j*8+8);
            uint8_t bit=wanted ? (uint8_t)(1u<<(g-first-j*8)) : 0;
            if(inportb(port+half+j) & ~bit)
                return AML_UNSUPPORTED;
            if(wanted) {
                if(found) return AML_UNSUPPORTED;
                found=1;
                status_port=port+j;
                enable_port=port+half+j;
                mask=bit;
            }
        }
    }
    if(!found)
        return AML_NOT_FOUND;
    outportb(enable_port,0);
    outportb(status_port,mask);
    install_ir(IRQ_VECTOR_BASE+irq,IDT_GATE_KERNEL,GDT_KERNEL_CODE,sci);
    irq_set_name(IRQ_VECTOR_BASE+irq,"acpi-ec-sci");
    __atomic_store_n(&active,1,__ATOMIC_RELEASE);
    outportb(enable_port,mask);
    return AML_OK;
}
int acpi_events_pending(void) {
    return __atomic_load_n(&pending,__ATOMIC_ACQUIRE);
}
void acpi_events_service(const struct aml_region_io *io) {
    if(!__atomic_load_n(&active,__ATOMIC_ACQUIRE) ||
       !__atomic_exchange_n(&pending,0,__ATOMIC_ACQ_REL))
        return;
    unsigned i;
    for(i=0;i<16;++i) {
        uint8_t code;
        int rc=acpi_ec_query(&code);
        if(rc == AML_NOT_FOUND || (!rc && !code))
            break;
        if(rc) return; /* leave masked on failure */
        static const char hex[]="0123456789ABCDEF";
        char name[5]={'_','Q',hex[code>>4],hex[code&15],0};
        struct aml_value v;
        rc=acpi_device_eval(acpi_ec_path(),name,io,&v);
        if(rc && rc != AML_NOT_FOUND)
            return;
    }
    if(i==16) return; /* bounded drain; leave masked for unsupported firmware */
    outportb(status_port,mask);
    outportb(enable_port,mask);
}
