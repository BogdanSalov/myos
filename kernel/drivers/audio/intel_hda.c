/* Intel High Definition Audio controller and codec discovery. */
#include <arch/x86_64/clock.h>
#include <boot_info.h>
#include <drivers/intel_hda.h>
#include <drivers/dma_mem.h>
#include <drivers/mmio.h>
#include <drivers/pci.h>
#include <drivers/iommu.h>
#include <kmsg.h>
#include <fs/devfs.h>
#include <mm/uaccess.h>
#include <mm/kheap.h>
#include <proc/mutex.h>
#include <proc/proc.h>
#include <shared/errno.h>
#include <shared/pcm.h>
#include <shared/poll.h>
#include <shared/string.h>

#define HDA_GCAP        0x00
#define HDA_VMIN        0x02
#define HDA_VMAJ        0x03
#define HDA_GCTL        0x08
#define HDA_WAKEEN      0x0c
#define HDA_STATESTS    0x0e
#define HDA_INTCTL      0x20
#define HDA_CORBCTL     0x4c
#define HDA_RIRBCTL     0x5c
#define HDA_ICOI        0x60
#define HDA_ICII        0x64
#define HDA_ICIS        0x68
#define HDA_BAR_MIN     0x6c

#define HDA_CRST        (1U << 0)
#define HDA_CODEC_MASK  0x7fffU
#define HDA_ICB         (1U << 0)
#define HDA_IRV         (1U << 1)
#define HDA_GET_PARAMETER       0xf00U
#define HDA_GET_CONNECTION_LIST 0xf02U
#define HDA_GET_CONNECTION_SELECT 0xf01U
#define HDA_SET_CONNECTION_SELECT 0x701U
#define HDA_GET_PIN_CONTROL       0xf07U
#define HDA_SET_PIN_CONTROL       0x707U
#define HDA_PIN_CONTROL_OUT       (1U << 6)
#define HDA_GET_CONFIG_DEFAULT  0xf1cU
#define HDA_SET_AMP_GAIN_MUTE   0x3U /* 4-bit verb with a 16-bit payload */
#define HDA_AMP_SET_OUTPUT      (1U << 15)
#define HDA_AMP_SET_INPUT       (1U << 14)
#define HDA_AMP_SET_LEFT        (1U << 13)
#define HDA_AMP_SET_RIGHT       (1U << 12)
#define HDA_SET_POWER_STATE     0x705U
#define HDA_GET_POWER_STATE     0xf05U
#define HDA_SET_PIN_SENSE       0x709U
#define HDA_GET_PIN_SENSE       0xf09U
#define HDA_SET_EAPD            0x70cU
#define HDA_GET_EAPD            0xf0cU
#define HDA_EAPD_ENABLE         (1U << 1)
#define HDA_PIN_CONTROL_HP      (1U << 7)

#define HDA_PARAM_VENDOR_ID     0x00
#define HDA_PARAM_NODE_COUNT    0x04
#define HDA_PARAM_FUNCTION_TYPE 0x05
#define HDA_PARAM_WIDGET_CAPS   0x09
#define HDA_PARAM_CONNECTIONS   0x0e
#define HDA_PARAM_PIN_CAPS      0x0c
#define HDA_PARAM_INPUT_AMP_CAPS  0x0d
#define HDA_PARAM_OUTPUT_AMP_CAPS 0x12

#define HDA_AUDIO_FUNCTION      0x01
#define HDA_WIDGET_OUTPUT       0x00
#define HDA_WIDGET_MIXER        0x02
#define HDA_WIDGET_SELECTOR     0x03
#define HDA_WIDGET_DIGITAL      (1U << 9)
#define HDA_WIDGET_HAS_LIST     (1U << 8)
#define HDA_WIDGET_PIN          0x04
#define HDA_WIDGET_IN_AMP       (1U << 1)
#define HDA_WIDGET_OUT_AMP      (1U << 2)
#define HDA_WIDGET_AMP_OVERRIDE (1U << 3)
#define HDA_WIDGET_POWER        (1U << 10)
#define HDA_PIN_TRIGGER_REQUIRED (1U << 1)
#define HDA_PIN_PRESENCE_DETECT (1U << 2)
#define HDA_PIN_HP_DRIVE        (1U << 3)
#define HDA_PIN_OUTPUT_CAPABLE  (1U << 4)
#define HDA_PIN_EAPD            (1U << 16)

#define PCI_CAP_PM      0x01
#define PCI_BAR0_REG    0x10
#define PCI_PMCSR       0x04
#define PCI_PM_STATE    0x0003U
#define PCI_PM_PME_EN   (1U << 8)
#define PCI_PM_PME_STS  (1U << 15)

static int hda_power_up(pci_dev_t *dev) {
    uint16_t pm = pci_find_cap(dev, PCI_CAP_PM);
    if(!pm)
        return 0;

    uint16_t reg = pm + PCI_PMCSR;
    uint16_t control = pci_config_read16(dev->segment, dev->bus, dev->dev, dev->func, reg);
    if(control == 0xffffU)
        return -1;
    if(!(control & PCI_PM_STATE))
        return 0;

    /* A D3hot function may lose its BAR registers when brought to D0. */
    uint32_t low = pci_config_read32(dev->segment, dev->bus, dev->dev, dev->func, PCI_BAR0_REG);
    uint32_t high = 0;
    if(dev->bar[0].type == PCI_BAR_MEM64)
        high = pci_config_read32(dev->segment, dev->bus, dev->dev, dev->func, PCI_BAR0_REG + 4);
    pci_config_write16(dev->segment, dev->bus, dev->dev, dev->func, reg,
                       control & ~(PCI_PM_STATE | PCI_PM_PME_EN | PCI_PM_PME_STS));
    mdelay(10);
    if(pci_config_read16(dev->segment, dev->bus, dev->dev, dev->func, reg) & PCI_PM_STATE)
        return -1;
    pci_config_write32(dev->segment, dev->bus, dev->dev, dev->func, PCI_BAR0_REG, low);
    if(dev->bar[0].type == PCI_BAR_MEM64)
        pci_config_write32(dev->segment, dev->bus, dev->dev, dev->func, PCI_BAR0_REG + 4, high);
    return 0;
}

/* As Linux azx_init_pci: the PCM buffers are ordinary write-back memory, so
 * the controller must snoop CPU caches, and TCSEL = TC0 avoids static on
 * some codecs (AMD and ATI parts do not have that register). */
static void hda_pci_setup(pci_dev_t *dev) {
    uint16_t s = dev->segment;
    uint8_t b = dev->bus, d = dev->dev, f = dev->func;
    int amd = dev->vendor == 0x1022 || dev->vendor == 0x1002;
    if(!amd) {
        uint8_t tcsel = pci_config_read8(s, b, d, f, 0x44);
        if(tcsel & 0x07U)
            pci_config_write8(s, b, d, f, 0x44, tcsel & ~0x07U);
    }
    if(dev->vendor == 0x1022 ||
       (dev->vendor == 0x1002 && (dev->device == 0x437b || dev->device == 0x4383))) {
        uint8_t misc = pci_config_read8(s, b, d, f, 0x42);
        if((misc & 0x07U) != 0x02U)
            pci_config_write8(s, b, d, f, 0x42, (misc & ~0x07U) | 0x02U);
    } else if(dev->vendor == 0x8086) {
        uint16_t devc = pci_config_read16(s, b, d, f, 0x78);
        if(devc != 0xffffU && (devc & (1U << 11)))
            pci_config_write16(s, b, d, f, 0x78, devc & ~(1U << 11));
    }
}

