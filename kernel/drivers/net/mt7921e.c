/*
 * MediaTek MT7921 (PCIe): bring-up, scans, and the operations for the network
 * core. Joining and the data path are in mt7921e_sta.c.
 */
#include <drivers/random.h>
#include <types.h>
#include <boot_info.h>
#include <drivers/pci.h>
#include <drivers/mmio.h>
#include <drivers/dma_mem.h>
#include <drivers/net/mt7921e.h>
#include <drivers/net/mt7921e_regdom.h>
#include <drivers/net/mt7921e_resources.h>
#include <drivers/net/mt7921e_fw.h>
#include <drivers/net/mt7921e_dma.h>
#include <drivers/net/mt7921e_sta.h>
#include <arch/x86_64/clock.h>
#include <drivers/net/mt7921e_mcu.h>
#include <shared/string.h>
#include <net/netdev.h>
#include <net/ethernet.h>
#include <net/wireless.h>
#include <net/uaccess.h>
#include <shared/errno.h>
#include <shared/net/netctl.h>
#include <proc/spinlock.h>
#include <proc/waitq.h>
#include <kmsg.h>

#define MTK_VENDOR_ID       0x14C3
#define MT7921E_DEVICE_ID   0x7961
#define MT7921E_ALT_ID      0x0608
#define PCI_CAP_EXP         0x10

static const pci_id_t mt7921e_ids[] = {
    PCI_DEVICE_ID(MTK_VENDOR_ID, MT7921E_DEVICE_ID),
    PCI_DEVICE_ID(MTK_VENDOR_ID, MT7921E_ALT_ID),
    PCI_ID_END
};

static volatile uint8_t *mt7921e_mmio;
static pci_dev_t *mt7921e_pci_device;
static mt7921e_mcu_capabilities_t mt7921e_capabilities;
static int mt7921e_ready;
static char mt7921e_country[2] = {'0', '0'};
static netdev_t mt7921e_netdev;
static int mt7921e_netdev_registered;
static const netdev_ops_t mt7921e_netdev_ops;
static void mt7921e_bringup_failed(const char *stage);
static int mt7921e_probe_ready;

static int mt7921e_capabilities_valid(const mt7921e_mcu_capabilities_t *caps) {
    if(caps == NULL || caps->spatial_streams == 0U ||
       caps->spatial_streams > 2U)
        return 0;

    uint8_t mac_or = 0U;
    uint8_t mac_and = 0xffU;
    for(unsigned i = 0U; i < 6U; i++) {
        mac_or |= caps->mac_address[i];
        mac_and &= caps->mac_address[i];
    }

    /* Reject an unset, broadcast, or multicast interface address. */
    if(mac_or == 0U || mac_and == 0xffU ||
       (caps->mac_address[0] & 1U) != 0U)
        return 0;
    return 1;
}

static const wireless_ops_t mt7921e_wireless_ops;

static int mt7921e_register_netdev(void) {
    if(mt7921e_netdev_registered)
        return 0;
    memset(&mt7921e_netdev,0,sizeof(mt7921e_netdev));
    ether_setup(&mt7921e_netdev);
    memcpy(mt7921e_netdev.dev_addr,mt7921e_capabilities.mac_address,6U);
    mt7921e_netdev.driver="mt7921e";
    mt7921e_netdev.ops=&mt7921e_netdev_ops;
    mt7921e_netdev.priv=&mt7921e_netdev;
    mt7921e_netdev.carrier=0;
    mt7921e_netdev.wireless=&mt7921e_wireless_ops;
    if(netdev_register(&mt7921e_netdev,"wlan%d")<0)
        return -1;
    mt7921e_netdev_registered=1;
    return 0;
}

/* The scan or join state changed: say so on the network events channels. */
static void mt7921e_state_changed(uint32_t events) {
    netdev_event_post(&mt7921e_netdev, events);
}

