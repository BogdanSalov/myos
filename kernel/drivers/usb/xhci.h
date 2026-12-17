#ifndef XHCI_H
#define XHCI_H

/*
 * xHCI registers, TRBs and contexts (eXtensible Host Controller Interface 1.2).
 * Only for kernel/drivers/usb/xhci.c
 */

#include <types.h>

// Capability registers
#define CAP_CAPLENGTH   0x00    // 8 bit
#define CAP_HCIVERSION  0x02    // 16 bit
#define CAP_HCSPARAMS1  0x04
#define CAP_HCSPARAMS2  0x08
#define CAP_HCCPARAMS1  0x10
#define CAP_DBOFF       0x14
#define CAP_RTSOFF      0x18

#define HCS1_MAX_SLOTS(x)   ((x) & 0xFF)
#define HCS1_MAX_INTRS(x)   (((x) >> 8) & 0x7FF)
#define HCS1_MAX_PORTS(x)   (((x) >> 24) & 0xFF)
#define HCS2_SCRATCH(x)     ((((x) >> 21) & 0x1F) << 5 | (((x) >> 27) & 0x1F))
#define HCC1_AC64           (1 << 0)
#define HCC1_CSZ            (1 << 2)
#define HCC1_PPC            (1 << 3)
#define HCC1_XECP(x)        (((x) >> 16) & 0xFFFF)

// Operational registers
#define OP_USBCMD       0x00
#define OP_USBSTS       0x04
#define OP_PAGESIZE     0x08
#define OP_DNCTRL       0x14
#define OP_CRCR         0x18    // 64 bit
#define OP_DCBAAP       0x30    // 64 bit
#define OP_CONFIG       0x38
#define OP_PORTSC(n)    (0x400 + 0x10 * ((n) - 1))

#define CMD_RUN         (1 << 0)
#define CMD_HCRST       (1 << 1)
#define CMD_INTE        (1 << 2)
#define CMD_HSEE        (1 << 3)

#define STS_HCH         (1 << 0)
#define STS_HSE         (1 << 2)
#define STS_EINT        (1 << 3)
#define STS_PCD         (1 << 4)
#define STS_CNR         (1 << 11)
#define STS_HCE         (1 << 12)

#define CRCR_RCS        (1 << 0)
#define CRCR_CA         (1 << 2)
#define CRCR_CRR        (1 << 3)

// PORTSC
#define PORT_CCS        (1 << 0)
#define PORT_PED        (1 << 1)
#define PORT_OCA        (1 << 3)
#define PORT_PR         (1 << 4)
#define PORT_PLS(x)     (((x) >> 5) & 0xF)
#define PORT_PP         (1 << 9)
#define PORT_SPEED(x)   (((x) >> 10) & 0xF)
#define PORT_CSC        (1 << 17)
#define PORT_PEC        (1 << 18)
#define PORT_WRC        (1 << 19)
#define PORT_OCC        (1 << 20)
#define PORT_PRC        (1 << 21)
#define PORT_PLC        (1 << 22)
#define PORT_CEC        (1 << 23)
#define PORT_WPR        (1u << 31)
#define PORT_CHANGES    (PORT_CSC | PORT_PEC | PORT_WRC | PORT_OCC | PORT_PRC | PORT_PLC | PORT_CEC)
// Bits that keep their value when written back (Linux xhci_port_state_to_neutral):
// read only + read/write-sticky. Never PED (1 disables) or the change bits (1 clears)
#define PORT_RO         (PORT_CCS | PORT_OCA | (0xF << 10) | (1 << 30))
#define PORT_RWS        ((0xF << 5) | PORT_PP | (3 << 14) | (7 << 25))

#define PLS_U0          0
#define PLS_DISABLED    4
#define PLS_RXDETECT    5
#define PLS_INACTIVE    6
#define PLS_POLLING     7
#define PLS_COMPLIANCE  10