static int hda_set_reset(volatile void *mmio, uint32_t crst) {
    /* The other global control bits can stay clear in polling mode. */
    mmio_write32(mmio, HDA_GCTL, crst);
    for(unsigned elapsed = 0; elapsed < 10000; elapsed += 10) {
        uint32_t control = mmio_read32(mmio, HDA_GCTL);
        if(control == 0xffffffffU)
            return -1;
        if((control & HDA_CRST) == crst)
            return 0;
        udelay(10);
    }
    return -1;
}

static int hda_reset(volatile void *mmio) {
    mmio_write32(mmio, HDA_INTCTL, 0);
    mmio_write16(mmio, HDA_WAKEEN, 0);
    if(mmio_read32(mmio, HDA_GCTL) & HDA_CRST)
        mmio_write16(mmio, HDA_STATESTS, HDA_CODEC_MASK);
    if(hda_set_reset(mmio, 0) < 0)
        return -1;
    mdelay(1); /* Hold link reset before releasing the codecs. */
    if(hda_set_reset(mmio, HDA_CRST) < 0)
        return -1;
    mdelay(2); /* Let codecs signal presence after the link leaves reset. */
    mmio_write8(mmio, HDA_CORBCTL, 0);
    mmio_write8(mmio, HDA_RIRBCTL, 0);
    return 0;
}

/* Send one immediate 20-bit verb (12-bit verb + 8-bit payload or 4-bit verb
 * + 16-bit payload) with the CORB and RIRB engines stopped. */
static int hda_verb(volatile void *mmio, unsigned address, unsigned node,
                    uint32_t verb, uint32_t *response) {
    if(mmio_read16(mmio, HDA_ICIS) & HDA_ICB)
        return -1;
    mmio_write16(mmio, HDA_ICIS, HDA_IRV); /* Clear the previous response (W1C). */
    mmio_write32(mmio, HDA_ICOI, (address << 28) | (node << 20) | (verb & 0xfffffU));
    mmio_write16(mmio, HDA_ICIS, HDA_ICB);
    for(unsigned elapsed = 0; elapsed < 10000; elapsed += 10) {
        if((mmio_read16(mmio, HDA_ICIS) & (HDA_ICB | HDA_IRV)) == HDA_IRV) {
            *response = mmio_read32(mmio, HDA_ICII);
            mmio_write16(mmio, HDA_ICIS, HDA_IRV);
            return 0;
        }
        udelay(10);
    }
    return -1;
}

/* A 4-bit verb (SET_FORMAT 0x2 as 0x200) may carry a 16-bit payload. */
static int hda_command(volatile void *mmio, unsigned address, unsigned node,
                         unsigned verb, unsigned payload, uint32_t *response) {
    return hda_verb(mmio, address, node, (verb << 8) | payload, response);
}

static int hda_parameter(volatile void *mmio, unsigned address, unsigned node,
                         unsigned parameter, uint32_t *value) {
    return hda_command(mmio, address, node, HDA_GET_PARAMETER, parameter, value);
}

static int hda_child_nodes(volatile void *mmio, unsigned address, unsigned node,
                           unsigned *first, unsigned *end) {
    uint32_t value;
    if(hda_parameter(mmio, address, node, HDA_PARAM_NODE_COUNT, &value) < 0)
        return -1;
    *first = (value >> 16) & 0xffU;
    unsigned count = value & 0xffU;
    *end = *first + count;
    return (*end <= 256U && (*first != 0 || count == 0)) ? 0 : -1;
}

#define HDA_ROUTE_MAX 16

typedef struct {
    /* nodes[0] is the pin, nodes[count - 1] the converter. input[i] is the
     * index of nodes[i + 1] in the connection list of nodes[i]; select[i]
     * says whether nodes[i] must pick it with SET_CONNECTION_SELECT. */
    uint8_t nodes[HDA_ROUTE_MAX], select[HDA_ROUTE_MAX];
    uint16_t input[HDA_ROUTE_MAX];
    unsigned count;
} hda_route_t;

/* Search upstream from the pin for the nearest converter (or for want, if
 * not 0). Node IDs are eight bits, but long connection entries may contain
 * larger values, which cannot be routed here. */
static int hda_find_output(volatile void *mmio, unsigned address, unsigned pin,
                           unsigned first, unsigned end, uint32_t pin_caps,
                           unsigned want, unsigned *converter, hda_route_t *route) {
    uint16_t distance[256] = {0};
    uint8_t queue[256], parent[256], selected[256];
    uint16_t input[256];
    route->count = 0;
    unsigned head = 0, tail = 0;
    distance[pin] = 1;
    queue[tail++] = (uint8_t)pin;
    while(head < tail) {
        unsigned node = queue[head++];
        uint32_t caps;
        if(hda_parameter(mmio, address, node, HDA_PARAM_WIDGET_CAPS, &caps) < 0)
            return -1;
        unsigned type = (caps >> 20) & 0xfU;
        if(type == HDA_WIDGET_OUTPUT && (!want || node == want) &&
           ((caps ^ pin_caps) & HDA_WIDGET_DIGITAL) == 0) {
            unsigned count = distance[node];
            if(count > HDA_ROUTE_MAX)
                return 0;
            *converter = node;
            route->count = count;
            for(unsigned i = count; i-- > 0;) {
                route->nodes[i] = (uint8_t)node;
                if(i > 0) {
                    unsigned downstream = parent[node];
                    if(selected[node] && input[node] > 0xffU)
                        return 0;
                    route->input[i - 1] = input[node];
                    route->select[i - 1] = selected[node];
                    node = downstream;
                }
            }
            return 1;
        }
        if(node != pin && type != HDA_WIDGET_MIXER && type != HDA_WIDGET_SELECTOR)
            continue;
        if(!(caps & HDA_WIDGET_HAS_LIST))
            continue;

        uint32_t length;
        if(hda_parameter(mmio, address, node, HDA_PARAM_CONNECTIONS, &length) < 0)
            return -1;
        unsigned width = (length & 0x80U) ? 16 : 8;
        unsigned range_bit = 1U << (width - 1);
        unsigned count = length & 0x7fU;
        uint32_t entries = 0;
        unsigned previous = 0, expanded = 0;
        for(unsigned index = 0; index < count; index++) {
            if(index % (32 / width) == 0 &&
               hda_command(mmio, address, node, HDA_GET_CONNECTION_LIST, index, &entries) < 0)
                return -1;
            unsigned entry = entries & ((range_bit << 1) - 1);
            entries >>= width;
            unsigned last = entry & (range_bit - 1);
            unsigned start = last;
            if(entry & range_bit) {
                if(index == 0 || last <= previous)
                    return -1;
                start = previous + 1;
            }
            previous = last;
            unsigned candidate = start < first ? first : start;
            for(unsigned next = candidate; next <= last && next < end; next++) {
                if(distance[next] == 0) {
                    distance[next] = distance[node] + 1;
                    parent[next] = (uint8_t)node;
                    input[next] = (uint16_t)(expanded + next - start);
                    /* Mixers combine their inputs and have no selector. */
                    selected[next] = !(type == HDA_WIDGET_MIXER || (count == 1 && start == last));
                    queue[tail++] = (uint8_t)next;
                }
            }
            expanded += last - start + 1;
        }
    }
    return 0;
}