static spinlock_t mt7921e_scan_lock = SPINLOCK_INIT("mt7921e scan");
static mt7921e_scan_status_t mt7921e_scan_state = MT7921E_SCAN_IDLE;
static uint8_t mt7921e_scan_seq;
static uint64_t mt7921e_scan_deadline;
/* Allow firmware time to finish before the CLI's 60-second timeout. */
#define MT7921E_SCAN_TIMEOUT_NS (55ULL * NSEC_PER_SEC)
static int mt7921e_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void) id;

    pci_bar_t *bar = &dev->bar[0];
    if((bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64) ||
       bar->addr == 0 || bar->size < MT7921E_DMA_REQUIRED_MMIO_SIZE) {
        printk(KERN_ERR "mt7921e: %02x:%02x.%x BAR0 is invalid or too small "
               "(need at least 0x%lx bytes)\n",
               dev->bus, dev->dev, dev->func,
               (unsigned long) MT7921E_DMA_REQUIRED_MMIO_SIZE);
        return -1;
    }

    uint16_t pcie = pci_find_cap(dev, PCI_CAP_EXP);
    if(pcie == 0) {
        printk(KERN_ERR "mt7921e: %02x:%02x.%x has no PCI Express capability\n",
               dev->bus, dev->dev, dev->func);
        return -1;
    }

    void *mmio = pci_map_bar(dev, 0, 0);
    if(mmio == NULL) {
        printk(KERN_ERR "mt7921e: unable to map BAR0 at 0x%lx (%lu bytes)\n",
               (unsigned long) bar->addr, (unsigned long) bar->size);
        return -1;
    }

    mt7921e_pci_device = dev;
    mt7921e_mmio = (volatile uint8_t *) mmio;

    if(pci_stop_dma_checked(dev) < 0) {
        printk(KERN_ERR "mt7921e: unable to quiesce PCI DMA\n");
        mt7921e_pci_device = NULL;
        mt7921e_mmio = NULL;
        return -1;
    }

    if(mt7921e_power_init(mmio, (size_t) bar->size) < 0) {
        printk(KERN_ERR "mt7921e: PCIe ownership or WFSYS reset failed\n");
        (void) pci_disable_busmaster(dev);
        mt7921e_pci_device = NULL;
        mt7921e_mmio = NULL;
        return -1;
    }

    if(mt7921e_dma_prepare(dev,mmio, (size_t) bar->size) < 0) {
        printk(KERN_ERR "mt7921e: WFDMA pre-firmware preparation failed\n");
        mt7921e_bringup_failed("WFDMA ring preparation");
        return -1;
    }

    if(mt7921e_dma_reset() < 0) {
        mt7921e_bringup_failed("WFDMA/DMASHDL reset");
        return -1;
    }

    if(pci_enable_busmaster(dev)<0){
        mt7921e_bringup_failed("PCI bus mastering");
        return -1;
    }
    if(mt7921e_dma_start() < 0) {
        mt7921e_bringup_failed("WFDMA start");
        return -1;
    }

    mt7921e_probe_ready=1;
    return 0;
}

static pci_driver_t mt7921e_driver = {
    .name = "mt7921e",
    .ids = mt7921e_ids,
    .probe = mt7921e_probe,
};

static void mt7921e_bringup_failed(const char *stage) {
    mt7921e_probe_ready=0;
    printk(KERN_ERR "mt7921e: initialization failed at %s\n", stage);
    if(mt7921e_dma_is_prepared()) {
        if(mt7921e_dma_stop() < 0) {
            printk(KERN_ERR "mt7921e: DMA did not quiesce; retaining rings and bus mastering\n");
            return;
        }
        if(!mt7921e_pci_device || pci_stop_dma_checked(mt7921e_pci_device)) {
            printk(KERN_ERR "mt7921e: PCI DMA shutdown unconfirmed; retaining rings\n");
            return;
        }
        if(mt7921e_dma_release()<0){
            printk(KERN_ERR "mt7921e: retaining DMA ownership after failed release\n");
            return;
        }
        mt7921e_firmware_release();
    } else if(mt7921e_pci_device) {
        (void) pci_disable_busmaster(mt7921e_pci_device);
    }
    if(mt7921e_mmio && mt7921e_pci_device) {
        (void) mt7921e_power_release((volatile void *) mt7921e_mmio,
                                    (size_t) mt7921e_pci_device->bar[0].size);
        mt7921e_mmio = NULL;
    }
}

