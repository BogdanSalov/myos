#include <stdint.h>
#include <arch/arm64/gicv3.h>
#include <arch/arm64/timer.h>

#define GICD_CTLR             0x0000
#define GICD_IGROUPR          0x0080
#define GICD_ISENABLER        0x0100
#define GICD_ICENABLER        0x0180
#define GICD_IPRIORITYR       0x0400

#define GICR_WAKER            0x0014
#define GICR_SGI_BASE         0x10000
#define GICR_IGROUPR0         0x10080
#define GICR_ISENABLER0       0x10100
#define GICR_IPRIORITYR0      0x10400

#define GICD_CTLR_ENABLE_G1NS  (1u << 1)
#define GICD_CTLR_ARE_NS       (1u << 5)
#define GICR_WAKER_PROCESSOR_SLEEP (1u << 1)
#define GICR_WAKER_CHILDREN_ASLEEP (1u << 2)
#define GIC_INTID_SPURIOUS_MIN 1020u
#define GIC_SGI_TEST_ID        1u
#define GIC_PPI_PHYSICAL_TIMER  30u

static volatile uint32_t *const gicd =
    (volatile uint32_t *)ARM64_GICD_BASE;
static volatile uint32_t *const gicr =
    (volatile uint32_t *)ARM64_GICR_BASE;
static volatile uint64_t irq_test_count;

static inline void mmio_write32(volatile uint32_t *base,
                                uintptr_t offset, uint32_t value) {
    base[offset / sizeof(uint32_t)] = value;
}

static inline uint32_t mmio_read32(volatile uint32_t *base,
                                   uintptr_t offset) {
    return base[offset / sizeof(uint32_t)];
}

static inline void mmio_write8(volatile uint8_t *base,
                               uintptr_t offset, uint8_t value) {
    base[offset] = value;
}

static inline void gic_dsb(void) {
    __asm__ volatile("dsb sy" ::: "memory");
}

static int wait_gicr_awake(void) {
    volatile uint32_t *rd = (volatile uint32_t *)ARM64_GICR_BASE;
    uint32_t waker = mmio_read32(rd, GICR_WAKER);

    waker &= ~GICR_WAKER_PROCESSOR_SLEEP;
    mmio_write32(rd, GICR_WAKER, waker);
    gic_dsb();

    for(uint32_t i = 0; i < 1000000u; ++i) {
        if(!(mmio_read32(rd, GICR_WAKER) &
             GICR_WAKER_CHILDREN_ASLEEP))
            return 0;
    }
    return -1;
}

int arm64_gicv3_init(void) {
    uint64_t value;

    /* Enable the EL1 system-register CPU interface. */
    __asm__ volatile("mrs %0, ICC_SRE_EL1" : "=r"(value));
    value |= 1u; /* SRE */
    __asm__ volatile("msr ICC_SRE_EL1, %0\n\tisb"
                     :: "r"(value) : "memory");
    __asm__ volatile("mrs %0, ICC_SRE_EL1" : "=r"(value));
    if(!(value & 1u))
        return -1;

    if(wait_gicr_awake() != 0)
        return -2;

    /* All implemented SGIs/PPIs are Group 1 Non-secure, initially disabled. */
    mmio_write32(gicr, GICR_SGI_BASE + GICR_IGROUPR0, 0xffffffffu);
    mmio_write32(gicr, GICR_SGI_BASE + GICR_ISENABLER0,
                 (1u << GIC_SGI_TEST_ID) | (1u << GIC_PPI_PHYSICAL_TIMER));
    mmio_write8((volatile uint8_t *)gicr,
                GICR_SGI_BASE + GICR_IPRIORITYR0 + GIC_SGI_TEST_ID,
                0x80u);
    mmio_write8((volatile uint8_t *)gicr,
                GICR_SGI_BASE + GICR_IPRIORITYR0 + GIC_PPI_PHYSICAL_TIMER,
                0x80u);

    /* Route the distributor to the affinity-routing GICv3 model. */
    mmio_write32(gicd, GICD_CTLR, 0);
    gic_dsb();
    mmio_write32(gicd, GICD_CTLR,
                 GICD_CTLR_ARE_NS | GICD_CTLR_ENABLE_G1NS);
    gic_dsb();

    /* Configure the CPU interface for Group 1 interrupts. */
    value = 0xffu;
    __asm__ volatile("msr ICC_PMR_EL1, %0" :: "r"(value) : "memory");
    value = 0;
    __asm__ volatile("msr ICC_BPR1_EL1, %0" :: "r"(value) : "memory");
    value = 1;
    __asm__ volatile("msr ICC_IGRPEN1_EL1, %0\n\tisb"
                     :: "r"(value) : "memory");

    return 0;
}

void arm64_gicv3_handle_irq(void) {
    uint64_t iar;
    uint32_t intid;

    __asm__ volatile("mrs %0, ICC_IAR1_EL1" : "=r"(iar));
    intid = (uint32_t)(iar & 0xffffffu);

    if(intid >= GIC_INTID_SPURIOUS_MIN)
        return;

    if(intid == GIC_SGI_TEST_ID)
        ++irq_test_count;
    else if(intid == GIC_PPI_PHYSICAL_TIMER)
        arm64_timer_handle_irq();

    /* EOImode is left disabled: EOIR performs priority drop and deactivation. */
    __asm__ volatile("msr ICC_EOIR1_EL1, %0\n\tisb"
                     :: "r"(iar) : "memory");
}

void arm64_gicv3_send_sgi(uint8_t intid) {
    uint64_t mpidr, sgi;

    __asm__ volatile("mrs %0, MPIDR_EL1" : "=r"(mpidr));
    sgi = ((mpidr >> 32) & 0xffffffu) << 48; /* Aff3 */
    sgi |= ((mpidr >> 16) & 0xffu) << 32;    /* Aff2 */
    sgi |= ((mpidr >> 8) & 0xffu) << 16;     /* Aff1 */
    sgi |= 1ull << (mpidr & 0xffu);         /* Target this PE by Aff0 */
    sgi |= ((uint64_t)(intid & 0xfu)) << 24; /* INTID */
    __asm__ volatile("msr ICC_SGI1R_EL1, %0\n\tisb"
                     :: "r"(sgi) : "memory");
}

uint64_t arm64_gicv3_test_count(void) {
    return irq_test_count;
}
