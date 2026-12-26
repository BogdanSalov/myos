/*
 * libsys: devices for drivers in user space (libsys/device.h)
 */

#include "sys.h"

mx_status_t mx_device_enum(uint32_t index, mx_device_info_t *out) {
    return mx_st(mx_syscall2(MX_SYS_DEVICE_ENUM, index, out));
}

mx_status_t mx_device_open(uint32_t index, uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall2(MX_SYS_DEVICE_OPEN, index, options), out);
}

mx_status_t mx_device_get_info(mx_handle_t dev, mx_device_info_t *out) {
    return mx_st(mx_syscall2(MX_SYS_DEVICE_INFO, dev, out));
}

// A 32-bit value, or -errno
static mx_status_t out_value(long r, uint32_t *value) {
    if(r < 0)
        return (mx_status_t) r;
    if(value)
        *value = (uint32_t) r;
    return MX_OK;
}

mx_status_t mx_pci_config_read(mx_handle_t dev, uint32_t offset, uint32_t width, uint32_t *value) {
    return out_value(mx_syscall3(MX_SYS_PCI_CONFIG_READ, dev, offset, width), value);
}

mx_status_t mx_pci_config_write(mx_handle_t dev, uint32_t offset, uint32_t width, uint32_t value) {
    return mx_st(mx_syscall4(MX_SYS_PCI_CONFIG_WRITE, dev, offset, width, value));
}

mx_status_t mx_device_get_mmio(mx_handle_t dev, uint32_t resource, uint32_t options, mx_handle_t *vmo) {
    if(vmo == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall3(MX_SYS_DEVICE_GET_MMIO, dev, resource, options), vmo);
}

mx_status_t mx_device_io_read(mx_handle_t dev, uint32_t resource, uint32_t offset, uint32_t width, uint32_t *value) {
    return out_value(mx_syscall4(MX_SYS_DEVICE_IO_READ, dev, resource, offset, width), value);
}

mx_status_t mx_device_io_write(mx_handle_t dev, uint32_t resource, uint32_t offset, uint32_t width, uint32_t value) {
    return mx_st(mx_syscall5(MX_SYS_DEVICE_IO_WRITE, dev, resource, offset, width, value));
}

mx_status_t mx_device_set_dma(mx_handle_t dev, int on) {
    return mx_st(mx_syscall2(MX_SYS_DEVICE_SET_DMA, dev, on != 0));
}

mx_status_t mx_device_reset(mx_handle_t dev) {
    return mx_st(mx_syscall1(MX_SYS_DEVICE_RESET, dev));
}

mx_status_t mx_device_get_interrupt(mx_handle_t dev, uint32_t index, uint32_t options, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall3(MX_SYS_DEVICE_GET_INTERRUPT, dev, index, options), out);
}

mx_status_t mx_interrupt_set_cpu(mx_handle_t irq, uint32_t cpu) {
    return mx_st(mx_syscall2(MX_SYS_INTERRUPT_SET_CPU, irq, cpu));
}

mx_status_t mx_vmo_create_contiguous(mx_handle_t dev, uint64_t size, uint64_t max_addr, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall3(MX_SYS_VMO_CREATE_CONTIGUOUS, dev, size, max_addr), out);
}

mx_status_t mx_dma_pin(mx_handle_t dev, mx_handle_t vmo, uint32_t options, uint64_t offset, uint64_t len,
                       uint64_t max_addr, mx_dma_seg_t *segs, uint32_t max_segs, uint32_t *num_segs,
                       mx_handle_t *out) {
    if(out == 0 || (max_segs && segs == 0))
        return MX_ERR_INVALID_ARGS;
    mx_sys_dma_pin_args_t a = {
        sizeof(a), 1, vmo, options, offset, len, max_addr, (uint64_t) segs, max_segs, 0
    };
    mx_status_t st = mx_out_handle(mx_syscall2(MX_SYS_DMA_PIN, dev, &a), out);
    if(num_segs)
        *num_segs = a.num_segs;
    return st;
}

mx_status_t mx_dma_unpin(mx_handle_t pin) {
    return mx_st(mx_syscall1(MX_SYS_DMA_UNPIN, pin));
}