void mt7921e_firmware_init(void) {
    if(!mt7921e_probe_ready || mt7921e_mmio == NULL || mt7921e_pci_device == NULL)
        return;
    if(mt7921e_firmware_load() < 0) {
        printk(KERN_WARNING "mt7921e: firmware files missing or invalid; expected /system/firmware/mediatek\n");
        mt7921e_bringup_failed("firmware file validation");
        return;
    }

    if(mt7921e_mcu_driver_own() < 0) {
        mt7921e_bringup_failed("MCU driver ownership");
        return;
    }
    if(mt7921e_firmware_download() < 0) {
        mt7921e_bringup_failed("firmware download or N9 readiness");
        return;
    }
    if(mt7921e_mcu_get_capabilities(&mt7921e_capabilities) < 0) {
        mt7921e_bringup_failed("GET_NIC_CAPAB");
        return;
    }
    if(!mt7921e_capabilities_valid(&mt7921e_capabilities)) {
        printk(KERN_ERR
               "mt7921e: invalid firmware capabilities (MAC %02x:%02x:%02x:%02x:%02x:%02x, NSS=%u)\n",
               mt7921e_capabilities.mac_address[0],
               mt7921e_capabilities.mac_address[1],
               mt7921e_capabilities.mac_address[2],
               mt7921e_capabilities.mac_address[3],
               mt7921e_capabilities.mac_address[4],
               mt7921e_capabilities.mac_address[5],
               mt7921e_capabilities.spatial_streams);
        mt7921e_bringup_failed("invalid GET_NIC_CAPAB data");
        return;
    }
    char requested_country[8];
    if(cmdline_get("wifi_country", requested_country, sizeof(requested_country))) {
        if(strcmp(requested_country, "UA") == 0)
            memcpy(mt7921e_country, "UA", sizeof(mt7921e_country));
        else if(strcmp(requested_country, "00") != 0)
            printk(KERN_WARNING "mt7921e: unsupported wifi_country; using 00\n");
    }
    int clc_result = mt7921e_firmware_apply_clc(mt7921e_capabilities.chip_cap,
                                               mt7921e_country);
    if(clc_result == 1) {
        printk(KERN_WARNING "mt7921e: firmware has no complete UA CLC profile; using 00\n");
        memcpy(mt7921e_country, "00", sizeof(mt7921e_country));
        clc_result = mt7921e_firmware_apply_clc(mt7921e_capabilities.chip_cap,
                                                mt7921e_country);
    }
    if(clc_result < 0) {
        mt7921e_bringup_failed("CLC firmware configuration");
        return;
    }

    /*
     * Match mt76_connac_mcu_set_mac_enable(): MAC_INIT_CTRL, enable=1,
     * band=0. Wait for the MCU acknowledgement before publishing the device.
     */
    const uint8_t mac_enable_request[4] = {1U, 0U, 0U, 0U};
    uint8_t mac_enable_response[16];
    size_t mac_enable_response_length = 0U;
    if(mt7921e_mcu_send(0xedU, 0x46U, MT7921E_MCU_F_SET,
                        mac_enable_request, sizeof(mac_enable_request),
                        mac_enable_response, sizeof(mac_enable_response),
                        &mac_enable_response_length, 3000U) < 0) {
        mt7921e_bringup_failed("MAC_INIT_CTRL");
        return;
    }

    if(mt7921e_mac_setup() < 0)
        printk(KERN_WARNING "mt7921e: MAC settings were not accepted\n");
    /* RTS before frames and aggregates longer than 2347 bytes (PROTECT_CTRL). */
    static const uint8_t rts_request[12] = {1U, 0U, 0U, 0U, 0x2bU, 0x09U, 0U, 0U, 2U, 0U, 0U, 0U};
    if(mt7921e_mcu_send(0xedU, 0x3eU, MT7921E_MCU_F_SET, rts_request, sizeof(rts_request),
                        mac_enable_response, sizeof(mac_enable_response),
                        &mac_enable_response_length, 3000U) < 0)
        printk(KERN_WARNING "mt7921e: RTS threshold was not accepted\n");

    if(mt7921e_mcu_set_channel_domain(mt7921e_country, mt7921e_capabilities.band_5ghz, 3000U) < 0) {
        mt7921e_bringup_failed("SET_CHAN_DOMAIN");
        return;
    }

    if(mt7921e_mcu_set_rx_path(1U, 1U,
                               mt7921e_capabilities.spatial_streams,
                               3000U) < 0) {
        mt7921e_bringup_failed("SET_RX_PATH");
        return;
    }

    if(mt7921e_resources_init_station_profile() < 0) {
        mt7921e_bringup_failed("wireless resource profile");
        return;
    }

    if(mt7921e_mcu_init_scan_interface(mt7921e_capabilities.mac_address, 3000U) < 0) {
        mt7921e_bringup_failed("scan interface and beacon filter");
        return;
    }
    if(mt7921e_register_netdev()<0) {
        mt7921e_bringup_failed("network device registration");
        return;
    }

    mt7921e_sta_settings_t settings = { .generation = 6U, .wpa3 = 1U };
    char value[8];
    memcpy(settings.country, mt7921e_country, sizeof(settings.country));
    if(cmdline_get("wifi_gen", value, sizeof(value)) && value[0] >= '4' && value[0] <= '6')
        settings.generation = (uint8_t) (value[0] - '0');
    if(cmdline_get("wifi_wpa3", value, sizeof(value)) && value[0] == '0')
        settings.wpa3 = 0U;
    mt7921e_sta_init(&mt7921e_netdev, &mt7921e_capabilities, &settings);

    /*
     * Publish readiness only after both public interfaces are registered.
     * The periodic worker and netdev poll are gated by this flag; setting it
     * earlier could let them touch partially initialized driver state.
     */
    mt7921e_ready = 1;
    mt7921e_state_changed(NETCTL_EV_WIFI_SCAN | NETCTL_EV_WIFI_CONNECT);
    printk(KERN_INFO "mt7921e: %s ready (regulatory domain %c%c, 5 GHz=%u, HT=%u VHT=%u HE=%u, "
           "width code %u, %u streams)\n",
           mt7921e_netdev.name, mt7921e_country[0], mt7921e_country[1],
           !!mt7921e_capabilities.band_5ghz, mt7921e_capabilities.ht, mt7921e_capabilities.vht,
           mt7921e_capabilities.he, mt7921e_capabilities.max_bandwidth,
           mt7921e_capabilities.spatial_streams);
}

