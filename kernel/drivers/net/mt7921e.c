/*
 * MediaTek MT7921E (PCIe) bring-up.
 *
 * Stage 8: PCIe/WFDMA bring-up, Connac2 firmware, unified MCU commands,
 * and the first hardware scan request.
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
#include <drivers/net/mt7921e_tx.h>
#include <drivers/net/mt7921e_wpa2.h>
#include <drivers/net/mt7921e_assoc.h>
#include <drivers/net/mt7921e_link.h>
#include <drivers/net/mt7921e_crypto.h>
#include <drivers/net/mt7921e_ccmp.h>
#include <drivers/net/mt7921e_net.h>
#include <arch/x86_64/clock.h>
#include <drivers/net/mt7921e_mcu.h>
#include <drivers/net/mt7921e_mcu_sta.h>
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

    /*
     * Publish readiness only after both public interfaces are registered.
     * The periodic worker and netdev poll are gated by this flag; setting it
     * earlier could let them touch partially initialized driver state.
     */
    mt7921e_ready = 1;
    mt7921e_state_changed(NETCTL_EV_WIFI_SCAN | NETCTL_EV_WIFI_CONNECT);
    printk(KERN_INFO "mt7921e: %s ready (regulatory domain %c%c, 5 GHz=%u)\n",
           mt7921e_netdev.name, mt7921e_country[0], mt7921e_country[1],
           !!mt7921e_capabilities.band_5ghz);
}

/*
 * Submit a management MPDU or station-to-AP EAPOL frame through TXQ0.
 * The caller must provide the WLAN and OMAC indices established by firmware.
 * This does not imply association or key installation.
 */
int mt7921e_tx_submit_80211(const void *mpdu, size_t mpdu_length,
                            uint16_t wlan_index, uint8_t own_mac_index,
                            uint16_t fixed_rate, int no_ack) {
    if(!mt7921e_ready || mpdu == NULL)
        return -1;
    uint8_t txd[MT7921E_TXD_SIZE];
    if(mt7921e_txwi_build_80211(txd, mpdu, mpdu_length,
                                wlan_index, own_mac_index,
                                fixed_rate, no_ack) < 0)
        return -1;
    return mt7921e_dma_data_tx_submit(txd, sizeof(txd),
                                      mpdu, mpdu_length);
}


/*
 * Station-side first handshake response. The SNonce comes from the kernel
 * CRNG and only once it is seeded (random_ready): no fallback.
 */
int mt7921e_wpa2_send_message2(
    const mt7921e_eapol_key_t *key,
    const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    uint16_t wlan_index, uint8_t own_mac_index, uint16_t sequence_number,
    int have_previous_replay, uint64_t previous_replay_counter,
    uint64_t *accepted_replay_counter,
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE],
    uint8_t snonce_io[32], int reuse_snonce) {
    uint8_t snonce[32];
    uint8_t mpdu[MT7921E_WPA2_M2_MPDU_MAX];
    uint64_t replay = 0U;
    int result = -1;

    memset(snonce, 0, sizeof(snonce));
    memset(mpdu, 0, sizeof(mpdu));
    if(accepted_replay_counter != NULL)
        *accepted_replay_counter = 0U;
    if(ptk != NULL)
        mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);

    if(!mt7921e_ready || key == NULL || pmk == NULL ||
       authenticator == NULL || supplicant == NULL ||
       accepted_replay_counter == NULL || ptk == NULL ||
       snonce_io == NULL || sequence_number > 0x0fffU)
        goto out;

    if(reuse_snonce)
        memcpy(snonce, snonce_io, sizeof(snonce));
    else if(!random_ready())
        goto out;
    else
        get_random_bytes(snonce, sizeof(snonce));

    int length = mt7921e_wpa2_process_message1(
        key, pmk, authenticator, supplicant, snonce,
        have_previous_replay, previous_replay_counter, sequence_number,
        mpdu, sizeof(mpdu), &replay, ptk);
    if(length < 0)
        goto out;

    if(mt7921e_tx_submit_80211(mpdu, (size_t)length,
                               wlan_index, own_mac_index, 0U, 0) < 0)
        goto out;

    *accepted_replay_counter = replay;
    memcpy(snonce_io, snonce, sizeof(snonce));
    result = 0;

out:
    if(result < 0) {
        if(accepted_replay_counter != NULL)
            *accepted_replay_counter = 0U;
        if(ptk != NULL)
            mt7921e_crypto_wipe(ptk, MT7921E_WPA2_PTK_SIZE);
    }
    mt7921e_crypto_wipe(snonce, sizeof(snonce));
    mt7921e_crypto_wipe(mpdu, sizeof(mpdu));
    return result;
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
    int result;
    for(unsigned attempt = 0;; attempt++) {
        result = mt7921e_mcu_send_no_response(0x03U, 0U, MT7921E_MCU_F_SET,
                                              &wire, sizeof(wire), 3000U);
        /* The network thread may briefly own the MCU rings while polling. */
        if(result != -EBUSY || attempt == 9U || sleep_ms(1U) < 0)
            break;
    }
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

static void mt7921e_assoc_rx_enqueue(const void *frame, size_t length);
static void mt7921e_join_heard(const uint8_t *frame, int beacon);

/* Both the MCU event rings and the data ring can deliver management MPDUs. */
void mt7921e_mgmt_receive(const uint8_t *frame, size_t length, int8_t rssi, uint8_t channel) {
    if(length < 24U || (frame[0] & 0x0cU) != 0U)
        return;
    uint8_t subtype = frame[0] >> 4;
    mt7921e_join_heard(frame, subtype == 8U || subtype == 5U);
    if(subtype != 8U && subtype != 5U) {
        mt7921e_assoc_rx_enqueue(frame, length);
        return;
    }
    uint64_t flags = spin_lock_irqsave(&mt7921e_scan_lock);
    if(mt7921e_scan_state == MT7921E_SCAN_ACTIVE)
        mt7921e_scan_rx_frame(frame, length, rssi, channel);
    spin_unlock_irqrestore(&mt7921e_scan_lock, flags);
}

typedef struct {
    mt7921e_wpa2_station_state_t state;
    uint32_t generation;
    uint8_t pmk[MT7921E_WPA2_PMK_SIZE];
    uint8_t bssid[6];
    uint8_t station[6];
    mt7921e_resource_handle_t resources;
    uint16_t association_id;
    uint8_t qos;
    uint8_t gtk_id;
    mt7921e_ccmp_pn_state_t pairwise_rx_pn;
    mt7921e_ccmp_pn_state_t group_rx_pn;
    uint16_t tx_sequence;
    uint64_t replay_counter;
    uint8_t have_replay_counter;
    uint8_t anonce[32];
    uint8_t snonce[32];
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE];
} mt7921e_wpa2_station_t;

static mt7921e_wpa2_station_t mt7921e_wpa2_station;
static spinlock_t mt7921e_wpa2_station_lock =
    SPINLOCK_INIT("mt7921e WPA2 station");

static int mt7921e_wpa2_valid_unicast(const uint8_t address[6]) {
    if(address == NULL || (address[0] & 1U) != 0U)
        return 0;
    uint8_t bits = 0U;
    for(unsigned i = 0; i < 6U; i++)
        bits |= address[i];
    return bits != 0U;
}

int mt7921e_wpa2_station_configure(
    const uint8_t pmk[MT7921E_WPA2_PMK_SIZE],
    const uint8_t authenticator[6], const uint8_t supplicant[6],
    const mt7921e_resource_handle_t *resources,
    uint16_t association_id, uint8_t qos) {
    if(!mt7921e_ready || pmk == NULL || resources == NULL ||
       !mt7921e_resources_valid(resources) ||
       !mt7921e_wpa2_valid_unicast(authenticator) ||
       !mt7921e_wpa2_valid_unicast(supplicant) ||
       memcmp(authenticator, supplicant, 6U) == 0 ||
       association_id == 0U || association_id > 2007U || qos > 1U)
        return -1;

    uint64_t flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    mt7921e_crypto_wipe(mt7921e_wpa2_station.pmk,
                        sizeof(mt7921e_wpa2_station.pmk));
    mt7921e_crypto_wipe(mt7921e_wpa2_station.ptk,
                        sizeof(mt7921e_wpa2_station.ptk));
    mt7921e_crypto_wipe(mt7921e_wpa2_station.anonce,
                        sizeof(mt7921e_wpa2_station.anonce));
    mt7921e_crypto_wipe(mt7921e_wpa2_station.snonce,
                        sizeof(mt7921e_wpa2_station.snonce));
    memcpy(mt7921e_wpa2_station.pmk, pmk, MT7921E_WPA2_PMK_SIZE);
    memcpy(mt7921e_wpa2_station.bssid, authenticator, 6U);
    memcpy(mt7921e_wpa2_station.station, supplicant, 6U);
    memcpy(&mt7921e_wpa2_station.resources, resources,
           sizeof(mt7921e_wpa2_station.resources));
    mt7921e_wpa2_station.association_id = association_id;
    mt7921e_wpa2_station.qos = qos;
    mt7921e_wpa2_station.gtk_id = 0U;
    mt7921e_ccmp_pn_init(&mt7921e_wpa2_station.pairwise_rx_pn);
    mt7921e_ccmp_pn_init(&mt7921e_wpa2_station.group_rx_pn);
    mt7921e_wpa2_station.tx_sequence = 0U;
    mt7921e_wpa2_station.replay_counter = 0U;
    mt7921e_wpa2_station.have_replay_counter = 0U;
    mt7921e_wpa2_station.generation++;
    mt7921e_wpa2_station.state = MT7921E_WPA2_STATION_WAIT_M1;
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);
    mt7921e_wpa2_rx_queue_clear();
    return 0;
}