// Runtime registers: interrupter 0
#define RT_IR0          0x20
#define IR_IMAN         0x00
#define IR_IMOD         0x04
#define IR_ERSTSZ       0x08
#define IR_ERSTBA       0x10    // 64 bit
#define IR_ERDP         0x18    // 64 bit

#define IMAN_IP         (1 << 0)
#define IMAN_IE         (1 << 1)
#define ERDP_EHB        (1 << 3)

// Extended capabilities
#define XCAP_LEGACY     1
#define XCAP_PROTOCOL   2
#define LEGACY_BIOS_OWNED   (1 << 16)
#define LEGACY_OS_OWNED     (1 << 24)
// USBLEGCTLSTS: keep the reserved bits, SMI enables off, status bits cleared (Linux)
#define LEGACY_DISABLE_SMI  ((0x7 << 1) + (0xFF << 5) + (0x7 << 17))
#define LEGACY_SMI_EVENTS   (0x7u << 29)

// TRB
typedef struct {
    uint64_t param;
    uint32_t status;
    uint32_t control;
} __attribute__((packed)) xhci_trb_t;

#define TRB_CYCLE       (1 << 0)
#define TRB_TC          (1 << 1)        // Link: toggle cycle
#define TRB_ENT         (1 << 1)
#define TRB_ISP         (1 << 2)
#define TRB_CHAIN       (1 << 4)
#define TRB_IOC         (1 << 5)
#define TRB_IDT         (1 << 6)
#define TRB_BSR         (1 << 9)        // Address Device: no SET_ADDRESS
#define TRB_DIR_IN      (1 << 16)       // Data / Status stage
#define TRB_TYPE(t)     ((uint32_t) (t) << 10)
#define TRB_GET_TYPE(c) (((c) >> 10) & 0x3F)
#define TRB_SLOT(s)     ((uint32_t) (s) << 24)
#define TRB_GET_SLOT(c) (((c) >> 24) & 0xFF)
#define TRB_EP(e)       ((uint32_t) (e) << 16)
#define TRB_GET_EP(c)   (((c) >> 16) & 0x1F)
#define TRB_TRT_OUT     (2 << 16)       // Setup: transfer type
#define TRB_TRT_IN      (3 << 16)

// TRB types
#define TRB_NORMAL          1
#define TRB_SETUP           2
#define TRB_DATA            3
#define TRB_STATUS          4
#define TRB_LINK            6
#define TRB_NOOP            8
#define TRB_ENABLE_SLOT     9
#define TRB_DISABLE_SLOT    10
#define TRB_ADDRESS_DEVICE  11
#define TRB_CONFIG_EP       12
#define TRB_EVAL_CONTEXT    13
#define TRB_RESET_EP        14
#define TRB_STOP_EP         15
#define TRB_SET_DEQ         16
#define TRB_NOOP_CMD        23
#define TRB_EV_TRANSFER     32
#define TRB_EV_COMMAND      33
#define TRB_EV_PORT         34
#define TRB_EV_HOST         37

// Completion codes
#define CC_SUCCESS          1
#define CC_DATA_BUFFER      2
#define CC_BABBLE           3
#define CC_TRANSACTION      4
#define CC_TRB_ERROR        5
#define CC_STALL            6
#define CC_RESOURCE         7
#define CC_NO_SLOTS         9
#define CC_SHORT_PACKET     13
#define CC_CONTEXT_STATE    19
#define CC_STOPPED          26
#define CC_STOPPED_LEN      27

#define CC_TIMEOUT          256     // ours: no event in time
#define CC_DEAD             257     // ours: the controller stopped working

// Endpoint context: types and states
#define EP_BULK_OUT     2
#define EP_CONTROL      4
#define EP_BULK_IN      6
#define EP_INT_OUT      3
#define EP_INT_IN       7
#define EP_STATE_DISABLED   0
#define EP_STATE_RUNNING    1
#define EP_STATE_HALTED     2
#define EP_STATE_STOPPED    3
#define EP_STATE_ERROR      4

#define RING_TRBS       256     // one page

#endif
