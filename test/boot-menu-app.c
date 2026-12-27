/*
 * The other operating system of boot-menu-test.py: an EFI program that tells how the boot
 * menu started it. As \kernel.efi it also reads its initrd like the EFI stub of Linux, makes
 * the boot entries an installed Fedora and Windows would have, and restarts.
 */
#include <stddef.h>
#include <stdint.h>

#define EFIAPI __attribute__((ms_abi))
#define EFI_ABORTED (1ULL << 63 | 21)

typedef uint64_t status_t;
typedef struct { uint32_t a; uint16_t b, c; uint8_t d[8]; } guid_t;
typedef struct { uint8_t type, subtype, length[2]; } node_t;

typedef struct text_output {
    void *reset;
    status_t (EFIAPI *output_string)(struct text_output *self, const uint16_t *text);
} text_output_t;

/* Only the calls used here have a type */
typedef struct {
    uint8_t header[24];
    void *before_get[6];
    status_t (EFIAPI *get_variable)(const uint16_t *name, const guid_t *vendor, uint32_t *attributes, size_t *size, void *data);
    void *get_next;
    status_t (EFIAPI *set_variable)(const uint16_t *name, const guid_t *vendor, uint32_t attributes, size_t size, const void *data);
    void *get_high_count;
    void (EFIAPI *reset)(int type, status_t status, size_t size, void *data);
} runtime_t;

typedef struct {
    uint8_t header[24];
    void *before_handle[16];
    status_t (EFIAPI *handle_protocol)(void *handle, const guid_t *protocol, void **interface);
    void *before_locate[3];
    status_t (EFIAPI *locate_device_path)(const guid_t *protocol, const void **path, void **handle);
} boot_t;

typedef struct {
    uint8_t header[24];
    void *vendor;
    uint64_t revision;
    void *in_handle, *in, *out_handle;
    text_output_t *out;
    void *err_handle, *err;
    runtime_t *runtime;
    boot_t *boot;
} system_t;

typedef struct {
    uint32_t revision;
    void *parent, *system, *device;
    const node_t *path;
    void *reserved;
    uint32_t options_size;
    const uint16_t *options;
} loaded_image_t;

typedef struct load_file {
    status_t (EFIAPI *load)(struct load_file *self, const void *path, uint8_t boot_policy, size_t *size, void *buffer);
} load_file_t;