static int hda_write_verified(volatile void *mmio, unsigned address, unsigned node,
                              unsigned set, unsigned get, unsigned value) {
    uint32_t result;
    if(hda_command(mmio, address, node, set, value, &result) < 0 ||
       hda_command(mmio, address, node, get, 0, &result) < 0)
        return -1;
    return (result & 0xffU) == value ? 0 : -1;
}

/* Kinds of output pins, in order of preference for the primary output. */
#define HDA_OUT_LINE    1
#define HDA_OUT_HP      2
#define HDA_OUT_SPEAKER 3
#define HDA_OUTPUTS_MAX 4

typedef struct {
    uint8_t pin, kind;
    uint32_t pin_caps;
    hda_route_t route;
} hda_output_t;

/* Default configuration: device 0 line out, 1 speaker, 2 headphone; anything
 * else (mic, S/PDIF...) is not driven as an analog output. */
static unsigned hda_output_kind(uint32_t config) {
    switch((config >> 20) & 0xfU) {
    case 0: return HDA_OUT_LINE;
    case 1: return HDA_OUT_SPEAKER;
    case 2: return HDA_OUT_HP;
    default: return 0;
    }
}

static void hda_power_node(volatile void *mmio, unsigned address, unsigned node) {
    uint32_t state;
    hda_command(mmio, address, node, HDA_SET_POWER_STATE, 0, &state);
    /* The actual state (bits 7:4) follows the request within a few ms. */
    for(unsigned i = 0; i < 100; i++) {
        if(hda_command(mmio, address, node, HDA_GET_POWER_STATE, 0, &state) < 0 ||
           (state & 0xf0U) == 0)
            return;
        udelay(100);
    }
}

/* Unmute an amplifier at 0 dB (the caps offset) on both channels. */
static void hda_unmute(volatile void *mmio, unsigned address, unsigned node,
                       uint32_t amp_caps, unsigned direction, unsigned index) {
    unsigned steps = (amp_caps >> 8) & 0x7fU;
    unsigned gain = amp_caps & 0x7fU;
    if(gain > steps)
        gain = steps;
    uint32_t ignored;
    hda_verb(mmio, address, node,
             (HDA_SET_AMP_GAIN_MUTE << 16) | direction | HDA_AMP_SET_LEFT |
             HDA_AMP_SET_RIGHT | ((index & 0xfU) << 8) | gain, &ignored);
}

static void hda_route_power_amps(volatile void *mmio, unsigned address, unsigned group,
                                 const hda_route_t *route) {
    uint32_t group_out = 0, group_in = 0;
    hda_parameter(mmio, address, group, HDA_PARAM_OUTPUT_AMP_CAPS, &group_out);
    hda_parameter(mmio, address, group, HDA_PARAM_INPUT_AMP_CAPS, &group_in);
    for(unsigned i = route->count; i-- > 0;) {
        unsigned node = route->nodes[i];
        uint32_t caps, out = group_out, in = group_in;
        if(hda_parameter(mmio, address, node, HDA_PARAM_WIDGET_CAPS, &caps) < 0)
            continue;
        if(caps & HDA_WIDGET_POWER)
            hda_power_node(mmio, address, node);
        if(caps & HDA_WIDGET_AMP_OVERRIDE) {
            hda_parameter(mmio, address, node, HDA_PARAM_OUTPUT_AMP_CAPS, &out);
            hda_parameter(mmio, address, node, HDA_PARAM_INPUT_AMP_CAPS, &in);
        }
        if(caps & HDA_WIDGET_OUT_AMP)
            hda_unmute(mmio, address, node, out, HDA_AMP_SET_OUTPUT, 0);
        /* Only the input on the route: other mixer inputs (beep, loopback)
         * stay as they are. A pin's input amp belongs to its input side. */
        if((caps & HDA_WIDGET_IN_AMP) && i > 0 && i + 1 < route->count && route->input[i] < 16)
            hda_unmute(mmio, address, node, in, HDA_AMP_SET_INPUT, route->input[i]);
    }
}

static int hda_route_select(volatile void *mmio, unsigned address, const hda_route_t *route) {
    for(unsigned i = 0; i + 1 < route->count; i++)
        if(route->select[i] &&
           hda_write_verified(mmio, address, route->nodes[i], HDA_SET_CONNECTION_SELECT,
                              HDA_GET_CONNECTION_SELECT, route->input[i]) < 0)
            return -1;
    return 0;
}

static int hda_pin_enable(volatile void *mmio, unsigned address, const hda_output_t *out, int on) {
    uint32_t control, value;
    if(hda_command(mmio, address, out->pin, HDA_GET_PIN_CONTROL, 0, &control) < 0)
        return -1;
    control &= 0xffU & ~(HDA_PIN_CONTROL_OUT | HDA_PIN_CONTROL_HP);
    if(on) {
        control |= HDA_PIN_CONTROL_OUT;
        if(out->kind == HDA_OUT_HP && (out->pin_caps & HDA_PIN_HP_DRIVE))
            control |= HDA_PIN_CONTROL_HP;
        /* Laptop speaker and headphone amplifiers are often powered by EAPD. */
        if((out->pin_caps & HDA_PIN_EAPD) &&
           hda_command(mmio, address, out->pin, HDA_GET_EAPD, 0, &value) == 0)
            hda_command(mmio, address, out->pin, HDA_SET_EAPD,
                        (value & 0xffU) | HDA_EAPD_ENABLE, &value);
    }
    return hda_write_verified(mmio, address, out->pin, HDA_SET_PIN_CONTROL,
                              HDA_GET_PIN_CONTROL, control);
}

/* A headphone jack that reports a plug mutes the speakers. */
static int hda_headphone_present(volatile void *mmio, unsigned address,
                                 const hda_output_t *outs, unsigned count) {
    for(unsigned i = 0; i < count; i++) {
        uint32_t sense;
        if(outs[i].kind != HDA_OUT_HP || !(outs[i].pin_caps & HDA_PIN_PRESENCE_DETECT))
            continue;
        if(outs[i].pin_caps & HDA_PIN_TRIGGER_REQUIRED) {
            hda_command(mmio, address, outs[i].pin, HDA_SET_PIN_SENSE, 0, &sense);
            udelay(200);
        }
        if(hda_command(mmio, address, outs[i].pin, HDA_GET_PIN_SENSE, 0, &sense) == 0 &&
           (sense & (1U << 31)))
            return 1;
    }
    return 0;
}

/* Power up the function group, then route, unmute and enable every output
 * pin. The first output is the primary one and must work. */
static int hda_prepare_outputs(volatile void *mmio, unsigned address, unsigned group,
                               const hda_output_t *outs, unsigned count) {
    hda_power_node(mmio, address, group);
    int headphone = hda_headphone_present(mmio, address, outs, count);
    int enabled = 0;
    for(unsigned i = 0; i < count; i++) {
        const hda_output_t *out = &outs[i];
        int on = !(headphone && out->kind == HDA_OUT_SPEAKER);
        if(on && hda_route_select(mmio, address, &out->route) < 0) {
            if(i == 0)
                return -1;
            on = 0;
        }
        if(on)
            hda_route_power_amps(mmio, address, group, &out->route);
        if(hda_pin_enable(mmio, address, out, on) < 0 && on) {
            if(i == 0)
                return -1;
            continue;
        }
        enabled += on;
    }
    return enabled ? 0 : -1;
}