int mt7921e_is_ready(void) {
    return mt7921e_ready;
}

int mt7921e_get_capabilities(mt7921e_mcu_capabilities_t *capabilities) {
    if(!mt7921e_ready || capabilities == NULL)
        return -1;
    memcpy(capabilities, &mt7921e_capabilities, sizeof(*capabilities));
    return 0;
}


typedef struct __attribute__((packed)) {
    uint8_t sequence;
    uint8_t bss_index;
    uint8_t scan_type;
    uint8_t ssid_type;
    uint8_t ssids_count;
    uint8_t probe_request_count;
    uint8_t scan_function;
    uint8_t version;
    struct {
        uint32_t length;
        uint8_t data[MT7921E_SCAN_MAX_SSID_LEN];
    } ssids[MT7921E_SCAN_MAX_SSIDS];
    uint16_t probe_delay_ms;
    uint16_t channel_dwell_ms;
    uint16_t timeout_ms;
    uint8_t channel_type;
    uint8_t channels_count;
    mt7921e_scan_channel_t channels[32];
    uint16_t ies_length;
    uint8_t ies[600];
    uint8_t extended_channels_count;
    uint8_t extended_ssids_count;
    uint16_t minimum_channel_dwell_ms;
    mt7921e_scan_channel_t extended_channels[32];
    struct {
        uint32_t length;
        uint8_t data[MT7921E_SCAN_MAX_SSID_LEN];
    } extended_ssids[6];
    uint8_t bssid[6];
    uint8_t random_mac[6];
    uint8_t reserved[63];
    uint8_t ssid_type_extended;
} mt7921e_hw_scan_request_t;