static const guid_t loaded_image_guid = { 0x5b1b31a1, 0x9562, 0x11d2, { 0x8e, 0x3f, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const guid_t device_path_guid = { 0x09576e91, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const guid_t load_file2_guid = { 0x4006c0c1, 0xfcb3, 0x403e, { 0x99, 0x6d, 0x4a, 0x6c, 0x87, 0x24, 0xe0, 0x6d } };
static const guid_t global_guid = { 0x8be4df61, 0x93ca, 0x11d2, { 0xaa, 0x0d, 0, 0xe0, 0x98, 0x03, 0x2b, 0x8c } };
static const struct { node_t node; guid_t vendor; node_t end; } initrd_path = {
    { 4, 3, { 20, 0 } }, { 0x5568e427, 0x68fc, 0x4f3d, { 0xac, 0x74, 0xca, 0x55, 0x52, 0x31, 0xcc, 0x68 } }, { 0x7f, 0xff, { 4, 0 } }
};

static system_t *sys;

void *memcpy(void *to, const void *from, size_t size) {
    for(size_t i = 0; i < size; i++) {
        ((uint8_t *)to)[i] = ((const uint8_t *)from)[i];
    }
    return to;
}

/* One line in one call: the serial console puts its escape sequences between calls */
static uint16_t line[512];
static size_t used;

static void add(const void *text, size_t count, int wide) {
    for(size_t i = 0; i < count && used < 500; i++) {
        uint16_t c = wide ? ((const uint16_t *)text)[i] : ((const uint8_t *)text)[i];
        if(!c) {
            break;
        }
        line[used++] = c;
    }
}

/* What an installer writes: the partition without the way to its drive, and the file */
static void register_system(const uint16_t *variable, const uint16_t *title, const node_t *device, const uint16_t *file, const char *data) {
    static uint8_t option[512];
    size_t size = 6;
    size_t begin;
    option[0] = 1;      /* active */
    do {
        memcpy(option + size, title, 2);
        size += 2;
    } while(*title++);
    begin = size;
    while(device->type != 0x7f) {
        size_t length = device->length[0] | device->length[1] << 8;
        if(device->type == 4 && device->subtype == 1) {
            memcpy(option + size, device, length);
            size += length;
        }
        device = (const node_t *)((const uint8_t *)device + length);
    }
    node_t *node = (node_t *)(option + size);
    size += 4;
    do {
        memcpy(option + size, file, 2);
        size += 2;
    } while(*file++);
    *node = (node_t){ 4, 4, { (uint8_t)(option + size - (uint8_t *)node), 0 } };
    memcpy(option + size, &initrd_path.end, 4);
    size += 4;
    option[4] = (uint8_t)(size - begin);
    while(*data) {
        option[size++] = *data++;
    }
    sys->runtime->set_variable(variable, &global_guid, 7, size, option);
}

status_t EFIAPI efi_main(void *image, system_t *system) {
    loaded_image_t *loaded;
    const void *path = &initrd_path;
    const node_t *device;
    void *handle;
    load_file_t *loader;
    uint16_t number = 0, order[32];
    size_t size = 2;
    sys = system;
    sys->boot->handle_protocol(image, &loaded_image_guid, (void **)&loaded);
    add("OTHER ", 6, 0);
    const uint16_t *file = (const uint16_t *)(loaded->path + 1);
    add(file, 100, 1);
    add(" options=", 9, 0);
    /* Text of a command line, or the bytes of a boot entry */
    int wide = loaded->options_size > 1 && !(loaded->options[0] >> 8);
    add(loaded->options, wide ? loaded->options_size / 2 : loaded->options_size, wide);
    add(" initrd=", 8, 0);
    if(!sys->boot->locate_device_path(&load_file2_guid, &path, &handle)) {
        static uint8_t initrd[64];
        size_t length = 0;
        sys->boot->handle_protocol(handle, &load_file2_guid, (void **)&loader);
        loader->load(loader, path, 0, &length, 0);
        if(length <= sizeof(initrd) && !loader->load(loader, path, 0, &length, initrd)) {
            /* Show what fills the files up to 4 bytes */
            for(size_t i = 0; i < length; i++) {
                initrd[i] = initrd[i] ? initrd[i] : '.';
            }
            add(initrd, length, 0);
        }
    }
    /* The loader wants to be started next time again */
    size = 2;
    if(!sys->runtime->get_variable(u"BootNext", &global_guid, 0, &size, &number)) {
        add(number == 0x44 ? " next=menu" : " next=other", 11, 0);
    }
    size = 2;
    /* What the firmware started itself: the menu or, after BootNext, this program */
    sys->runtime->get_variable(u"BootCurrent", &global_guid, 0, &size, &number);
    add(number == 0x42 ? " by firmware" : " by menu", 12, 0);
    add(".\r\n", 3, 0);
    line[used] = 0;
    sys->out->output_string(sys->out, line);
    if(file[1] != 'k') {
        return EFI_ABORTED;
    }
    sys->boot->handle_protocol(loaded->device, &device_path_guid, (void **)&device);
    register_system(u"Boot0042", u"Windows Boot Manager", device, u"\\EFI\\Microsoft\\Boot\\bootmgfw.efi", "WINDOWS");
    register_system(u"Boot0043", u"Fedora", device, u"\\EFI\\fedora\\shimx64.efi", "");
    register_system(u"Boot0044", u"MyOS boot menu", device, u"\\EFI\\MyOS\\MYOSX64.EFI", "");
    size = sizeof(order) - 6;
    if(sys->runtime->get_variable(u"BootOrder", &global_guid, 0, &size, order)) {
        size = 0;
    }
    order[size / 2] = 0x43;
    order[size / 2 + 1] = 0x42;
    order[size / 2 + 2] = 0x44;
    sys->runtime->set_variable(u"BootOrder", &global_guid, 7, size + 6, order);
    number = 0x44;
    sys->runtime->set_variable(u"BootNext", &global_guid, 7, 2, &number);
    sys->runtime->reset(0, 0, 0, 0);
    return 0;
}