#define HDA_STREAM_BASE      0x80U
#define HDA_STREAM_SIZE      0x20U
#define HDA_SD_CTL           0x00
#define HDA_SD_TAG           0x02
#define HDA_SD_STS           0x03
#define HDA_SD_LPIB          0x04
#define HDA_SD_CBL           0x08
#define HDA_SD_LVI           0x0c
#define HDA_SD_FMT           0x12
#define HDA_SD_BDPL          0x18
#define HDA_SD_BDPU          0x1c
#define HDA_SD_RESET         0x01
#define HDA_SD_RUN           0x02
#define HDA_SD_COMPLETE      0x04
#define HDA_SD_ERRORS        0x18
#define HDA_SET_FORMAT       0x200U
#define HDA_SET_STREAM       0x706U
#define HDA_TEST_FORMAT      0x0011U /* 48 kHz, stereo, signed 16-bit PCM. */
#define HDA_PCM_RATE_44100   (1U << 5)
#define HDA_PCM_RATE_48000   (1U << 6)
#define HDA_PCM_DEPTH_16     (1U << 17)
#define HDA_PCM_PERIOD       4096U
#define HDA_PCM_RING          (16U * HDA_PCM_PERIOD)
#define HDA_PCM_SILENCE_BYTES 16384U /* Let the codec drain buffered samples. */

typedef struct {
    uint64_t address;
    uint32_t length, flags;
} hda_buffer_descriptor_t;

static int hda_stream_control(volatile void *stream, uint8_t value) {
    mmio_write8(stream, HDA_SD_CTL, value);
    for(unsigned i = 0; i < 1000; i++) {
        if((mmio_read8(stream, HDA_SD_CTL) & (HDA_SD_RUN | HDA_SD_RESET)) == value)
            return 0;
        udelay(10);
    }
    return -1;
}

static int hda_pcm_supported(pci_dev_t *dev, volatile void *mmio, unsigned address,
                             unsigned group, unsigned converter, uint32_t *rates) {
    unsigned gcap = mmio_read16(mmio, HDA_GCAP);
    unsigned offset = HDA_STREAM_BASE + ((gcap >> 8) & 0xfU) * HDA_STREAM_SIZE;
    if(!(gcap & 0xf000U) || dev->bar[0].size < offset + HDA_STREAM_SIZE)
        return 0;

    uint32_t caps, pcm, formats;
    if(hda_parameter(mmio, address, converter, HDA_PARAM_WIDGET_CAPS, &caps) < 0 ||
       !(caps & 1U))
        return 0;
    unsigned format_node = (caps & (1U << 4)) ? converter : group;
    if(hda_parameter(mmio, address, format_node, 0x0a, &pcm) < 0 ||
       hda_parameter(mmio, address, format_node, 0x0b, &formats) < 0 ||
       !(pcm & (HDA_PCM_RATE_44100 | HDA_PCM_RATE_48000)) ||
       !(pcm & HDA_PCM_DEPTH_16) || !(formats & 1U))
        return 0;

    if(rates)
        *rates = pcm;
    return 1;
}

typedef struct {
    pci_dev_t *dev;
    volatile void *mmio;
    unsigned address, group, converter;
    uint32_t rates;
    hda_output_t outputs[HDA_OUTPUTS_MAX]; /* [0] = primary */
    unsigned output_count;
    int fault;
} hda_pcm_device_t;

static hda_pcm_device_t pcm_device;
static mutex_t pcm_lock = MUTEX_INIT;

static volatile void *hda_output_stream(volatile void *mmio) {
    unsigned inputs = (mmio_read16(mmio, HDA_GCAP) >> 8) & 0xfU;
    return (volatile uint8_t *)mmio + HDA_STREAM_BASE + inputs * HDA_STREAM_SIZE;
}

static int hda_program_dma(pci_dev_t *dev, volatile void *mmio, unsigned address,
                           unsigned converter, uint16_t format, dma_addr_t bdl,
                           unsigned bytes, unsigned entries) {
    volatile void *stream = hda_output_stream(mmio);
    uint32_t response;
    if(hda_stream_control(stream, 0) < 0 ||
       hda_stream_control(stream, HDA_SD_RESET) < 0 ||
       hda_stream_control(stream, 0) < 0 ||
       hda_command(mmio, address, converter, HDA_SET_FORMAT, format, &response) < 0 ||
       hda_command(mmio, address, converter, HDA_SET_STREAM, 0x10, &response) < 0)
        return -EIO;

    mmio_write8(stream, HDA_SD_STS, HDA_SD_COMPLETE | HDA_SD_ERRORS);
    mmio_write8(stream, HDA_SD_TAG, 0x10);
    mmio_write32(stream, HDA_SD_CBL, bytes);
    mmio_write16(stream, HDA_SD_LVI, entries - 1);
    mmio_write16(stream, HDA_SD_FMT, format);
    mmio_write32(stream, HDA_SD_BDPL, (uint32_t)bdl);
    mmio_write32(stream, HDA_SD_BDPU, (uint32_t)(bdl >> 32));
    dma_wmb();
    if(pci_enable_busmaster(dev) < 0 || hda_stream_control(stream, HDA_SD_RUN) < 0)
        return -EIO;
    return 0;
}

static int hda_stop_dma(pci_dev_t *dev, volatile void *mmio, unsigned address,
                        unsigned converter, int *fault) {
    volatile void *stream = hda_output_stream(mmio);
    int stopped = hda_stream_control(stream, 0);
    int master_disabled = pci_stop_dma_checked(dev);
    if(stopped < 0 || master_disabled < 0) {
        *fault = 1;
        printk(KERN_ERR "hda: cannot safely stop PCM DMA; retaining buffers\n");
        return -EIO;
    }
    mmio_write8(stream, HDA_SD_STS, HDA_SD_COMPLETE | HDA_SD_ERRORS);
    mmio_write8(stream, HDA_SD_TAG, 0);
    mmio_write32(stream, HDA_SD_BDPL, 0);
    mmio_write32(stream, HDA_SD_BDPU, 0);
    uint32_t response;
    return hda_command(mmio, address, converter, HDA_SET_STREAM, 0, &response);
}