_Static_assert(sizeof(mt7921e_hw_scan_request_t) == 1186U,
               "MT7921E hardware scan request layout mismatch");
_Static_assert(__builtin_offsetof(mt7921e_hw_scan_request_t, ssids) == 8U,
               "MT7921E scan SSID offset mismatch");
_Static_assert(__builtin_offsetof(mt7921e_hw_scan_request_t, channels) == 160U,
               "MT7921E scan channel offset mismatch");
_Static_assert(__builtin_offsetof(mt7921e_hw_scan_request_t, ies) == 226U,
               "MT7921E scan IE offset mismatch");
_Static_assert(__builtin_offsetof(mt7921e_hw_scan_request_t, extended_channels) == 830U,
               "MT7921E extended channel offset mismatch");
_Static_assert(__builtin_offsetof(mt7921e_hw_scan_request_t, ssid_type_extended) == 1185U,
               "MT7921E scan extension offset mismatch");

static void mt7921e_store_le32(uint8_t *p, uint32_t value) {
    p[0] = (uint8_t) value;
    p[1] = (uint8_t) (value >> 8);
    p[2] = (uint8_t) (value >> 16);
    p[3] = (uint8_t) (value >> 24);
}

int mt7921e_scan_start(const mt7921e_scan_request_t *request) {
    if(!mt7921e_ready)
        return -ENODEV;
    if(request == NULL || request->passive > 1U ||
       request->ssid_count > MT7921E_SCAN_MAX_SSIDS ||
       request->channel_count > MT7921E_SCAN_MAX_CHANNELS)
        return -EINVAL;

    for(uint8_t i = 0; i < request->ssid_count; i++)
        if(request->ssids[i].length > MT7921E_SCAN_MAX_SSID_LEN)
            return -EINVAL;
    mt7921e_reg_channel_t domain[MT7921E_SCAN_MAX_CHANNELS];
    int band_5ghz = mt7921e_capabilities.band_5ghz;
    size_t channel_count = request->channel_count;
    if(!channel_count)
        channel_count = mt7921e_reg_channels(mt7921e_country, band_5ghz, domain);
    int passive = request->passive;
    for(size_t i = 0; i < channel_count; i++) {
        int flags = request->channel_count ?
                    mt7921e_reg_channel(mt7921e_country, band_5ghz, request->channels[i]) :
                    domain[i].flags;
        if(flags < 0)
            return -EINVAL;
        /* The MCU scan type applies to the entire list. */
        if(flags & (MT7921E_CHAN_NO_IR | MT7921E_CHAN_RADAR))
            passive = 1;
    }

    uint64_t irq_flags = spin_lock_irqsave(&mt7921e_scan_lock);
    if(mt7921e_scan_state == MT7921E_SCAN_ACTIVE) {
        spin_unlock_irqrestore(&mt7921e_scan_lock, irq_flags);
        return -EBUSY;
    }
    uint8_t sequence = (uint8_t) ((mt7921e_scan_seq + 1U) & 0x7fU);
    if(sequence == 0)
        sequence = 1;
    if(sequence == mt7921e_mcu_scan_done_sequence()) {
        sequence = (uint8_t) ((sequence % 127U) + 1U);
    }
    mt7921e_scan_results_clear();
    mt7921e_scan_seq = sequence;
    mt7921e_scan_state = MT7921E_SCAN_ACTIVE;
    mt7921e_scan_deadline = 0;
    spin_unlock_irqrestore(&mt7921e_scan_lock, irq_flags);
    mt7921e_state_changed(NETCTL_EV_WIFI_SCAN);

    mt7921e_hw_scan_request_t wire;
    memset(&wire, 0, sizeof(wire));
    wire.sequence = sequence;
    wire.bss_index = 0;
    /*
     * START_HW_SCAN is a legacy Connac2 CE command, not a UNI command.
     * As in mt76, an empty SSID entry requests active wildcard probing.
     * Only nonempty SSIDs are sent in the firmware's SSID array.
     */
    wire.scan_type = !passive && request->ssid_count != 0U;
    wire.probe_request_count = wire.scan_type ? 2U : 0U;
    wire.version = 1U;
    wire.scan_function = 1U << 5; /* Connac2 split scan */
    memset(wire.bssid, 0xff, sizeof(wire.bssid));

    int wildcard = 0;
    for(uint8_t i = 0; i < request->ssid_count; i++) {
        if(request->ssids[i].length == 0U) {
            wildcard = 1;
            continue;
        }
        uint8_t slot = wire.ssids_count++;
        mt7921e_store_le32((uint8_t *)&wire + 8U + (size_t)slot * 36U,
                          request->ssids[i].length);
        memcpy(wire.ssids[slot].data, request->ssids[i].data,
               request->ssids[i].length);
    }
    wire.ssid_type = wire.ssids_count ? (1U << 2) : 1U;
    wire.ssid_type_extended = wire.ssids_count && !wildcard;

    /* Scan the explicit list, as mt76 does when the channel set fits. */
    wire.channel_type = 4U;
    wire.channels_count = channel_count > 32U ? 32U : channel_count;
    wire.extended_channels_count = channel_count - wire.channels_count;
    for(size_t i = 0; i < channel_count; i++) {
        mt7921e_scan_channel_t channel = request->channel_count ?
                                           request->channels[i] : domain[i].channel;
        if(i < 32U)
            wire.channels[i] = channel;
        else
            wire.extended_channels[i - 32U] = channel;
    }

    /*
     * Linux mt76 sends MCU_CE_CMD_START_HW_SCAN (0x03) without waiting for
     * a command-result event. 0x16 is SET_BSS_CONNECTED, not a scan command;
     * wrapping it in a UNI header makes firmware reject the request.
     */
    int result = mt7921e_mcu_send_no_response(0x03U, 0U, MT7921E_MCU_F_SET,
                                              &wire, sizeof(wire), 3000U);
    if(result < 0 && result != -EBUSY)
        printk(KERN_ERR "mt7921e: START_HW_SCAN submit failed seq=%u result=%d\n",
               sequence, result);
    irq_flags = spin_lock_irqsave(&mt7921e_scan_lock);
    if(result < 0)
        mt7921e_scan_state = MT7921E_SCAN_FAILED;
    else
        mt7921e_scan_deadline = clock_ns() + MT7921E_SCAN_TIMEOUT_NS;
    spin_unlock_irqrestore(&mt7921e_scan_lock, irq_flags);
    if(result < 0)
        mt7921e_state_changed(NETCTL_EV_WIFI_SCAN);
    return result == -EBUSY ? -EBUSY : result < 0 ? -EIO : 0;
}