void mt7921e_wpa2_station_reset(void) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    mt7921e_wpa2_station.generation++;
    mt7921e_wpa2_station.state = MT7921E_WPA2_STATION_DISABLED;
    mt7921e_crypto_wipe(mt7921e_wpa2_station.pmk,
                        sizeof(mt7921e_wpa2_station.pmk));
    mt7921e_crypto_wipe(mt7921e_wpa2_station.ptk,
                        sizeof(mt7921e_wpa2_station.ptk));
    mt7921e_crypto_wipe(mt7921e_wpa2_station.anonce,
                        sizeof(mt7921e_wpa2_station.anonce));
    mt7921e_crypto_wipe(mt7921e_wpa2_station.snonce,
                        sizeof(mt7921e_wpa2_station.snonce));
    memset(mt7921e_wpa2_station.bssid, 0, sizeof(mt7921e_wpa2_station.bssid));
    memset(mt7921e_wpa2_station.station, 0, sizeof(mt7921e_wpa2_station.station));
    memset(&mt7921e_wpa2_station.resources, 0,
           sizeof(mt7921e_wpa2_station.resources));
    mt7921e_wpa2_station.association_id = 0U;
    mt7921e_wpa2_station.qos = 0U;
    mt7921e_wpa2_station.gtk_id = 0U;
    mt7921e_crypto_wipe(&mt7921e_wpa2_station.pairwise_rx_pn,
                        sizeof(mt7921e_wpa2_station.pairwise_rx_pn));
    mt7921e_crypto_wipe(&mt7921e_wpa2_station.group_rx_pn,
                        sizeof(mt7921e_wpa2_station.group_rx_pn));
    mt7921e_wpa2_station.tx_sequence = 0U;
    mt7921e_wpa2_station.replay_counter = 0U;
    mt7921e_wpa2_station.have_replay_counter = 0U;
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);
    mt7921e_wpa2_rx_queue_clear();
}

mt7921e_wpa2_station_state_t mt7921e_wpa2_station_state(void) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    mt7921e_wpa2_station_state_t state = mt7921e_wpa2_station.state;
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);
    return state;
}

/*
 * Submit one already-built station-to-AP data MPDU through hardware CCMP.
 * The caller sets the Protected bit but leaves the body plaintext: Connac2
 * encrypts it with the AP pairwise key installed in its WTBL entry.
 */
int mt7921e_tx_submit_protected_data(const void *mpdu, size_t mpdu_length) {
    if(!mt7921e_ready || mpdu == NULL || mpdu_length < 25U)
        return -1;

    const uint8_t *frame=(const uint8_t*)mpdu;
    uint16_t fc=(uint16_t)frame[0]|((uint16_t)frame[1]<<8);
    if(((fc>>2)&3U)!=2U || (fc&0x4000U)==0U ||
       (fc&0x0300U)!=0x0100U)
        return -1;

    mt7921e_resource_handle_t resources;
    uint8_t bssid[6], station[6], omac_index;
    uint64_t flags=spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    if(mt7921e_wpa2_station.state!=MT7921E_WPA2_STATION_SECURED) {
        spin_unlock_irqrestore(&mt7921e_wpa2_station_lock,flags);
        return -1;
    }
    memcpy(&resources,&mt7921e_wpa2_station.resources,sizeof(resources));
    memcpy(bssid,mt7921e_wpa2_station.bssid,sizeof(bssid));
    memcpy(station,mt7921e_wpa2_station.station,sizeof(station));
    omac_index=resources.omac_index;
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock,flags);

    if(!mt7921e_resources_valid(&resources) ||
       memcmp(frame+4U,bssid,sizeof(bssid))!=0 ||
       memcmp(frame+10U,station,sizeof(station))!=0) {
        mt7921e_crypto_wipe(&resources,sizeof(resources));
        mt7921e_crypto_wipe(bssid,sizeof(bssid));
        mt7921e_crypto_wipe(station,sizeof(station));
        return -1;
    }

    /* A1 is the AP receiver even when Address 3 is multicast. */
    uint16_t wlan_index = resources.station_wlan_index;
    uint8_t txd[MT7921E_TXD_SIZE];
    int result=mt7921e_txwi_build_protected_80211(
        txd,mpdu,mpdu_length,wlan_index,omac_index);
    if(result==0)
        result=mt7921e_dma_data_tx_submit(txd,sizeof(txd),mpdu,mpdu_length);
    mt7921e_crypto_wipe(txd,sizeof(txd));
    mt7921e_crypto_wipe(&resources,sizeof(resources));
    mt7921e_crypto_wipe(bssid,sizeof(bssid));
    mt7921e_crypto_wipe(station,sizeof(station));
    return result;
}


/*
 * Complete M3 only after validating its MIC, replay counter and ANonce.
 * Pairwise TK is installed in the AP peer WTBL; GTK goes to the interface
 * WTBL, which is the station-mode BMC entry. M4 is sent only after both MCU
 * key updates have been acknowledged.
 */
static void mt7921e_wpa2_station_process_m3(const uint8_t *frame,
                                            size_t frame_length) {
    uint8_t bssid[6], station[6], anonce[32];
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE], gtk[16], gtk_id = 0U;
    uint64_t previous_replay;
    uint32_t generation;
    uint16_t peer_wlan, interface_wlan, sequence;
    uint8_t bss_index, omac_index;
    mt7921e_resource_handle_t resources;

    memset(ptk, 0, sizeof(ptk));
    memset(gtk, 0, sizeof(gtk));
    memset(anonce, 0, sizeof(anonce));
    memset(&resources, 0, sizeof(resources));

    uint64_t flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    if(mt7921e_wpa2_station.state != MT7921E_WPA2_STATION_WAIT_M3) {
        spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);
        goto out;
    }
    memcpy(bssid, mt7921e_wpa2_station.bssid, sizeof(bssid));
    memcpy(station, mt7921e_wpa2_station.station, sizeof(station));
    memcpy(anonce, mt7921e_wpa2_station.anonce, sizeof(anonce));
    memcpy(ptk, mt7921e_wpa2_station.ptk, sizeof(ptk));
    memcpy(&resources, &mt7921e_wpa2_station.resources, sizeof(resources));
    previous_replay = mt7921e_wpa2_station.replay_counter;
    generation = mt7921e_wpa2_station.generation;
    sequence = mt7921e_wpa2_station.tx_sequence;
    mt7921e_wpa2_station.tx_sequence =
        (uint16_t)((sequence + 1U) & 0x0fffU);
    peer_wlan = resources.station_wlan_index;
    interface_wlan = resources.interface_wlan_index;
    bss_index = resources.bss_index;
    omac_index = resources.omac_index;
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);

    if(!mt7921e_resources_valid(&resources))
        goto out;

    if(frame_length < 24U || (frame[1] & 0x03U) != 0x02U ||
       (frame[1] & 0x40U) != 0U ||
       memcmp(frame + 4U, station, 6U) != 0 ||
       memcmp(frame + 10U, bssid, 6U) != 0 ||
       memcmp(frame + 16U, bssid, 6U) != 0)
        goto out;

    mt7921e_eapol_key_t key;
    if(mt7921e_wpa2_parse_rx_key(frame, frame_length, &key) != 1)
        goto out;
    if(mt7921e_wpa2_validate_message3(&key, ptk, anonce,
                                      previous_replay) < 0) {
        printk(KERN_WARNING "mt7921e: WPA2 message 3 rejected (key info 0x%04x, "
               "key data %u bytes): bad flags, ANonce, replay or MIC\n",
               (unsigned)key.key_info, (unsigned)key.key_data_length);
        goto out;
    }
    if(mt7921e_wpa2_extract_message3_gtk(&key, ptk + 16U,
                                         gtk, &gtk_id) < 0) {
        printk(KERN_WARNING "mt7921e: WPA2 message 3: no usable CCMP GTK in key data\n");
        goto out;
    }

    if(!mt7921e_resources_valid(&resources) ||
       mt7921e_mcu_install_ccmp_key(bss_index, peer_wlan, omac_index,
                                     0U, ptk + 32U, 500U) < 0) {
        printk(KERN_WARNING "mt7921e: WPA2 pairwise key install failed\n");
        goto out;
    }
    if(!mt7921e_resources_valid(&resources) ||
       mt7921e_mcu_install_ccmp_key(bss_index, interface_wlan,
                                     MT7921E_MCU_MUAR_BMC,
                                     gtk_id, gtk, 500U) < 0) {
        printk(KERN_WARNING "mt7921e: WPA2 group key install failed\n");
        goto out;
    }

    uint8_t m4[MT7921E_WPA2_M4_MPDU_MAX];
    int m4_length = mt7921e_wpa2_build_message4(
        ptk, bssid, station, key.replay_counter,
        sequence, m4, sizeof(m4));
    if(m4_length < 0 ||
       !mt7921e_resources_valid(&resources) ||
       mt7921e_tx_submit_80211(m4, (size_t)m4_length,
                               peer_wlan, omac_index, 0U, 0) < 0) {
        mt7921e_crypto_wipe(m4, sizeof(m4));
        goto out;
    }
    mt7921e_crypto_wipe(m4, sizeof(m4));

    flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    if(mt7921e_wpa2_station.generation == generation &&
       mt7921e_wpa2_station.state == MT7921E_WPA2_STATION_WAIT_M3) {
        mt7921e_wpa2_station.replay_counter = key.replay_counter;
        mt7921e_wpa2_station.gtk_id = gtk_id;
        mt7921e_wpa2_station.state =
            MT7921E_WPA2_STATION_WAIT_PORT_SECURE;
    }
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);

out:
    mt7921e_crypto_wipe(ptk, sizeof(ptk));
    mt7921e_crypto_wipe(gtk, sizeof(gtk));
    mt7921e_crypto_wipe(anonce, sizeof(anonce));
    mt7921e_crypto_wipe(&resources, sizeof(resources));
}