static int hda_play_test_tone(pci_dev_t *dev, volatile void *mmio, unsigned address,
                        unsigned converter, unsigned bytes, int *fault) {
    unsigned gcap = mmio_read16(mmio, HDA_GCAP);
    volatile void *stream = hda_output_stream(mmio);
    dma_addr_t mask = (gcap & 1U) ? ~(dma_addr_t)0 : 0xffffffffU;
    dma_addr_t pcm_addr, bdl_addr;
    unsigned data_bytes = (bytes + 127U) & ~127U;
    unsigned dma_bytes = data_bytes + HDA_PCM_SILENCE_BYTES;
    int16_t *samples = pci_dma_alloc(dev,dma_bytes, mask, &pcm_addr);
    if(!samples)
        return -ENOMEM;
    const unsigned bdl_size = 2 * sizeof(hda_buffer_descriptor_t);
    hda_buffer_descriptor_t *bdl = pci_dma_alloc(dev,bdl_size, mask, &bdl_addr);
    int result = -EIO;
    if(!bdl) {
        result = -ENOMEM;
        goto free_samples;
    }

    /* Quiet 1 kHz triangle wave with a short fade at both ends. */
    const unsigned frames = bytes / PCM_FRAME_BYTES;
    for(unsigned i = 0; i < frames; i++) {
        unsigned phase = i % 48U;
        int wave = (int)(phase < 24U ? phase : 48U - phase) - 12;
        unsigned envelope = i < frames / 2 ? i : frames - 1 - i;
        if(envelope > 128)
            envelope = 128;
        samples[i * 2] = samples[i * 2 + 1] = wave * (int)envelope / 2;
    }
    memset((uint8_t *)samples + bytes, 0, dma_bytes - bytes);
    bdl[0] = (hda_buffer_descriptor_t){pcm_addr, data_bytes, 0};
    bdl[1] = (hda_buffer_descriptor_t){pcm_addr + data_bytes, HDA_PCM_SILENCE_BYTES, 1};
    if(hda_program_dma(dev, mmio, address, converter, HDA_TEST_FORMAT,
                       bdl_addr, dma_bytes, 2) == 0) {
        for(unsigned elapsed = 0; elapsed < 1000; elapsed++) {
            unsigned status = mmio_read8(stream, HDA_SD_STS);
            if(status & HDA_SD_ERRORS)
                break;
            if(status & HDA_SD_COMPLETE) {
                result = 0;
                break;
            }
            mdelay(1);
        }
    }

    if(hda_stop_dma(dev, mmio, address, converter, fault) < 0)
        result = -EIO;
    if(*fault)
        return -EIO;
    if(pci_dma_free(dev,bdl,bdl_size,bdl_addr)) { *fault=1; return -EIO; }
free_samples:
    if(pci_dma_free(dev,samples,dma_bytes,pcm_addr)) { *fault=1; return -EIO; }
    return result;
}

typedef struct {
    pcm_format_t format;
    uint8_t *ring;
    hda_buffer_descriptor_t *bdl;
    dma_addr_t ring_addr, bdl_addr;
    uint64_t played, written, cleared;
    uint64_t last_poll, last_progress;
    unsigned position;
    unsigned limit, underruns;  /* bytes that may be queued; PCM_GET_STATUS */
    int running, error;
    volatile int ready;         /* for poll, which cannot take pcm_lock */
    uint8_t staging[HDA_PCM_PERIOD];
} hda_pcm_stream_t;

static hda_pcm_stream_t *pcm_owner;
static pcm_volume_t pcm_volume = { PCM_VOLUME_MAX, 0 };     /* pcm_lock */
static mutex_t pcm_io_lock = MUTEX_INIT;
static waitq_t pcm_wake = WAITQ_INIT;
static sigsrc_t pcm_source = SIGSRC_INIT("pcm source");
#define HDA_RING_ENTRIES (HDA_PCM_RING / HDA_PCM_PERIOD)
#define HDA_QUEUE_MAX (HDA_PCM_RING - HDA_PCM_PERIOD)
#define HDA_QUEUE_MIN (3 * HDA_PCM_PERIOD)     /* a late write starts one period ahead */
#define HDA_RING_BDL_SIZE (HDA_RING_ENTRIES * sizeof(hda_buffer_descriptor_t))

/* Requires pcm_lock. */
static unsigned hda_queued(const hda_pcm_stream_t *s) {
    return s->written > s->played ? (unsigned)(s->written - s->played) : 0;
}

/* Requires pcm_lock. After anything that changes what hda_pcm_poll says. */
static void hda_update_ready(hda_pcm_stream_t *s) {
    int ready = !s->running || hda_queued(s) + HDA_PCM_PERIOD <= s->limit;
    if(ready == s->ready)
        return;
    s->ready = ready;
    if(ready)
        sigsrc_notify(&pcm_source, H_SIGNAL_WRITABLE);
}

/* Requires pcm_lock. The worker never takes pcm_io_lock. */
static void hda_ring_stop(hda_pcm_stream_t *s, int error) {
    hda_pcm_device_t *pcm = &pcm_device;
    if(s->running && hda_stop_dma(pcm->dev, pcm->mmio, pcm->address,
                                  pcm->converter, &pcm->fault) < 0)
        error = -EIO;
    if(s->ring && !pcm->fault) {
        if(pci_dma_free(pcm->dev,s->bdl,HDA_RING_BDL_SIZE,s->bdl_addr) ||
           pci_dma_free(pcm->dev,s->ring,HDA_PCM_RING,s->ring_addr)) {
            pcm->fault=1;
            error=-EIO;
        }
    }
    s->ring = NULL;
    s->running = 0;
    s->error = error;
    hda_update_ready(s);
    if(error)
        sigsrc_notify(&pcm_source, SIG_ANY);
    waitq_wake(&pcm_wake);
}

static int hda_ring_alloc(hda_pcm_stream_t *s) {
    hda_pcm_device_t *pcm = &pcm_device;
    dma_addr_t mask = (mmio_read16(pcm->mmio, HDA_GCAP) & 1U) ?
                      ~(dma_addr_t)0 : 0xffffffffU;
    s->ring = pci_dma_alloc(pcm->dev,HDA_PCM_RING, mask, &s->ring_addr);
    if(!s->ring)
        return -ENOMEM;
    s->bdl = pci_dma_alloc(pcm->dev,HDA_RING_BDL_SIZE, mask, &s->bdl_addr);
    if(!s->bdl) {
        if(pci_dma_free(pcm->dev,s->ring,HDA_PCM_RING,s->ring_addr)) pcm->fault=1;
        s->ring = NULL;
        return -ENOMEM;
    }
    memset(s->ring, 0, HDA_PCM_RING);
    for(unsigned i = 0; i < HDA_RING_ENTRIES; i++)
        s->bdl[i] = (hda_buffer_descriptor_t){
            s->ring_addr + i * HDA_PCM_PERIOD, HDA_PCM_PERIOD, 0
        };
    s->played = s->written = s->cleared = 0;
    s->position = 0;
    return 0;
}

static int hda_ring_start(hda_pcm_stream_t *s) {
    hda_pcm_device_t *pcm = &pcm_device;
    uint16_t format = (s->format.rate == 44100 ? 1U << 14 : 0) |
                      (1U << 4) | (s->format.channels - 1);
    /* Treat even a partially successful start as live until stopped. */
    s->running = 1;
    if(hda_program_dma(pcm->dev, pcm->mmio, pcm->address, pcm->converter,
                       format, s->bdl_addr, HDA_PCM_RING, HDA_RING_ENTRIES) < 0) {
        hda_ring_stop(s, -EIO);
        return -EIO;
    }
    s->last_poll = s->last_progress = clock_ns();
    hda_update_ready(s);
    waitq_wake(&pcm_wake);
    return 0;
}

static void hda_ring_update(hda_pcm_stream_t *s) {
    volatile void *stream = hda_output_stream(pcm_device.mmio);
    uint64_t now = clock_ns();
    unsigned position = mmio_read32(stream, HDA_SD_LPIB);
    /* A full revolution between polls would make the cursor ambiguous. */
    uint64_t revolution = (uint64_t)HDA_PCM_RING * NSEC_PER_SEC /
                          (s->format.rate * s->format.channels * 2U);
    if(position > HDA_PCM_RING || now - s->last_poll >= revolution ||
       (mmio_read8(stream, HDA_SD_STS) & HDA_SD_ERRORS)) {
        hda_ring_stop(s, -EIO);
        return;
    }
    s->last_poll = now;
    position %= HDA_PCM_RING;
    unsigned advance = (position + HDA_PCM_RING - s->position) % HDA_PCM_RING;
    if(advance) {
        s->played += advance;
        s->position = position;
        s->last_progress = now;
        /* Clear retired periods so an underrun plays silence once around. */
        while(s->cleared + HDA_PCM_PERIOD <= s->played) {
            memset(s->ring + s->cleared % HDA_PCM_RING, 0, HDA_PCM_PERIOD);
            s->cleared += HDA_PCM_PERIOD;
        }
        dma_wmb();
        hda_update_ready(s);
        waitq_wake(&pcm_wake);
    } else if(now - s->last_progress >= NSEC_PER_SEC) {
        hda_ring_stop(s, -EIO);
        return;
    }
    if(s->played >= s->written + HDA_PCM_SILENCE_BYTES)
        hda_ring_stop(s, 0);
}