mt7921e_scan_status_t mt7921e_scan_status(void) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_scan_lock);
    mt7921e_scan_status_t state = mt7921e_scan_state;
    spin_unlock_irqrestore(&mt7921e_scan_lock, flags);
    return state;
}

/* Publish COMPLETE only after draining RX following the matching SCAN_DONE. */
static void mt7921e_scan_progress(uint8_t drained_sequence, uint64_t now) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_scan_lock);
    if(mt7921e_scan_state != MT7921E_SCAN_ACTIVE || !mt7921e_scan_deadline) {
        spin_unlock_irqrestore(&mt7921e_scan_lock, flags);
        return;
    }

    uint8_t sequence = mt7921e_scan_seq;
    if(drained_sequence == sequence) {
        mt7921e_scan_state = MT7921E_SCAN_COMPLETE;
        spin_unlock_irqrestore(&mt7921e_scan_lock, flags);
        mt7921e_state_changed(NETCTL_EV_WIFI_SCAN);
        return;
    }
    if(now >= mt7921e_scan_deadline) {
        mt7921e_scan_state = MT7921E_SCAN_FAILED;
        spin_unlock_irqrestore(&mt7921e_scan_lock, flags);
        mt7921e_state_changed(NETCTL_EV_WIFI_SCAN);
        printk(KERN_WARNING "mt7921e: scan seq=%u timed out before RX completion\n", sequence);
        return;
    }
    spin_unlock_irqrestore(&mt7921e_scan_lock, flags);
}