/* Retry the controlled-port transition if firmware did not acknowledge it. */
static void mt7921e_wpa2_station_secure_port(void) {
    mt7921e_mcu_station_config_t station;
    mt7921e_resource_handle_t resources;
    uint32_t generation;
    memset(&station, 0, sizeof(station));
    memset(&resources, 0, sizeof(resources));

    uint64_t flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    if(mt7921e_wpa2_station.state != MT7921E_WPA2_STATION_WAIT_PORT_SECURE) {
        spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);
        return;
    }
    memcpy(&resources, &mt7921e_wpa2_station.resources, sizeof(resources));
    station.bss_index = resources.bss_index;
    station.omac_index = resources.omac_index;
    station.wlan_index = resources.station_wlan_index;
    station.association_id = mt7921e_wpa2_station.association_id;
    station.qos = mt7921e_wpa2_station.qos;
    memcpy(station.peer_address, mt7921e_wpa2_station.bssid, 6U);
    station.connection_state = MT7921E_MCU_CONN_STATE_PORT_SECURE;
    station.newly_created = 0U;
    generation = mt7921e_wpa2_station.generation;
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);

    if(!mt7921e_resources_valid(&resources) ||
       mt7921e_mcu_update_station(&station, 500U) < 0)
        goto out;

    flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    if(mt7921e_wpa2_station.generation == generation &&
       mt7921e_wpa2_station.state == MT7921E_WPA2_STATION_WAIT_PORT_SECURE) {
        mt7921e_wpa2_station.state = MT7921E_WPA2_STATION_SECURED;
        mt7921e_crypto_wipe(mt7921e_wpa2_station.pmk,
                            sizeof(mt7921e_wpa2_station.pmk));
        mt7921e_crypto_wipe(mt7921e_wpa2_station.ptk,
                            sizeof(mt7921e_wpa2_station.ptk));
        mt7921e_crypto_wipe(mt7921e_wpa2_station.anonce,
                            sizeof(mt7921e_wpa2_station.anonce));
        mt7921e_crypto_wipe(mt7921e_wpa2_station.snonce,
                            sizeof(mt7921e_wpa2_station.snonce));
    }
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);

out:
    mt7921e_crypto_wipe(&station, sizeof(station));
    mt7921e_crypto_wipe(&resources, sizeof(resources));
}

/*
 * Poll the station-side four-way handshake. MCU operations are deliberately
 * outside the station lock; state/generation checks guard every transition.
 */
/*
 * Answer M1 with M2. Also runs in WAIT_M3: an AP that did not get our M2
 * retransmits M1 with a higher replay counter, and dropping it would only
 * let the handshake time out. The same ANonce reuses the same SNonce (as
 * wpa_supplicant does), so an M3 built from an earlier M2 still verifies.
 */
static void mt7921e_wpa2_station_handle_m1(const uint8_t *frame,
                                           size_t frame_length,
                                           const mt7921e_eapol_key_t *key) {
    uint8_t pmk[MT7921E_WPA2_PMK_SIZE];
    uint8_t bssid[6], station[6], snonce[32];
    uint16_t wlan_index, sequence;
    uint8_t own_mac_index;
    uint64_t previous_replay;
    uint32_t generation;
    int have_previous, reuse_snonce;
    uint8_t ptk[MT7921E_WPA2_PTK_SIZE];
    uint64_t accepted_replay = 0U;
    mt7921e_resource_handle_t resources;

    memset(pmk, 0, sizeof(pmk));
    memset(ptk, 0, sizeof(ptk));
    memset(snonce, 0, sizeof(snonce));
    memset(&resources, 0, sizeof(resources));

    uint64_t flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    mt7921e_wpa2_station_state_t state = mt7921e_wpa2_station.state;
    if(state != MT7921E_WPA2_STATION_WAIT_M1 &&
       state != MT7921E_WPA2_STATION_WAIT_M3) {
        spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);
        goto m1_done;
    }
    memcpy(pmk, mt7921e_wpa2_station.pmk, sizeof(pmk));
    memcpy(bssid, mt7921e_wpa2_station.bssid, sizeof(bssid));
    memcpy(station, mt7921e_wpa2_station.station, sizeof(station));
    memcpy(&resources, &mt7921e_wpa2_station.resources, sizeof(resources));
    reuse_snonce = state == MT7921E_WPA2_STATION_WAIT_M3 &&
                   memcmp(mt7921e_wpa2_station.anonce, key->nonce, 32U) == 0;
    if(reuse_snonce)
        memcpy(snonce, mt7921e_wpa2_station.snonce, sizeof(snonce));
    wlan_index = resources.station_wlan_index;
    own_mac_index = resources.omac_index;
    sequence = mt7921e_wpa2_station.tx_sequence;
    mt7921e_wpa2_station.tx_sequence =
        (uint16_t)((sequence + 1U) & 0x0fffU);
    previous_replay = mt7921e_wpa2_station.replay_counter;
    have_previous = mt7921e_wpa2_station.have_replay_counter != 0U;
    generation = mt7921e_wpa2_station.generation;
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);

    if(!mt7921e_resources_valid(&resources) ||
       frame_length < 24U || (frame[1] & 0x03U) != 0x02U ||
       (frame[1] & 0x40U) != 0U ||
       memcmp(frame + 4U, station, 6U) != 0 ||
       memcmp(frame + 10U, bssid, 6U) != 0 ||
       memcmp(frame + 16U, bssid, 6U) != 0)
        goto m1_done;

    if(mt7921e_wpa2_send_message2(
           key, pmk, bssid, station, wlan_index, own_mac_index,
           sequence, have_previous, previous_replay, &accepted_replay, ptk,
           snonce, reuse_snonce) < 0) {
        printk(KERN_WARNING "mt7921e: WPA2 message 1 rejected (key info 0x%04x, "
               "key data %u bytes)\n", (unsigned)key->key_info,
               (unsigned)key->key_data_length);
        goto m1_done;
    }

    flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    if(mt7921e_wpa2_station.generation == generation &&
       mt7921e_wpa2_station.state == state) {
        memcpy(mt7921e_wpa2_station.ptk, ptk, sizeof(ptk));
        memcpy(mt7921e_wpa2_station.anonce, key->nonce,
               sizeof(mt7921e_wpa2_station.anonce));
        memcpy(mt7921e_wpa2_station.snonce, snonce,
               sizeof(mt7921e_wpa2_station.snonce));
        mt7921e_wpa2_station.replay_counter = accepted_replay;
        mt7921e_wpa2_station.have_replay_counter = 1U;
        mt7921e_wpa2_station.state = MT7921E_WPA2_STATION_WAIT_M3;
    }
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);

m1_done:
    mt7921e_crypto_wipe(pmk, sizeof(pmk));
    mt7921e_crypto_wipe(ptk, sizeof(ptk));
    mt7921e_crypto_wipe(snonce, sizeof(snonce));
    mt7921e_crypto_wipe(&resources, sizeof(resources));
}

static void mt7921e_wpa2_station_worker(void) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    mt7921e_wpa2_station_state_t state = mt7921e_wpa2_station.state;
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock, flags);

    if(state == MT7921E_WPA2_STATION_WAIT_PORT_SECURE) {
        mt7921e_wpa2_station_secure_port();
        return;
    }
    if(state != MT7921E_WPA2_STATION_WAIT_M1 &&
       state != MT7921E_WPA2_STATION_WAIT_M3)
        return;

    static uint8_t frame[MT7921E_WPA2_RX_FRAME_MAX]; /* net thread only */
    size_t frame_length = 0U;
    if(mt7921e_wpa2_rx_dequeue(frame, sizeof(frame), &frame_length) != 1)
        return;

    mt7921e_eapol_key_t key;
    if(mt7921e_wpa2_parse_rx_key(frame, frame_length, &key) == 1) {
        /* Dispatch by the MIC bit: M1 has none, M3 always carries one. */
        if((key.key_info & MT7921E_EAPOL_KEY_INFO_MIC) == 0U)
            mt7921e_wpa2_station_handle_m1(frame, frame_length, &key);
        else if(state == MT7921E_WPA2_STATION_WAIT_M3)
            mt7921e_wpa2_station_process_m3(frame, frame_length);
    }
    mt7921e_crypto_wipe(frame, frame_length);
}

#define MT7921E_ASSOC_RX_QUEUE_COUNT 8U
#define MT7921E_ASSOC_RX_FRAME_MAX 512U

typedef struct {
    uint16_t length;
    uint8_t frame[MT7921E_ASSOC_RX_FRAME_MAX];
} mt7921e_assoc_rx_entry_t;

static spinlock_t mt7921e_assoc_rx_lock =
    SPINLOCK_INIT("mt7921e association RX");
static mt7921e_assoc_rx_entry_t mt7921e_assoc_rx_queue[
    MT7921E_ASSOC_RX_QUEUE_COUNT];
static uint8_t mt7921e_assoc_rx_head;
static uint8_t mt7921e_assoc_rx_count;
static uint32_t mt7921e_assoc_rx_drop_count;

/*
 * Retain only the management frames the station join path needs: the
 * authentication and association responses, and deauthentication /
 * disassociation (26 bytes: header + reason code).
 */
static void mt7921e_assoc_rx_enqueue(const void *frame, size_t length) {
    if(frame == NULL || length < 26U || length > MT7921E_ASSOC_RX_FRAME_MAX)
        return;
    const uint8_t *p = (const uint8_t *)frame;
    uint16_t fc = (uint16_t)p[0] | ((uint16_t)p[1] << 8);
    uint16_t subtype = fc & 0x00fcU;
    if((fc & 0x000cU) != 0U ||
       (subtype != 0x00b0U && subtype != 0x0010U &&
        subtype != 0x00c0U && subtype != 0x00a0U))
        return;

    uint64_t flags = spin_lock_irqsave(&mt7921e_assoc_rx_lock);
    if(mt7921e_assoc_rx_count == MT7921E_ASSOC_RX_QUEUE_COUNT) {
        mt7921e_assoc_rx_drop_count++;
        spin_unlock_irqrestore(&mt7921e_assoc_rx_lock, flags);
        return;
    }
    uint8_t index = (uint8_t)((mt7921e_assoc_rx_head +
                               mt7921e_assoc_rx_count) %
                              MT7921E_ASSOC_RX_QUEUE_COUNT);
    memcpy(mt7921e_assoc_rx_queue[index].frame, frame, length);
    mt7921e_assoc_rx_queue[index].length = (uint16_t)length;
    mt7921e_assoc_rx_count++;
    spin_unlock_irqrestore(&mt7921e_assoc_rx_lock, flags);
}