static int hda_pcm_wait(uint32_t seq) {
    uint64_t flags = irq_save();
    waitq_reason("audio");
    int rc = waitq_sleep_seq(&pcm_wake, seq, 0);
    irq_restore(flags);
    return rc;
}

static void hda_pcm_worker(void) {
    for(;;) {
        uint32_t seq = waitq_seq(&pcm_wake);
        mutex_lock(&pcm_lock);
        if(pcm_owner && pcm_owner->running)
            hda_ring_update(pcm_owner);
        int active = pcm_owner && pcm_owner->running;
        mutex_unlock(&pcm_lock);
        if(active)
            sleep_ms(2);
        else
            hda_pcm_wait(seq);
    }
}

/* In software: not every codec has an amplifier with steps on the route.
 * The square of the volume is closer to how loud it sounds. */
static void hda_pcm_scale(int16_t *samples, unsigned count, pcm_volume_t v) {
    int32_t max = PCM_VOLUME_MAX * PCM_VOLUME_MAX;
    int32_t gain = v.muted ? 0 : (int32_t)(v.volume * v.volume);
    if(gain == max)
        return;
    for(unsigned i = 0; i < count; i++)
        samples[i] = (int16_t)(samples[i] * gain / max);
}

static int hda_volume_ioctl(uint64_t request, void *arg) {
    pcm_volume_t v;
    if(request == PCM_GET_VOLUME) {
        mutex_lock(&pcm_lock);
        v = pcm_volume;
        mutex_unlock(&pcm_lock);
        return copy_to_user(arg, &v, sizeof(v)) < 0 ? -EFAULT : 0;
    }
    if(copy_from_user(&v, arg, sizeof(v)) < 0)
        return -EFAULT;
    if(v.volume > PCM_VOLUME_MAX || v.muted > 1)
        return -EINVAL;
    mutex_lock(&pcm_lock);
    pcm_volume = v;
    mutex_unlock(&pcm_lock);
    return 0;
}

static int hda_pcm_open(vfile_t *file) {
    static int worker_started;
    if((file->mode & (VFS_READ | VFS_WRITE)) == VFS_READ) {
        file->priv = NULL;      /* no stream: the volume only */
        return 0;
    }
    if(!(file->mode & VFS_WRITE) || (file->mode & VFS_READ))
        return -EACCES;
    mutex_lock(&pcm_lock);
    int rc = -EBUSY;
    if(!pcm_owner) {
        rc = -EIO;
        if(!pcm_device.fault) {
            if(!worker_started)
                worker_started = start_kernel_proc("hda-pcm", hda_pcm_worker) > 0;
            rc = -ENOMEM;
            if(worker_started) {
                hda_pcm_stream_t *s = kmalloc(sizeof(*s));
                if(s) {
                    memset(s, 0, sizeof(*s));
                    s->format = (pcm_format_t){48000, 2};
                    s->limit = HDA_QUEUE_MAX;
                    s->ready = 1;
                    file->priv = pcm_owner = s;
                    rc = 0;
                }
            }
        }
    }
    mutex_unlock(&pcm_lock);
    return rc;
}

static void hda_pcm_close(vfile_t *file) {
    mutex_lock(&pcm_lock);
    hda_pcm_stream_t *s = file->priv;
    if(s) {
        hda_ring_stop(s, 0);
        pcm_owner = NULL;
        kfree(s);
    }
    mutex_unlock(&pcm_lock);
}

static int hda_pcm_drain(vfile_t *file) {
    hda_pcm_stream_t *s = file->priv;
    mutex_lock(&pcm_lock);
    int rc = s->error;
    if(s->ring && (file->mode & VFS_NONBLOCK))
        rc = -EAGAIN;
    else if(rc == 0 && s->ring && !s->running)
        rc = hda_ring_start(s);
    while(rc == 0 && s->running) {
        uint32_t seq = waitq_seq(&pcm_wake);
        mutex_unlock(&pcm_lock);
        int interrupted = hda_pcm_wait(seq) < 0;
        mutex_lock(&pcm_lock);
        rc = interrupted ? -EINTR : s->error;
    }
    mutex_unlock(&pcm_lock);
    return rc;
}

static int hda_buffer_ioctl(hda_pcm_stream_t *s, uint64_t request, void *arg) {
    unsigned frame = 2U * s->format.channels;
    if(request == PCM_GET_STATUS) {
        mutex_lock(&pcm_lock);
        pcm_status_t status = { hda_queued(s) / frame, s->underruns };
        int rc = s->error;
        mutex_unlock(&pcm_lock);
        if(rc < 0)
            return rc;
        return copy_to_user(arg, &status, sizeof(status)) < 0 ? -EFAULT : 0;
    }
    uint32_t frames;
    if(copy_from_user(&frames, arg, sizeof(frames)) < 0)
        return -EFAULT;
    if(frames > HDA_QUEUE_MAX / frame)
        frames = HDA_QUEUE_MAX / frame;
    mutex_lock(&pcm_lock);
    s->limit = frames * frame < HDA_QUEUE_MIN ? HDA_QUEUE_MIN : frames * frame;
    hda_update_ready(s);
    mutex_unlock(&pcm_lock);
    waitq_wake(&pcm_wake);
    return 0;
}

static sigsrc_t *hda_pcm_source(vfile_t *file) {
    (void) file;
    return &pcm_source;
}

static int hda_pcm_poll(vfile_t *file) {
    const hda_pcm_stream_t *s = file->priv;
    if(!s)
        return 0;
    return (s->ready ? POLLOUT : 0) | (s->error ? POLLERR : 0);
}

static int hda_pcm_ioctl(vfile_t *file, uint64_t request, void *arg) {
    hda_pcm_stream_t *s = file->priv;
    if(request == PCM_GET_VOLUME || request == PCM_SET_VOLUME)
        return hda_volume_ioctl(request, arg);
    if(!s)
        return -EBADF;
    if(request == PCM_DRAIN) {
        mutex_lock(&pcm_io_lock);
        int rc = hda_pcm_drain(file);
        mutex_unlock(&pcm_io_lock);
        return rc;
    }
    if(request == PCM_SET_BUFFER || request == PCM_GET_STATUS)
        return hda_buffer_ioctl(s, request, arg);
    if(request != PCM_SET_FORMAT)
        return -ENOTTY;
    pcm_format_t format;
    if(copy_from_user(&format, arg, sizeof(format)) < 0)
        return -EFAULT;
    if((format.rate != 44100 && format.rate != 48000) ||
       (format.channels != 1 && format.channels != 2))
        return -EINVAL;
    if(!(pcm_device.rates & (format.rate == 44100 ?
                             HDA_PCM_RATE_44100 : HDA_PCM_RATE_48000)))
        return -ENOTSUP;
    mutex_lock(&pcm_io_lock);
    mutex_lock(&pcm_lock);
    int rc = s->ring ? -EBUSY : s->error;
    if(rc == 0)
        s->format = format;
    mutex_unlock(&pcm_lock);
    mutex_unlock(&pcm_io_lock);
    return rc;
}