/* Both the MCU event rings and the data ring can deliver management MPDUs. */
void mt7921e_mgmt_receive(const uint8_t *frame, size_t length, int8_t rssi, uint8_t channel,
                          const mt7921e_dma_rx_security_t *security) {
    if(length < 24U || (frame[0] & 0x0cU) != 0U)
        return;
    uint8_t subtype = frame[0] >> 4;
    mt7921e_sta_management(frame, length, security);
    if(subtype != 8U && subtype != 5U)
        return;
    uint64_t flags = spin_lock_irqsave(&mt7921e_scan_lock);
    if(mt7921e_scan_state == MT7921E_SCAN_ACTIVE)
        mt7921e_scan_rx_frame(frame, length, rssi, channel);
    spin_unlock_irqrestore(&mt7921e_scan_lock, flags);
}

static uint8_t mt7921e_rx_frame[MT7921E_DMA_RX_DATA_BUFFER_SIZE];

/* ------------------------------------------------------------------------- */
/* Ethernet netdev glue.                                                     */
/* ------------------------------------------------------------------------- */

static int mt7921e_netdev_xmit(netdev_t *dev, netbuf_t *nb) {
    if(nb == NULL)
        return -1;
    if(!netdev_running(dev)) {
        netbuf_free(nb);
        return -1;
    }
    return mt7921e_sta_xmit(nb);
}

static int mt7921e_netdev_poll(netdev_t *dev, int budget) {
    /* While a program connects or disconnects, the frames wait in the ring. */
    if(!mt7921e_ready || budget <= 0 || !mutex_trylock(&mt7921e_control))
        return 0;
    netdev_carrier(dev, mt7921e_sta_port_open());
    (void)mt7921e_dma_data_tx_reclaim();

    uint8_t done = 0;
    int scanning = mt7921e_scan_status() == MT7921E_SCAN_ACTIVE;
    if(scanning && mt7921e_mcu_poll_events(32))
        done = mt7921e_mcu_scan_done_sequence();

    int consumed = 0;
    while(consumed < budget) {
        size_t length = 0U;
        int8_t rssi_dbm = -127;
        uint8_t channel = 0U;
        mt7921e_dma_rx_security_t security;
        int status = mt7921e_dma_rx_data_poll_batch(mt7921e_rx_frame, sizeof(mt7921e_rx_frame), &length,
                                                    &rssi_dbm, &channel, &security);
        if(status == 0) {
            if(scanning)
                mt7921e_scan_progress(done, clock_ns());
            break;
        }
        consumed++;
        if(status < 0)
            continue;
        if(mt7921e_rx_frame[0] & 0x0cU)
            mt7921e_sta_receive(mt7921e_rx_frame, length, &security);
        else
            mt7921e_mgmt_receive(mt7921e_rx_frame, length, rssi_dbm, channel, &security);
    }
    mt7921e_dma_rx_data_flush();
    mutex_unlock(&mt7921e_control);
    return consumed;
}

static const netdev_ops_t mt7921e_netdev_ops = {
    .xmit=mt7921e_netdev_xmit,
    .poll=mt7921e_netdev_poll,
};

static void mt7921e_event_timer(uint64_t now_ns) {
    if(!mt7921e_ready || !mutex_trylock(&mt7921e_control))
        return;
    mt7921e_sta_worker(now_ns);
    (void)mt7921e_dma_data_tx_reclaim();
    (void)mt7921e_mcu_poll_events(8);
    mt7921e_scan_progress(0, now_ns);
    mutex_unlock(&mt7921e_control);
}

/*
 * Wireless operations (net/wireless.h) for the shared MyOS Wi-Fi ABI. The
 * arguments are kernel copies: the socket ioctls and the netctl channel copy
 * the user structures first; no pointer is retained by the scan engine.
 */