int mt7921e_assoc_rx_dequeue(void *frame, size_t capacity,
                             size_t *frame_length) {
    if(frame == NULL || frame_length == NULL)
        return -1;
    *frame_length = 0U;
    uint64_t flags = spin_lock_irqsave(&mt7921e_assoc_rx_lock);
    if(mt7921e_assoc_rx_count == 0U) {
        spin_unlock_irqrestore(&mt7921e_assoc_rx_lock, flags);
        return 0;
    }
    mt7921e_assoc_rx_entry_t *entry =
        &mt7921e_assoc_rx_queue[mt7921e_assoc_rx_head];
    if(entry->length > capacity) {
        *frame_length = entry->length;
        spin_unlock_irqrestore(&mt7921e_assoc_rx_lock, flags);
        return -2;
    }
    memcpy(frame, entry->frame, entry->length);
    *frame_length = entry->length;
    memset(entry, 0, sizeof(*entry));
    mt7921e_assoc_rx_head =
        (uint8_t)((mt7921e_assoc_rx_head + 1U) %
                  MT7921E_ASSOC_RX_QUEUE_COUNT);
    mt7921e_assoc_rx_count--;
    spin_unlock_irqrestore(&mt7921e_assoc_rx_lock, flags);
    return 1;
}

uint32_t mt7921e_assoc_rx_dropped(void) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_assoc_rx_lock);
    uint32_t dropped = mt7921e_assoc_rx_drop_count;
    spin_unlock_irqrestore(&mt7921e_assoc_rx_lock, flags);
    return dropped;
}


/*
 * Minimal asynchronous infrastructure-station join state machine.
 * Open and WPA2-Personal/CCMP BSSes are accepted. A WPA2 password is converted to
 * PMK before any asynchronous work; only PMK is retained in kernel state.
 */
#define MT7921E_JOIN_TIMEOUT_NS 3000000000ULL
#define MT7921E_JOIN_MCU_TIMEOUT_MS 1500U
#define MT7921E_JOIN_FRAME_MAX 512U

typedef struct {
    uint32_t state;
    int32_t error;
    uint16_t failed_stage;
    uint32_t generation;
    uint64_t deadline_ns;
    uint16_t tx_sequence;
    uint8_t station_created;
    uint8_t wpa2_armed;
    uint8_t open_network;
    uint8_t ht_requested;
    uint8_t ht_center;
    mt7921e_scan_result_t bss;
    mt7921e_resource_handle_t resources;
    mt7921e_mcu_bss_config_t bss_config;
    mt7921e_mcu_station_config_t station_config;
    mt7921e_link_t link;        /* while CONNECTED */
    uint8_t pmk[MT7921E_WPA2_PMK_SIZE];
} mt7921e_join_context_t;

static mt7921e_join_context_t mt7921e_join;
static spinlock_t mt7921e_join_lock =
    SPINLOCK_INIT("mt7921e station join");

/* A received frame with a complete header: is it from the joined access point? */
static void mt7921e_join_heard(const uint8_t *frame, int beacon) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    if(mt7921e_join.state == WIFI_CONNECT_CONNECTED &&
       memcmp(frame + 10U, mt7921e_join.bss.bssid, 6U) == 0)
        mt7921e_link_heard(&mt7921e_join.link, clock_ns(), beacon);
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);
}

void mt7921e_beacon_loss(uint8_t bss_index) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    if(mt7921e_join.state == WIFI_CONNECT_CONNECTED &&
       mt7921e_join.resources.bss_index == bss_index)
        mt7921e_link_suspect(&mt7921e_join.link, clock_ns());
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);
}

static void mt7921e_join_cleanup(uint32_t final_state, int error) {
    mt7921e_join_context_t snapshot;
    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    memcpy(&snapshot, &mt7921e_join, sizeof(snapshot));
    mt7921e_join.state = final_state;
    mt7921e_join.error = error;
    mt7921e_join.failed_stage = final_state == WIFI_CONNECT_FAILED ? snapshot.state : 0U;
    mt7921e_join.deadline_ns = 0U;
    mt7921e_crypto_wipe(mt7921e_join.pmk, sizeof(mt7921e_join.pmk));
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);

    if(snapshot.wpa2_armed)
        mt7921e_wpa2_station_reset();
    if(snapshot.station_created) {
        mt7921e_mcu_station_config_t disconnect = snapshot.station_config;
        disconnect.connection_state = MT7921E_MCU_CONN_STATE_DISCONNECT;
        disconnect.association_id = 0U;
        disconnect.newly_created = 0U;
        (void)mt7921e_mcu_update_station(&disconnect,
                                         MT7921E_JOIN_MCU_TIMEOUT_MS);
        mt7921e_crypto_wipe(&disconnect, sizeof(disconnect));
    }
    if(snapshot.resources.generation != 0U) {
        mt7921e_mcu_bss_config_t disconnect_bss = snapshot.bss_config;
        disconnect_bss.connection_state =
            MT7921E_MCU_BSS_STATE_DISCONNECTED;
        (void)mt7921e_mcu_configure_bss(&disconnect_bss,
                                        MT7921E_JOIN_MCU_TIMEOUT_MS);
        (void)mt7921e_resources_release(&snapshot.resources);
        mt7921e_crypto_wipe(&disconnect_bss, sizeof(disconnect_bss));
    }
    mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
    /* After the firmware records are gone: a listener may join again at once. */
    mt7921e_state_changed(NETCTL_EV_WIFI_CONNECT);
}

static void mt7921e_join_fail(int error) {
    mt7921e_join_cleanup(WIFI_CONNECT_FAILED, error ? error : -EIO);
}

static int mt7921e_disconnect(void) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    uint32_t state = mt7921e_join.state;
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);
    if(state == WIFI_CONNECT_IDLE)
        return 0;
    if(state == WIFI_CONNECT_FAILED) {
        flags = spin_lock_irqsave(&mt7921e_join_lock);
        if(mt7921e_join.state == WIFI_CONNECT_FAILED) {
            mt7921e_join.state = WIFI_CONNECT_IDLE;
            mt7921e_join.error = 0;
            mt7921e_join.failed_stage = 0U;
            memset(mt7921e_join.bss.bssid, 0, sizeof(mt7921e_join.bss.bssid));
        }
        spin_unlock_irqrestore(&mt7921e_join_lock, flags);
        mt7921e_state_changed(NETCTL_EV_WIFI_CONNECT);
        return 0;
    }
    mt7921e_join_cleanup(WIFI_CONNECT_IDLE, 0);
    return 0;
}

static uint16_t mt7921e_management_rate(uint8_t band) {
    /* mt76 legacy rates: 1 Mbps CCK on 2.4 GHz, 6 Mbps OFDM on 5 GHz. */
    return band == 2U ? (1U << 6) | 11U : 0U;
}

/* Only enable HT40 for a known non-DFS 5 GHz pair. 2.4 GHz stays HT20
 * until overlapping-BSS coexistence and dynamic width changes are supported. */
static uint8_t mt7921e_ht_center(const mt7921e_scan_result_t *bss,const mt7921e_ht_info_t *ht) {
    if(bss->band!=2U || !mt7921e_capabilities.max_bandwidth || !ht->present ||
       !(ht->capability&MT7921E_HT_CAP_40MHZ) || ht->primary_channel!=bss->channel ||
       !(ht->operation&4U))return bss->channel;
    int secondary=(int)bss->channel;
    if((ht->operation&3U)==1U)secondary+=4;
    else if((ht->operation&3U)==3U)secondary-=4;
    else return bss->channel;
    int lower=secondary<bss->channel?secondary:bss->channel;
    if(lower!=36 && lower!=44 && lower!=149 && lower!=157)return bss->channel;
    if(!mt7921e_reg_can_connect(mt7921e_country,mt7921e_capabilities.band_5ghz,
         (mt7921e_scan_channel_t){2U,(uint8_t)secondary}))return bss->channel;
    return (uint8_t)((secondary+bss->channel)/2);
}