static int64_t hda_pcm_write(vfile_t *file, const void *buf, uint64_t off, uint64_t size) {
    (void)off;
    hda_pcm_stream_t *s = file->priv;
    if(size == 0)
        return 0;
    mutex_lock(&pcm_io_lock);
    unsigned frame = 2U * s->format.channels;
    int rc = 0;
    uint64_t total = 0;
    if(size % frame) {
        rc = -EINVAL;
        goto done;
    }
    int staged = 0;
    while(total < size) {
        unsigned chunk = size - total > HDA_PCM_PERIOD ? HDA_PCM_PERIOD : (unsigned)(size - total);
        if(!staged)
            memcpy(s->staging, (const uint8_t *)buf + total, chunk);
        staged = 1;

        mutex_lock(&pcm_lock);
        rc = s->error;
        if(rc == 0 && !s->ring) {
            hda_pcm_device_t *pcm = &pcm_device;
            /* Prepared for every stream: the headphone jack may have changed. */
            rc = hda_prepare_outputs(pcm->mmio, pcm->address, pcm->group,
                                     pcm->outputs, pcm->output_count) == 0 ?
                 hda_ring_alloc(s) : -EIO;
        }
        if(rc < 0) {
            mutex_unlock(&pcm_lock);
            break;
        }

        /* Keep clear of the period the controller can already have fetched. */
        uint64_t cursor = s->written;
        if(s->running && cursor < s->played + HDA_PCM_PERIOD)
            cursor = (s->played + HDA_PCM_PERIOD + frame - 1) & ~(uint64_t)(frame - 1);
        uint64_t limit = s->cleared + HDA_PCM_RING - HDA_PCM_PERIOD;
        int full = cursor + chunk > limit || cursor + chunk > s->played + s->limit;
        /* A small limit that is full before the start threshold */
        if(full && !s->running && s->written) {
            rc = hda_ring_start(s);
            mutex_unlock(&pcm_lock);
            if(rc < 0)
                break;
            continue;
        }
        if(full) {
            uint32_t seq = waitq_seq(&pcm_wake);
            mutex_unlock(&pcm_lock);
            if(file->mode & VFS_NONBLOCK) {
                rc = -EAGAIN;
                break;
            }
            if(hda_pcm_wait(seq) < 0) {
                rc = -EINTR;
                break;
            }
            continue;
        }
        hda_pcm_scale((int16_t *)s->staging, chunk / 2, pcm_volume);
        unsigned offset = cursor % HDA_PCM_RING;
        unsigned first = HDA_PCM_RING - offset;
        if(first > chunk)
            first = chunk;
        memcpy(s->ring + offset, s->staging, first);
        if(first < chunk)
            memcpy(s->ring, s->staging + first, chunk - first);
        dma_wmb();
        if(cursor != s->written)
            s->underruns++;
        s->written = cursor + chunk;
        hda_update_ready(s);
        if(!s->running && s->written >= 4 * HDA_PCM_PERIOD)
            rc = hda_ring_start(s);
        mutex_unlock(&pcm_lock);
        if(rc < 0)
            break;
        total += chunk;
        staged = 0;
    }
done:
    mutex_unlock(&pcm_io_lock);
    return total ? (int64_t)total : rc;
}

static const file_ops_t hda_pcm_ops = {
    .open = hda_pcm_open, .close = hda_pcm_close, .ioctl = hda_pcm_ioctl,
    .write = hda_pcm_write, .poll = hda_pcm_poll, .source = hda_pcm_source, .stream = 1,
};

static int hda_route_conflicts(const hda_route_t *route, const hda_output_t *outs, unsigned count) {
    for(unsigned i = 0; i + 1 < route->count; i++) {
        if(!route->select[i])
            continue;
        for(unsigned k = 0; k < count; k++) {
            const hda_route_t *other = &outs[k].route;
            for(unsigned j = 0; j + 1 < other->count; j++)
                if(other->nodes[j] == route->nodes[i] && other->select[j] &&
                   other->input[j] != route->input[i])
                    return 1;
        }
    }
    return 0;
}

/* Use the best pin (speaker, else headphone, else line out) and its
 * converter for /dev/pcm0, and play the same converter on the other output
 * pins that can reach it, so sound comes out wherever the user listens. */
static void hda_choose_pcm(pci_dev_t *dev, volatile void *mmio, unsigned address, unsigned group,
                           unsigned first, unsigned end, const hda_output_t *found,
                           const unsigned *converters, unsigned count, int *prepare, int test_pcm) {
    unsigned best = 0;
    for(unsigned i = 1; i < count; i++)
        if(found[i].kind > found[best].kind)
            best = i;
    uint32_t rates;
    unsigned converter = converters[best];
    if(!hda_pcm_supported(dev, mmio, address, group, converter, &rates))
        return;

    hda_pcm_device_t pcm = {
        .dev = dev, .mmio = mmio, .address = address, .group = group,
        .converter = converter, .rates = rates,
    };
    pcm.outputs[pcm.output_count++] = found[best];
    for(unsigned i = 0; i < count && pcm.output_count < HDA_OUTPUTS_MAX; i++) {
        if(i == best)
            continue;
        hda_output_t out = found[i];
        unsigned ignored;
        uint32_t caps;
        if(hda_parameter(mmio, address, out.pin, HDA_PARAM_WIDGET_CAPS, &caps) < 0 ||
           hda_find_output(mmio, address, out.pin, first, end, caps, converter,
                           &ignored, &out.route) <= 0 ||
           hda_route_conflicts(&out.route, pcm.outputs, pcm.output_count))
            continue;
        pcm.outputs[pcm.output_count++] = out;
    }
    pcm_device = pcm;
    for(unsigned i = 0; i < pcm.output_count; i++)
        printk(KERN_INFO "hda: codec %u /dev/pcm0 pin 0x%02x (%s) <- converter 0x%02x\n",
               address, pcm.outputs[i].pin,
               pcm.outputs[i].kind == HDA_OUT_SPEAKER ? "speaker" :
               pcm.outputs[i].kind == HDA_OUT_HP ? "headphone" : "line out", converter);

    if(!*prepare)
        return;
    *prepare = 0;
    if(hda_prepare_outputs(mmio, address, group, pcm.outputs, pcm.output_count) < 0) {
        printk(KERN_WARNING "hda: codec %u could not configure output pin 0x%02x\n",
               address, pcm.outputs[0].pin);
        return;
    }
    printk(KERN_INFO "hda: codec %u output pin 0x%02x enabled, converter 0x%02x selected\n",
           address, pcm.outputs[0].pin, converter);
    if(test_pcm) {
        int fault = 0;
        int rc = hda_play_test_tone(dev, mmio, address, converter, 32768U, &fault);
        if(fault)
            pcm_device.fault = 1;
        if(rc == 0)
            printk(KERN_INFO "hda: PCM test completed\n");
        else
            printk(KERN_WARNING "hda: PCM test failed\n");
    }
}