static int mt7921e_scan_start_request(const wifi_scan_request_t *request) {
    if(request->passive > 1U ||
       request->ssid_count > WIFI_SCAN_MAX_SSIDS ||
       request->channel_count > WIFI_SCAN_MAX_CHANNELS ||
       request->reserved != 0)
        return -EINVAL;

    mt7921e_scan_request_t scan;
    memset(&scan, 0, sizeof(scan));
    scan.passive = request->passive;
    scan.ssid_count = request->ssid_count;
    scan.channel_count = request->channel_count;
    for(uint8_t i = 0; i < scan.ssid_count; i++) {
        if(request->ssids[i].length > WIFI_SCAN_MAX_SSID_LEN)
            return -EINVAL;
        scan.ssids[i].length = request->ssids[i].length;
        memcpy(scan.ssids[i].data, request->ssids[i].data,
               scan.ssids[i].length);
    }
    for(uint8_t i = 0; i < scan.channel_count; i++) {
        scan.channels[i].band = request->channels[i].band;
        scan.channels[i].channel = request->channels[i].channel;
    }
    mutex_lock(&mt7921e_control);
    int result = mt7921e_scan_start(&scan);
    mutex_unlock(&mt7921e_control);
    return result;
}

static int mt7921e_wl_scan_start(netdev_t *dev, const wifi_scan_request_t *request) {
    (void) dev;
    if(!mt7921e_ready)
        return -ENODEV;
    return mt7921e_scan_start_request(request);
}

static int mt7921e_wl_scan_status(netdev_t *dev, wifi_scan_status_t *status) {
    (void) dev;
    if(!mt7921e_ready)
        return -ENODEV;
    uint64_t flags = spin_lock_irqsave(&mt7921e_scan_lock);
    status->state = (uint32_t)mt7921e_scan_state;
    status->sequence = mt7921e_scan_seq;
    status->result_count = mt7921e_scan_result_count();
    spin_unlock_irqrestore(&mt7921e_scan_lock, flags);
    return 0;
}

static int mt7921e_wl_scan_result(netdev_t *dev, uint32_t index, wifi_scan_result_t *output) {
    (void) dev;
    if(!mt7921e_ready)
        return -ENODEV;
    memset(output, 0, sizeof(*output));
    output->index = index;
    output->result_count = mt7921e_scan_result_count();
    mt7921e_scan_result_t result;
    if(mt7921e_scan_result_get(index, &result) < 0)
        return -ENOENT;
    output->valid = result.valid;
    memcpy(output->bssid, result.bssid, sizeof(output->bssid));
    output->ssid_length = result.ssid_length;
    memcpy(output->ssid, result.ssid, result.ssid_length);
    output->band = result.band;
    output->channel = result.channel;
    output->rssi_dbm = result.rssi_dbm;
    output->security = result.security;
    /* What the access point has, not what this card takes of it. */
    output->generation = mt7921e_phy_generation(&result.phy);
    const mt7921e_phy_limits_t all = {
        .generation = 6U, .ht = 1U, .vht = 1U, .he = 1U, .max_width = MT7921E_WIDTH_80, .streams = 2U
    };
    output->width_mhz = (uint8_t) (20U << mt7921e_phy_layout(&result.phy, &all, mt7921e_country,
                                                            result.band, result.channel).width);
    return 0;
}

static int mt7921e_wl_connect(netdev_t *dev, const wifi_connect_request_t *request) {
    (void) dev;
    return mt7921e_ready ? mt7921e_sta_connect(request) : -ENODEV;
}

static int mt7921e_wl_connect_status(netdev_t *dev, wifi_connect_status_t *status) {
    (void) dev;
    if(!mt7921e_ready)
        return -ENODEV;
    mt7921e_sta_status(status);
    return 0;
}

static int mt7921e_wl_disconnect(netdev_t *dev) {
    (void) dev;
    return mt7921e_ready ? mt7921e_sta_disconnect() : -ENODEV;
}

static const wireless_ops_t mt7921e_wireless_ops = {
    .scan_start = mt7921e_wl_scan_start,
    .scan_status = mt7921e_wl_scan_status,
    .scan_result = mt7921e_wl_scan_result,
    .connect = mt7921e_wl_connect,
    .connect_status = mt7921e_wl_connect_status,
    .disconnect = mt7921e_wl_disconnect,
};

void mt7921e_init(void) {
    pci_register_driver(&mt7921e_driver);
    net_timer_register(mt7921e_event_timer);
}