static int mt7921e_connect_start(const wifi_connect_request_t *request) {
    mt7921e_scan_status_t scan_status = mt7921e_scan_status();
    if(scan_status == MT7921E_SCAN_ACTIVE)
        return -EBUSY;
    if(scan_status != MT7921E_SCAN_COMPLETE)
        return -EAGAIN;
    if(request == NULL || request->passphrase_length > MT7921E_WPA2_PASSPHRASE_MAX)
        return -EINVAL;

    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    uint32_t state = mt7921e_join.state;
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);
    if(state == WIFI_CONNECT_AUTHENTICATING ||
       state == WIFI_CONNECT_ASSOCIATING ||
       state == WIFI_CONNECT_WPA2 ||
       state == WIFI_CONNECT_CONNECTED)
        return -EBUSY;

    mt7921e_scan_result_t bss;
    memset(&bss, 0, sizeof(bss));
    if(mt7921e_scan_result_get(request->index, &bss) < 0)
        return -ENOENT;
    if(!bss.valid || bss.ssid_length == 0U ||
       bss.ssid_length > MT7921E_SCAN_MAX_SSID_LEN ||
       bss.supported_rates_length == 0U ||
       bss.supported_rates_length > sizeof(bss.supported_rates) ||
       bss.beacon_interval == 0U ||
       (bss.band != 1U && bss.band != 2U))
        return -EOPNOTSUPP;

    int open_network = bss.security == 0U && !(bss.capability & 0x0010U);
    if(open_network) {
        if(request->passphrase_length != 0U)
            return -EINVAL;
    } else {
        if(!bss.wpa2_psk_ccmp || !(bss.security & MT7921E_SECURITY_WPA2) ||
           (bss.security & (MT7921E_SECURITY_WEP | MT7921E_SECURITY_UNKNOWN)))
            return -EOPNOTSUPP;
        if(request->passphrase_length < MT7921E_WPA2_PASSPHRASE_MIN)
            return -EINVAL;
    }

    if(!mt7921e_reg_can_connect(mt7921e_country, mt7921e_capabilities.band_5ghz,
                                  (mt7921e_scan_channel_t){bss.band, bss.channel}))
        return -EACCES;

    uint8_t pmk[MT7921E_WPA2_PMK_SIZE];
    memset(pmk, 0, sizeof(pmk));
    if(!open_network && mt7921e_wpa2_derive_pmk(request->passphrase,
                               request->passphrase_length,
                               bss.ssid, bss.ssid_length, pmk) < 0) {
        mt7921e_crypto_wipe(pmk, sizeof(pmk));
        return -EINVAL;
    }

    mt7921e_resource_handle_t resources;
    memset(&resources, 0, sizeof(resources));
    if(mt7921e_resources_allocate(&resources) < 0) {
        mt7921e_crypto_wipe(pmk, sizeof(pmk));
        return -EBUSY;
    }

    /* Discard stale management responses before arming this join attempt. */
    uint8_t stale[MT7921E_JOIN_FRAME_MAX];
    size_t stale_length = 0U;
    while(mt7921e_assoc_rx_dequeue(stale, sizeof(stale),
                                   &stale_length) == 1) {}
    mt7921e_crypto_wipe(stale, sizeof(stale));

    if(mt7921e_mcu_set_channel(bss.band, bss.channel,
                               mt7921e_capabilities.spatial_streams,
                               MT7921E_JOIN_MCU_TIMEOUT_MS) < 0) {
        (void)mt7921e_resources_release(&resources);
        mt7921e_crypto_wipe(pmk, sizeof(pmk));
        return -EIO;
    }

    mt7921e_mcu_bss_config_t bss_config;
    memset(&bss_config, 0, sizeof(bss_config));
    bss_config.bss_index = resources.bss_index;
    bss_config.omac_index = resources.omac_index;
    bss_config.band_index = 0U; /* Both frequencies use the same primary PHY. */
    bss_config.hardware_bss_index = resources.bss_index;
    bss_config.wmm_index =
        (uint8_t)(resources.bss_index % MT7921E_RESOURCE_BSS_SPACE);
    bss_config.active = 1U;
    bss_config.connection_state = MT7921E_MCU_BSS_STATE_CONNECTED;
    bss_config.dtim_period = bss.dtim_period ? bss.dtim_period : 1U;
    bss_config.phy_mode = bss.band == 1U ? 0x06U : 0x01U;
    bss_config.channel_band=bss.band;
    bss_config.primary_channel=bss.channel;
    bss_config.center_channel=bss.channel;
    bss_config.spatial_streams=mt7921e_capabilities.spatial_streams;
    /* Keep initial authentication legacy; switch the BSS PHY after HT negotiation. */
    int ht_requested = mt7921e_capabilities.ht && bss.qos && bss.ht.present && bss.ht.mcs[0] &&
        (bss.ht.primary_channel==0U || bss.ht.primary_channel==bss.channel);
    bss_config.wlan_index = resources.interface_wlan_index;
    bss_config.beacon_interval = bss.beacon_interval;
    memcpy(bss_config.bssid, bss.bssid, sizeof(bss_config.bssid));

    if(mt7921e_mcu_configure_bss(&bss_config,
                                 MT7921E_JOIN_MCU_TIMEOUT_MS) < 0) {
        bss_config.connection_state =
            MT7921E_MCU_BSS_STATE_DISCONNECTED;
        (void)mt7921e_mcu_configure_bss(&bss_config,
                                        MT7921E_JOIN_MCU_TIMEOUT_MS);
        (void)mt7921e_resources_release(&resources);
        mt7921e_crypto_wipe(pmk, sizeof(pmk));
        return -EIO;
    }

    uint8_t auth_frame[30];
    int auth_length = mt7921e_auth_build_request(
        auth_frame, sizeof(auth_frame), bss.bssid,
        mt7921e_capabilities.mac_address, bss.bssid, 0U);
    if(auth_length < 0 ||
       mt7921e_tx_submit_80211(auth_frame, (size_t)auth_length,
                               resources.interface_wlan_index,
                               resources.omac_index, mt7921e_management_rate(bss.band), 0) < 0) {
        bss_config.connection_state =
            MT7921E_MCU_BSS_STATE_DISCONNECTED;
        (void)mt7921e_mcu_configure_bss(&bss_config,
                                        MT7921E_JOIN_MCU_TIMEOUT_MS);
        (void)mt7921e_resources_release(&resources);
        mt7921e_crypto_wipe(auth_frame, sizeof(auth_frame));
        mt7921e_crypto_wipe(pmk, sizeof(pmk));
        return -EIO;
    }
    mt7921e_crypto_wipe(auth_frame, sizeof(auth_frame));

    flags = spin_lock_irqsave(&mt7921e_join_lock);
    uint32_t next_generation = mt7921e_join.generation + 1U;
    if(next_generation == 0U)
        next_generation = 1U;
    mt7921e_crypto_wipe(mt7921e_join.pmk, sizeof(mt7921e_join.pmk));
    memset(&mt7921e_join, 0, sizeof(mt7921e_join));
    mt7921e_join.state = WIFI_CONNECT_AUTHENTICATING;
    mt7921e_join.generation = next_generation;
    mt7921e_join.deadline_ns = 0U;
    mt7921e_join.tx_sequence = 1U;
    mt7921e_join.open_network = (uint8_t)open_network;
    mt7921e_join.ht_requested = (uint8_t)ht_requested;
    mt7921e_join.ht_center = ht_requested?mt7921e_ht_center(&bss,&bss.ht):bss.channel;
    memcpy(&mt7921e_join.bss, &bss, sizeof(bss));
    memcpy(&mt7921e_join.resources, &resources, sizeof(resources));
    memcpy(&mt7921e_join.bss_config, &bss_config, sizeof(bss_config));
    memcpy(mt7921e_join.pmk, pmk, sizeof(pmk));
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);
    mt7921e_state_changed(NETCTL_EV_WIFI_CONNECT);

    mt7921e_crypto_wipe(pmk, sizeof(pmk));
    return 0;
}

/*
 * A deauthentication/disassociation from our AP ends the join at once: in the
 * handshake (reason 15 = 4-way handshake timeout, typically a wrong
 * passphrase) or later (the AP restarts, or dropped this station).
 */
static int mt7921e_join_peer_left(void) {
    uint8_t frame[MT7921E_JOIN_FRAME_MAX];
    size_t frame_length = 0U;
    uint8_t bssid[6];
    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    memcpy(bssid, mt7921e_join.bss.bssid, sizeof(bssid));
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);

    int left = 0;
    while(!left && mt7921e_assoc_rx_dequeue(frame, sizeof(frame),
                                            &frame_length) == 1) {
        uint16_t subtype = frame[0] & 0xfcU;
        if(frame_length < 26U ||
           (subtype != 0xc0U && subtype != 0xa0U) ||
           /* An access point that shuts down may tell everybody (broadcast). */
           ((frame[4] & 1U) == 0U &&
            memcmp(frame + 4U, mt7921e_capabilities.mac_address, 6U) != 0) ||
           memcmp(frame + 10U, bssid, 6U) != 0)
            continue;
        unsigned reason = (unsigned)frame[24] | ((unsigned)frame[25] << 8);
        printk(KERN_WARNING "mt7921e: AP sent %s, reason %u%s\n",
               subtype == 0xc0U ? "deauthentication" : "disassociation", reason,
               reason == 15U ? " (4-way handshake timeout: wrong passphrase?)" :
               reason == 14U ? " (MIC failure)" : "");
        left = 1;
    }
    mt7921e_crypto_wipe(frame, sizeof(frame));
    return left;
}

/* CONNECTED: notice that the access point left us, or that it is gone. */
static void mt7921e_link_worker(uint64_t now_ns) {
    if(mt7921e_join_peer_left()) {
        mt7921e_join_fail(-ECONNRESET);
        return;
    }
    int scanning = mt7921e_scan_status() == MT7921E_SCAN_ACTIVE;
    mt7921e_scan_result_t bss;
    mt7921e_resource_handle_t resources;
    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    mt7921e_link_verdict_t verdict = mt7921e_join.state != WIFI_CONNECT_CONNECTED ?
        MT7921E_LINK_OK : mt7921e_link_check(&mt7921e_join.link, now_ns, scanning);
    uint16_t sequence = mt7921e_join.tx_sequence;
    if(verdict == MT7921E_LINK_PROBE) {
        mt7921e_join.tx_sequence = (uint16_t)((sequence + 1U) & 0x0fffU);
        memcpy(&bss, &mt7921e_join.bss, sizeof(bss));
        memcpy(&resources, &mt7921e_join.resources, sizeof(resources));
    }
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);

    if(verdict == MT7921E_LINK_LOST) {
        printk(KERN_WARNING "mt7921e: no beacons and no answer from the access point: link lost\n");
        mt7921e_join_fail(-ETIMEDOUT);
    } else if(verdict == MT7921E_LINK_PROBE) {
        uint8_t probe[128];
        int length = mt7921e_probe_build_request(
            probe, sizeof(probe), mt7921e_capabilities.mac_address, bss.bssid, sequence,
            bss.ssid, bss.ssid_length, bss.supported_rates, bss.supported_rates_length);
        if(length > 0)
            (void)mt7921e_tx_submit_80211(probe, (size_t)length,
                                          resources.interface_wlan_index,
                                          resources.omac_index,
                                          mt7921e_management_rate(bss.band), 0);
    }
}