static int hda_discover_outputs(pci_dev_t *dev, volatile void *mmio, unsigned address, int *prepare, int test_pcm) {
    unsigned first_group, group_end;
    if(hda_child_nodes(mmio, address, 0, &first_group, &group_end) < 0)
        return -1;

    for(unsigned group = first_group; group < group_end; group++) {
        uint32_t type;
        if(hda_parameter(mmio, address, group, HDA_PARAM_FUNCTION_TYPE, &type) < 0)
            return -1;
        if((type & 0xffU) != HDA_AUDIO_FUNCTION)
            continue;

        unsigned first_node, node_end;
        if(hda_child_nodes(mmio, address, group, &first_node, &node_end) < 0)
            return -1;
        hda_output_t found[HDA_OUTPUTS_MAX];
        unsigned converters[HDA_OUTPUTS_MAX], found_count = 0;
        for(unsigned node = first_node; node < node_end; node++) {
            uint32_t caps;
            if(hda_parameter(mmio, address, node, HDA_PARAM_WIDGET_CAPS, &caps) < 0)
                return -1;
            unsigned widget_type = (caps >> 20) & 0xfU;
            if(widget_type == HDA_WIDGET_OUTPUT) {
                printk(KERN_INFO "hda: codec %u group %u node 0x%02x output converter (%s)\n",
                       address, group, node, (caps & (1U << 9)) ? "digital" : "analog");
            } else if(widget_type == HDA_WIDGET_PIN) {
                uint32_t pin_caps, config;
                if(hda_parameter(mmio, address, node, HDA_PARAM_PIN_CAPS, &pin_caps) < 0)
                    return -1;
                if(!(pin_caps & HDA_PIN_OUTPUT_CAPABLE))
                    continue;
                if(hda_command(mmio, address, node, HDA_GET_CONFIG_DEFAULT, 0, &config) < 0)
                    return -1;
                /* Port connectivity 01 means the pin has no physical connection. */
                if((config >> 30) == 1U)
                    continue;
                unsigned converter;
                hda_route_t path;
                int route = hda_find_output(mmio, address, node, first_node, node_end,
                                            caps, 0, &converter, &path);
                if(route < 0)
                    return -1;
                if(route > 0)
                    printk(KERN_INFO "hda: codec %u group %u output pin 0x%02x <- converter 0x%02x (%u links, config=0x%08x)\n",
                           address, group, node, converter, path.count - 1, config);
                else
                    printk(KERN_INFO "hda: codec %u group %u output pin 0x%02x has no supported converter route\n",
                           address, group, node);
                unsigned kind = hda_output_kind(config);
                if(route == 0 || (caps & HDA_WIDGET_DIGITAL) || !kind ||
                   found_count == HDA_OUTPUTS_MAX)
                    continue;
                converters[found_count] = converter;
                found[found_count++] = (hda_output_t){
                    .pin = (uint8_t)node, .kind = (uint8_t)kind,
                    .pin_caps = pin_caps, .route = path,
                };
            }
        }
        if(found_count && !pcm_device.dev)
            hda_choose_pcm(dev, mmio, address, group, first_node, node_end,
                           found, converters, found_count, prepare, test_pcm);
    }
    return 0;
}

static int hda_probe(pci_dev_t *dev, const pci_id_t *id) {
    (void)id;
    const pci_bar_t *bar = &dev->bar[0];
    const char *failure = "BAR0 unavailable";
    if((bar->type != PCI_BAR_MEM32 && bar->type != PCI_BAR_MEM64) ||
       !bar->addr || bar->size < HDA_BAR_MIN)
        goto fail;
    failure = "cannot enter D0";
    if(hda_power_up(dev) < 0)
        goto fail;
    hda_pci_setup(dev);
    failure = "cannot disable PCI bus mastering";
    if(pci_disable_busmaster(dev) < 0)
        goto fail;
    failure = "cannot map BAR0";
    volatile void *mmio = pci_map_bar(dev, 0, 0);
    if(!mmio)
        goto fail;
    failure = "invalid HD Audio version";
    unsigned major = mmio_read8(mmio, HDA_VMAJ);
    unsigned minor = mmio_read8(mmio, HDA_VMIN);
    if(major != 1 || minor == 0xffU)
        goto fail;
    failure = "link reset timed out";
    if(hda_reset(mmio) < 0)
        goto fail;
    failure = "DMA backend preparation failed";
    if(pci_dma_prepare(dev)) goto fail;

    unsigned capabilities = mmio_read16(mmio, HDA_GCAP);
    unsigned codecs = mmio_read16(mmio, HDA_STATESTS) & HDA_CODEC_MASK;
    unsigned identified = 0;
    char route_arg[8];
    int test_pcm = cmdline_get("hda_test_tone", route_arg, sizeof(route_arg));
    int prepare = test_pcm || cmdline_get("hda_route", route_arg, sizeof(route_arg));
    for(unsigned address = 0; address < 15; address++) {
        if(!(codecs & (1U << address)))
            continue;
        uint32_t codec_id;
        if(hda_parameter(mmio, address, 0, HDA_PARAM_VENDOR_ID, &codec_id) < 0 ||
           (codec_id >> 16) == 0 || (codec_id >> 16) == 0xffffU) {
            printk(KERN_WARNING "hda: %04x:%02x:%02x.%x codec %u did not return a valid ID\n",
                   dev->segment, dev->bus, dev->dev, dev->func, address);
            continue;
        }
        identified++;
        printk(KERN_INFO "hda: %04x:%02x:%02x.%x codec %u %04x:%04x\n",
               dev->segment, dev->bus, dev->dev, dev->func,
               address, codec_id >> 16, codec_id & 0xffffU);
        if(hda_discover_outputs(dev, mmio, address, &prepare, test_pcm) < 0)
            printk(KERN_WARNING "hda: %04x:%02x:%02x.%x codec %u topology incomplete\n",
                   dev->segment, dev->bus, dev->dev, dev->func, address);
    }
    mmio_write16(mmio, HDA_STATESTS, codecs);
    printk(KERN_INFO "hda: %04x:%02x:%02x.%x [%04x:%04x] ready, HDA %u.%u, "
           "streams in=%u out=%u bidi=%u, codec mask=0x%04x, identified=%u\n",
           dev->segment, dev->bus, dev->dev, dev->func, dev->vendor, dev->device,
           major, minor, (capabilities >> 8) & 0xfU, (capabilities >> 12) & 0xfU,
           (capabilities >> 3) & 0x1fU, codecs, identified);
    return 0;

fail:
    printk(KERN_WARNING "hda: %04x:%02x:%02x.%x [%04x:%04x] probe failed: %s\n",
           dev->segment, dev->bus, dev->dev, dev->func, dev->vendor, dev->device, failure);
    return -1;
}

static const pci_id_t hda_ids[] = {
    {PCI_ANY_ID, PCI_ANY_ID, 0x04, 0x03, PCI_ANY_CLASS, 1},
    PCI_ID_END,
};

static pci_driver_t hda_driver = {
    .name = "hda",
    .ids = hda_ids,
    .probe = hda_probe,
};

void intel_hda_init(void) {
    int probed = pci_register_driver(&hda_driver);
    if(!probed)
        printk(KERN_WARNING "hda: no controller probe succeeded for PCI class 04:03\n");
    if(!pcm_device.dev) {
        printk(KERN_WARNING "hda: no supported analog PCM output; /dev/pcm0 unavailable\n");
    } else if(!pcm_device.fault &&
              devfs_register("pcm0", &hda_pcm_ops, 0, &pcm_device) < 0) {
        printk(KERN_WARNING "hda: could not register /dev/pcm0\n");
    }
}