static void mt7921e_connect_worker(uint64_t now_ns) {
    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    uint32_t state = mt7921e_join.state;
    uint64_t deadline = mt7921e_join.deadline_ns;
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);

    if(state == WIFI_CONNECT_CONNECTED) {
        mt7921e_link_worker(now_ns);
        return;
    }
    if(state == WIFI_CONNECT_WPA2) {
        if(mt7921e_wpa2_station_state() != MT7921E_WPA2_STATION_SECURED &&
           mt7921e_join_peer_left()) {
            mt7921e_join_fail(-ECONNRESET);
            return;
        }
        if(mt7921e_wpa2_station_state() == MT7921E_WPA2_STATION_SECURED) {
            flags = spin_lock_irqsave(&mt7921e_join_lock);
            if(mt7921e_join.state == WIFI_CONNECT_WPA2) {
                mt7921e_join.state = WIFI_CONNECT_CONNECTED;
                mt7921e_join.deadline_ns = 0U;
                mt7921e_link_start(&mt7921e_join.link, now_ns);
            }
            spin_unlock_irqrestore(&mt7921e_join_lock, flags);
            mt7921e_state_changed(NETCTL_EV_WIFI_CONNECT);
        } else if(deadline != 0U && now_ns >= deadline) {
            /*
             * The four-way handshake has its own deadline. Without this
             * check a missing M1/M3 leaves the interface stuck in WPA2
             * forever and keeps the allocated firmware resources.
             */
            printk(KERN_WARNING "mt7921e: WPA2 handshake timed out (station state %u)\n",
                   (unsigned)mt7921e_wpa2_station_state());
            mt7921e_join_fail(-ETIMEDOUT);
        }
        return;
    }
    if(state != WIFI_CONNECT_AUTHENTICATING &&
       state != WIFI_CONNECT_ASSOCIATING)
        return;
    if(deadline == 0U) {
        flags = spin_lock_irqsave(&mt7921e_join_lock);
        if(mt7921e_join.state == state && mt7921e_join.deadline_ns == 0U)
            mt7921e_join.deadline_ns = now_ns + MT7921E_JOIN_TIMEOUT_NS;
        spin_unlock_irqrestore(&mt7921e_join_lock, flags);
        return;
    }
    if(now_ns >= deadline) {
        mt7921e_join_fail(-ETIMEDOUT);
        return;
    }

    uint8_t frame[MT7921E_JOIN_FRAME_MAX];
    size_t frame_length = 0U;
    int queued = mt7921e_assoc_rx_dequeue(frame, sizeof(frame), &frame_length);
    if(queued != 1)
        return;

    mt7921e_join_context_t snapshot;
    flags = spin_lock_irqsave(&mt7921e_join_lock);
    memcpy(&snapshot, &mt7921e_join, sizeof(snapshot));
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);

    if(frame_length < 24U ||
       memcmp(frame + 4U, mt7921e_capabilities.mac_address, 6U) != 0 ||
       memcmp(frame + 10U, snapshot.bss.bssid, 6U) != 0 ||
       memcmp(frame + 16U, snapshot.bss.bssid, 6U) != 0) {
        mt7921e_crypto_wipe(frame, sizeof(frame));
        mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
        return;
    }
    uint16_t frame_control = (uint16_t)frame[0] |
                             ((uint16_t)frame[1] << 8);
    uint16_t subtype = frame_control & 0x00fcU;

    if(state == WIFI_CONNECT_AUTHENTICATING) {
        if(subtype != 0x00b0U) {
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            return;
        }
        uint16_t status = 0xffffU;
        int parsed = mt7921e_auth_parse_response(
            frame, frame_length, mt7921e_capabilities.mac_address,
            snapshot.bss.bssid, &status);
        if(parsed < 0) {
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            mt7921e_join_fail(-EINVAL);
            return;
        }
        if(status != 0U) {
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            mt7921e_join_fail(-EACCES);
            return;
        }

        uint8_t assoc_frame[256];
        uint16_t capability = snapshot.open_network ? 0x0001U : 0x0011U;
        uint8_t local_ht[MT7921E_HT_CAP_SIZE];
        const uint8_t *ht_ie=NULL;
        if(snapshot.ht_requested && mt7921e_ht_local_cap(local_ht,
             mt7921e_capabilities.spatial_streams,mt7921e_capabilities.rx_ldpc,
             snapshot.ht_center!=snapshot.bss.channel)==0)
            ht_ie=local_ht;
        int assoc_length = mt7921e_assoc_build_request_ht(
            assoc_frame, sizeof(assoc_frame), snapshot.bss.bssid,
            mt7921e_capabilities.mac_address, snapshot.bss.bssid,
            snapshot.tx_sequence, snapshot.bss.ssid,
            snapshot.bss.ssid_length, snapshot.bss.supported_rates,
            snapshot.bss.supported_rates_length, capability, 10U, snapshot.bss.qos, ht_ie);
        if(assoc_length < 0 ||
           mt7921e_tx_submit_80211(assoc_frame, (size_t)assoc_length,
                                   snapshot.resources.interface_wlan_index,
                                   snapshot.resources.omac_index,
                                   mt7921e_management_rate(snapshot.bss.band), 0) < 0) {
            mt7921e_crypto_wipe(assoc_frame, sizeof(assoc_frame));
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            mt7921e_join_fail(-EIO);
            return;
        }
        mt7921e_crypto_wipe(assoc_frame, sizeof(assoc_frame));
        flags = spin_lock_irqsave(&mt7921e_join_lock);
        if(mt7921e_join.state == WIFI_CONNECT_AUTHENTICATING) {
            mt7921e_join.state = WIFI_CONNECT_ASSOCIATING;
            mt7921e_join.tx_sequence =
                (uint16_t)((snapshot.tx_sequence + 1U) & 0x0fffU);
            mt7921e_join.deadline_ns = now_ns + MT7921E_JOIN_TIMEOUT_NS;
        }
        spin_unlock_irqrestore(&mt7921e_join_lock, flags);
        mt7921e_state_changed(NETCTL_EV_WIFI_CONNECT);
    } else {
        if(subtype != 0x0010U) {
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            return;
        }
        mt7921e_assoc_response_t response;
        int parsed = mt7921e_assoc_parse_response(
            frame, frame_length, mt7921e_capabilities.mac_address,
            snapshot.bss.bssid, &response);
        if(parsed == 0 && response.status_code == 0U && snapshot.open_network &&
           (response.has_rsn || (response.capability & 0x0010U)))
            parsed = MT7921E_ASSOC_BAD_RSN;
        if(parsed < 0 || response.status_code != 0U) {
            if(parsed < 0) {
                const char *reason = "invalid header";
                if(parsed == MT7921E_ASSOC_BAD_AID)
                    reason = "invalid association ID";
                else if(parsed == MT7921E_ASSOC_TRUNCATED_IE)
                    reason = "truncated information element";
                else if(parsed == MT7921E_ASSOC_BAD_RSN)
                    reason = "duplicate, invalid or incompatible RSN";
                printk(KERN_WARNING "mt7921e: invalid association response (%u bytes): %s\n",
                       (unsigned)frame_length, reason);
            } else {
                printk(KERN_WARNING "mt7921e: AP rejected association (status %u)\n",
                       (unsigned)response.status_code);
            }
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            mt7921e_join_fail(parsed < 0 ? -EINVAL : -ECONNREFUSED);
            return;
        }

        mt7921e_mcu_station_config_t station;
        memset(&station, 0, sizeof(station));
        station.bss_index = snapshot.resources.bss_index;
        station.omac_index = snapshot.resources.omac_index;
        station.wlan_index = snapshot.resources.station_wlan_index;
        station.association_id = response.association_id;
        /* TID 0 is best effort; do not use a mandatory-admission AC. */
        station.qos = snapshot.bss.qos && response.qos && !response.edca[0].acm;
        if(station.qos && mt7921e_mcu_set_edca(snapshot.resources.bss_index,
            snapshot.bss_config.wmm_index,response.edca,MT7921E_JOIN_MCU_TIMEOUT_MS)<0)
            station.qos=0U;
        snapshot.bss_config.qos=station.qos;
        uint8_t ht_center=mt7921e_ht_center(&snapshot.bss,&response.ht);
        if(ht_center!=snapshot.ht_center)ht_center=snapshot.bss.channel;
        if(snapshot.ht_requested && station.qos && response.ht.present &&
           (!response.ht.primary_channel || response.ht.primary_channel==snapshot.bss.channel) &&
           mt7921e_ht_negotiate(&station.ht,&response.ht,
               mt7921e_capabilities.spatial_streams,mt7921e_capabilities.tx_ldpc,
               ht_center!=snapshot.bss.channel)==0) {
            if(ht_center!=snapshot.bss.channel && mt7921e_mcu_set_channel_width(
                 snapshot.bss.band,snapshot.bss.channel,ht_center,
                 mt7921e_capabilities.spatial_streams,MT7921E_JOIN_MCU_TIMEOUT_MS)<0) {
                if(mt7921e_mcu_set_channel(snapshot.bss.band,snapshot.bss.channel,
                       mt7921e_capabilities.spatial_streams,MT7921E_JOIN_MCU_TIMEOUT_MS)<0) {
                    mt7921e_crypto_wipe(&station,sizeof(station));
                    mt7921e_crypto_wipe(frame,sizeof(frame));
                    mt7921e_crypto_wipe(&snapshot,sizeof(snapshot));
                    mt7921e_join_fail(-EIO);return;
                }
                ht_center=snapshot.bss.channel;
                station.ht.capability&=(uint16_t)~(MT7921E_HT_CAP_40MHZ|MT7921E_HT_CAP_SGI40);
            }
            station.band=snapshot.bss.band;
            int rcpi=2*(snapshot.bss.rssi_dbm+110);
            station.rcpi=(uint8_t)(rcpi<0?0:rcpi>220?220:rcpi);
            static const uint8_t rates[]={2,4,11,22,12,18,24,36,48,72,96,108};
            for(unsigned i=0;i<snapshot.bss.supported_rates_length;i++) {
                uint8_t rate=snapshot.bss.supported_rates[i];
                for(unsigned j=0;j<sizeof(rates);j++) if((rate&127U)==rates[j]) {
                    if(station.band==2U && j<4U)continue;
                    station.legacy_rates|=(uint16_t)(1U<<(j<4U?j:j+2U));
                    if(rate&128U)station.basic_rates|=(uint16_t)(1U<<(station.band==2U?j-4U:j));
                }
            }
            snapshot.bss_config.center_channel=ht_center;
            snapshot.bss_config.phy_mode|=station.band==1U?0x08U:0x10U;
            snapshot.bss_config.non_ht_basic_phy=station.band==1U?0x03U:0x08U;
        }
        memcpy(station.peer_address, snapshot.bss.bssid, 6U);
        station.connection_state = MT7921E_MCU_CONN_STATE_CONNECT;
        station.newly_created = 1U;

        if(mt7921e_mcu_configure_association(
               &snapshot.resources, &snapshot.bss_config, &station,
               MT7921E_JOIN_MCU_TIMEOUT_MS) < 0) {
            mt7921e_crypto_wipe(&station, sizeof(station));
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            mt7921e_join_fail(-EIO);
            return;
        }

        /* Record the created peer immediately so later failures roll it back. */
        flags = spin_lock_irqsave(&mt7921e_join_lock);
        if(mt7921e_join.state == WIFI_CONNECT_ASSOCIATING) {
            memcpy(&mt7921e_join.station_config, &station, sizeof(station));
            mt7921e_join.station_created = 1U;
            mt7921e_join.bss.qos = station.qos;
            mt7921e_join.bss_config = snapshot.bss_config;
            if(station.ht.present)
                printk("mt7921e: HT%u negotiated, MCS masks %02x/%02x\n",
                    ht_center!=snapshot.bss.channel?40U:20U,station.ht.mcs[0],station.ht.mcs[1]);
        }
        spin_unlock_irqrestore(&mt7921e_join_lock, flags);

        if(snapshot.open_network) {
            /* Authorize the firmware data port without installing keys. */
            station.connection_state = MT7921E_MCU_CONN_STATE_PORT_SECURE;
            station.newly_created = 0U;
            if(mt7921e_mcu_update_station(&station, MT7921E_JOIN_MCU_TIMEOUT_MS) < 0) {
                mt7921e_crypto_wipe(&station, sizeof(station));
                mt7921e_crypto_wipe(frame, sizeof(frame));
                mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
                mt7921e_join_fail(-EIO);
                return;
            }
            flags = spin_lock_irqsave(&mt7921e_join_lock);
            if(mt7921e_join.state == WIFI_CONNECT_ASSOCIATING &&
               mt7921e_join.generation == snapshot.generation) {
                mt7921e_join.station_config = station;
                mt7921e_join.state = WIFI_CONNECT_CONNECTED;
                mt7921e_join.deadline_ns = 0U;
                mt7921e_link_start(&mt7921e_join.link, clock_ns());
            }
            spin_unlock_irqrestore(&mt7921e_join_lock, flags);
            mt7921e_state_changed(NETCTL_EV_WIFI_CONNECT);
            mt7921e_crypto_wipe(&station, sizeof(station));
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            return;
        }

        if(mt7921e_wpa2_station_configure(
               snapshot.pmk, snapshot.bss.bssid,
               mt7921e_capabilities.mac_address,
               &snapshot.resources, response.association_id,
               station.qos) < 0) {
            mt7921e_crypto_wipe(&station, sizeof(station));
            mt7921e_crypto_wipe(frame, sizeof(frame));
            mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
            mt7921e_join_fail(-EIO);
            return;
        }

        flags = spin_lock_irqsave(&mt7921e_join_lock);
        if(mt7921e_join.state == WIFI_CONNECT_ASSOCIATING) {
            mt7921e_join.wpa2_armed = 1U;
            mt7921e_join.state = WIFI_CONNECT_WPA2;
            mt7921e_join.deadline_ns = now_ns + 15000000000ULL;
            mt7921e_crypto_wipe(mt7921e_join.pmk,
                                sizeof(mt7921e_join.pmk));
        }
        spin_unlock_irqrestore(&mt7921e_join_lock, flags);
        mt7921e_state_changed(NETCTL_EV_WIFI_CONNECT);
        mt7921e_crypto_wipe(&station, sizeof(station));
    }

    mt7921e_crypto_wipe(frame, sizeof(frame));
    mt7921e_crypto_wipe(&snapshot, sizeof(snapshot));
}

static uint8_t mt7921e_rx_frame[MT7921E_DMA_RX_DATA_BUFFER_SIZE];

static int mt7921e_wpa2_rx_accept_protected(
    uint8_t *frame, size_t frame_length,
    const mt7921e_dma_rx_security_t *security) {
    if(!frame || !security || frame_length<24U ||
       security->cipher_mode!=MT7921E_RX_CIPHER_CCMP || !security->decrypted ||
       security->packet_number==0U)
        return -1;

    uint16_t fc=(uint16_t)frame[0]|((uint16_t)frame[1]<<8);
    if(((fc>>2)&3U)!=2U || (fc&0x4000U)==0U ||
       (fc&0x0200U)==0U || (fc&0x0100U)!=0U)
        return -1;

    uint8_t tid=MT7921E_CCMP_NON_QOS_TID;
    uint8_t subtype=(uint8_t)((fc>>4)&15U);
    if(subtype&8U) {
        size_t qos_offset=24U;
        if((fc&0x0300U)==0x0300U) qos_offset+=6U;
        if(frame_length<qos_offset+2U) return -1;
        tid=(uint8_t)(frame[qos_offset]&0x0fU);
    }
    int group=(frame[4U]&1U)!=0U;
    uint64_t flags=spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    int accepted=0;
    if(mt7921e_wpa2_station.state==MT7921E_WPA2_STATION_SECURED &&
       memcmp(frame+10U,mt7921e_wpa2_station.bssid,6U)==0 &&
       (group || memcmp(frame+4U,mt7921e_wpa2_station.station,6U)==0)) {
        if(group) {
            if(security->key_id==mt7921e_wpa2_station.gtk_id)
                accepted=mt7921e_ccmp_pn_accept(
                    &mt7921e_wpa2_station.group_rx_pn,tid,
                    security->packet_number)==0;
        } else if(security->key_id==0U) {
            accepted=mt7921e_ccmp_pn_accept(
                &mt7921e_wpa2_station.pairwise_rx_pn,tid,
                security->packet_number)==0;
        }
    }
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock,flags);
    if(!accepted) return -1;

    /* Hardware stripped CCMP IV/MIC and authenticated the MPDU. */
    fc&=(uint16_t)~0x4000U;
    frame[0]=(uint8_t)fc;

    frame[1]=(uint8_t)(fc>>8);
    return 0;
}

/* ------------------------------------------------------------------------- */
/* Ethernet netdev glue.                                                     */
/* ------------------------------------------------------------------------- */

static int mt7921e_netdev_xmit(netdev_t *dev, netbuf_t *nb) {
    if(nb==NULL)
        return -1;
    int result=-1;
    if(dev!=&mt7921e_netdev || !netdev_running(dev) ||
       nb->len<MT7921E_NET_ETH_HEADER_SIZE ||
       nb->len>MT7921E_NET_ETH_HEADER_SIZE+dev->mtu)
        goto out;

    const uint8_t *eth=nb->data;
    mt7921e_resource_handle_t resources;
    uint8_t bssid[6],station[6],qos;
    uint16_t sequence;
    uint64_t flags=spin_lock_irqsave(&mt7921e_join_lock);
    int open_network=mt7921e_join.state==WIFI_CONNECT_CONNECTED && mt7921e_join.open_network;
    if(open_network) {
        resources=mt7921e_join.resources;
        memcpy(bssid,mt7921e_join.bss.bssid,sizeof(bssid));
        memcpy(station,mt7921e_capabilities.mac_address,sizeof(station));
        qos=mt7921e_join.bss.qos;
        sequence=mt7921e_join.tx_sequence;
        mt7921e_join.tx_sequence=(uint16_t)((sequence+1U)&0x0fffU);
    }
    spin_unlock_irqrestore(&mt7921e_join_lock,flags);
    if(!open_network) {
    flags=spin_lock_irqsave(&mt7921e_wpa2_station_lock);
    if(mt7921e_wpa2_station.state!=MT7921E_WPA2_STATION_SECURED) {
        spin_unlock_irqrestore(&mt7921e_wpa2_station_lock,flags);
        goto out;
    }
    memcpy(&resources,&mt7921e_wpa2_station.resources,sizeof(resources));
    memcpy(bssid,mt7921e_wpa2_station.bssid,sizeof(bssid));
    memcpy(station,mt7921e_wpa2_station.station,sizeof(station));
    qos=mt7921e_wpa2_station.qos;
    sequence=mt7921e_wpa2_station.tx_sequence;
    mt7921e_wpa2_station.tx_sequence=
        (uint16_t)((sequence+1U)&0x0fffU);
    spin_unlock_irqrestore(&mt7921e_wpa2_station_lock,flags);
    }

    if(!mt7921e_resources_valid(&resources) ||
       memcmp(eth+6U,station,6U)!=0) {
        mt7921e_crypto_wipe(&resources,sizeof(resources));
        mt7921e_crypto_wipe(bssid,sizeof(bssid));
        mt7921e_crypto_wipe(station,sizeof(station));
        goto out;
    }

    /* DMA submission copies synchronously into its coherent TX slot.
     * Avoid allocating and freeing a physical page for every temporary MPDU. */
    uint8_t frame[MT7921E_NET_80211_HEADER_SIZE+MT7921E_NET_SNAP_SIZE+1500U];
    size_t frame_length=0U;
    if(mt7921e_net_ethernet_to_mpdu_mode(eth,nb->len,bssid,station,qos,
           sequence,!open_network,frame,sizeof(frame),&frame_length)==0) {
        if(open_network) {
            uint8_t txd[MT7921E_TXD_SIZE];
            flags=spin_lock_irqsave(&mt7921e_join_lock);
            if(mt7921e_join.state==WIFI_CONNECT_CONNECTED && mt7921e_join.open_network &&
               mt7921e_join.resources.generation==resources.generation &&
               mt7921e_txwi_build_open_80211(txd,frame,frame_length,
                   resources.station_wlan_index,resources.omac_index)==0)
                result=mt7921e_dma_data_tx_submit(txd,sizeof(txd),frame,frame_length);
            spin_unlock_irqrestore(&mt7921e_join_lock,flags);
        } else
            result=mt7921e_tx_submit_protected_data(frame,frame_length);
    }

    mt7921e_crypto_wipe(&resources,sizeof(resources));
    mt7921e_crypto_wipe(bssid,sizeof(bssid));
    mt7921e_crypto_wipe(station,sizeof(station));
out:
    netbuf_free(nb);
    return result;
}

static int mt7921e_netdev_poll(netdev_t *dev, int budget) {
    if(dev!=&mt7921e_netdev || !mt7921e_ready || budget<=0)
        return 0;

    uint64_t join_flags=spin_lock_irqsave(&mt7921e_join_lock);
    int open_link=mt7921e_join.state==WIFI_CONNECT_CONNECTED && mt7921e_join.open_network;
    spin_unlock_irqrestore(&mt7921e_join_lock,join_flags);
    netdev_carrier(dev,open_link ||
        mt7921e_wpa2_station_state()==MT7921E_WPA2_STATION_SECURED);
    (void)mt7921e_dma_data_tx_reclaim();

    uint8_t done = 0;
    int scanning = mt7921e_scan_status() == MT7921E_SCAN_ACTIVE;
    if(scanning && mt7921e_mcu_poll_events(32))
        done = mt7921e_mcu_scan_done_sequence();

    int consumed=0;
    while(consumed<budget) {
        size_t frame_length=0U;
        int8_t rssi_dbm=-127;
        uint8_t channel=0U;
        mt7921e_dma_rx_security_t security;
        int status=mt7921e_dma_rx_data_poll_batch(
            mt7921e_rx_frame,sizeof(mt7921e_rx_frame),&frame_length,
            &rssi_dbm,&channel,&security);
        if(status == 0) {
            if(scanning)
                mt7921e_scan_progress(done, clock_ns());
            break;
        }
        consumed++;
        if(status<0 || frame_length<24U)
            continue;

        uint16_t fc=(uint16_t)mt7921e_rx_frame[0]|
                    ((uint16_t)mt7921e_rx_frame[1]<<8);
        uint8_t type=(uint8_t)((fc>>2)&3U);
        if(type==0U) {
            mt7921e_mgmt_receive(mt7921e_rx_frame, frame_length, rssi_dbm, channel);
            continue;
        }
        if(type!=2U)
            continue;
        mt7921e_join_heard(mt7921e_rx_frame,0);

        int was_protected=(fc&0x4000U)!=0U;
        uint8_t bssid[6],station[6];
        uint64_t flags=spin_lock_irqsave(&mt7921e_join_lock);
        int open_network=mt7921e_join.state==WIFI_CONNECT_CONNECTED && mt7921e_join.open_network;
        uint32_t open_generation=mt7921e_join.generation;
        if(open_network) {
            memcpy(bssid,mt7921e_join.bss.bssid,sizeof(bssid));
            memcpy(station,mt7921e_capabilities.mac_address,sizeof(station));
        }
        spin_unlock_irqrestore(&mt7921e_join_lock,flags);
        if(open_network && (was_protected || security.cipher_mode!=0U))
            continue;
        if(was_protected) {
            if(mt7921e_wpa2_rx_accept_protected(
                   mt7921e_rx_frame,frame_length,&security)<0)
                continue;
        } else if(security.cipher_mode!=0U) {
            continue;
        }

        int station_configured=open_network;
        if(!open_network) {
            flags=spin_lock_irqsave(&mt7921e_wpa2_station_lock);
            station_configured=mt7921e_wpa2_station.state!=MT7921E_WPA2_STATION_DISABLED;
            memcpy(bssid,mt7921e_wpa2_station.bssid,sizeof(bssid));
            memcpy(station,mt7921e_wpa2_station.station,sizeof(station));
            spin_unlock_irqrestore(&mt7921e_wpa2_station_lock,flags);
        }
        if(!station_configured)
            continue;

        if(frame_length>=26U && (fc&0x00f0U)==0x0080U && (mt7921e_rx_frame[24]&0x80U)) {
            /* Only data from a connected HT station, never pre-key EAPOL. */
            flags=spin_lock_irqsave(&mt7921e_join_lock);
            int allowed=mt7921e_join.state==WIFI_CONNECT_CONNECTED &&
                mt7921e_join.station_config.ht.present &&
                mt7921e_join.open_network==open_network &&
                (!open_network || mt7921e_join.generation==open_generation);
            spin_unlock_irqrestore(&mt7921e_join_lock,flags);
            size_t offset=0;
            if(allowed && (open_network||was_protected) && (dev->flags&IFF_UP) && dev->carrier &&
               mt7921e_net_amsdu_begin(mt7921e_rx_frame,frame_length,bssid,station,&offset)>0) {
                while(offset<frame_length) {
                    netbuf_t *sub=netbuf_alloc(MT7921E_NET_ETH_HEADER_SIZE+1500U,NETBUF_HEADROOM);
                    if(!sub)break;
                    size_t bytes=0;
                    if(mt7921e_net_amsdu_next(mt7921e_rx_frame,frame_length,&offset,station,
                       sub->data,MT7921E_NET_ETH_HEADER_SIZE+1500U,&bytes)!=1 || !netbuf_put(sub,bytes)) {
                        netbuf_free(sub);break;
                    }
                    sub->dev=dev;netdev_rx(dev,sub);
                }
            }
            continue;
        }
        /* Decode straight into the network stack's final packet buffer. */
        size_t ethernet_capacity=MT7921E_NET_ETH_HEADER_SIZE+1500U;
        netbuf_t *nb=netbuf_alloc(ethernet_capacity,NETBUF_HEADROOM);
        if(nb==NULL)
            continue;
        uint8_t *ethernet=nb->data;
        size_t ethernet_length=0U;
        int converted=mt7921e_net_mpdu_to_ethernet(
            mt7921e_rx_frame,frame_length,bssid,station,
            ethernet,ethernet_capacity,&ethernet_length);
        mt7921e_crypto_wipe(bssid,sizeof(bssid));
        mt7921e_crypto_wipe(station,sizeof(station));
        if(converted<0) {
            netbuf_free(nb);
            continue;
        }

        uint16_t ether_type=(uint16_t)((uint16_t)ethernet[12U]<<8)|
                            (uint16_t)ethernet[13U];
        if(ether_type==0x888eU) {
            if(!open_network)
                (void)mt7921e_wpa2_rx_enqueue(mt7921e_rx_frame,frame_length);
            netbuf_free(nb);
            continue;
        }
        /* Plain data is permitted only on the explicitly open association. */
        if(open_network) {
            flags=spin_lock_irqsave(&mt7921e_join_lock);
            int still_open=mt7921e_join.state==WIFI_CONNECT_CONNECTED &&
                mt7921e_join.open_network && mt7921e_join.generation==open_generation;
            spin_unlock_irqrestore(&mt7921e_join_lock,flags);
            if(!still_open) {
                netbuf_free(nb);
                continue;
            }
        } else if(!was_protected) {
            netbuf_free(nb);
            continue;
        }
        if(!(dev->flags&IFF_UP) || !dev->carrier ||
           !netbuf_put(nb,ethernet_length)) {
            netbuf_free(nb);
            continue;
        }
        nb->dev=dev;
        netdev_rx(dev,nb);
    }
    mt7921e_dma_rx_data_flush();
    return consumed;
}

static const netdev_ops_t mt7921e_netdev_ops = {
    .xmit=mt7921e_netdev_xmit,
    .poll=mt7921e_netdev_poll,
};

static void mt7921e_event_timer(uint64_t now_ns) {
    if(!mt7921e_ready)
        return;
    mt7921e_connect_worker(now_ns);
    mt7921e_wpa2_station_worker();
    (void)mt7921e_dma_data_tx_reclaim();
    (void)mt7921e_mcu_poll_events(8);
    mt7921e_scan_progress(0, now_ns);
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
    return mt7921e_scan_start(&scan);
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
    return 0;
}

static int mt7921e_wl_connect(netdev_t *dev, const wifi_connect_request_t *request) {
    (void) dev;
    if(!mt7921e_ready)
        return -ENODEV;
    if(request->passphrase_length > WIFI_CONNECT_PASSPHRASE_MAX)
        return -EINVAL;
    wifi_connect_request_t connect = *request;
    int result = mt7921e_connect_start(&connect);
    mt7921e_crypto_wipe(&connect, sizeof(connect));
    return result;
}

static int mt7921e_wl_connect_status(netdev_t *dev, wifi_connect_status_t *status) {
    (void) dev;
    if(!mt7921e_ready)
        return -ENODEV;
    memset(status, 0, sizeof(*status));
    uint64_t flags = spin_lock_irqsave(&mt7921e_join_lock);
    status->state = mt7921e_join.state;
    status->error = mt7921e_join.error;
    status->failed_stage = mt7921e_join.failed_stage;
    memcpy(status->bssid, mt7921e_join.bss.bssid,
           sizeof(status->bssid));
    spin_unlock_irqrestore(&mt7921e_join_lock, flags);
    return 0;
}

static int mt7921e_wl_disconnect(netdev_t *dev) {
    (void) dev;
    if(!mt7921e_ready)
        return -ENODEV;
    return mt7921e_disconnect();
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
