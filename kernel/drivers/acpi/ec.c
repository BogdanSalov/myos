#include <drivers/acpi_ec.h>
#include <drivers/acpi.h>
#include <drivers/io.h>
#include <arch/x86_64/clock.h>
#include <shared/string.h>

static uint16_t data_port, command_port;
static char device[AML_NAME_MAX];
static int failed;

static int evaluate(const char *path, const char *name, struct aml_value *v) {
    char child[AML_NAME_MAX];
    int rc = aml_child_path(path, name, child);
    return rc ? rc : aml_evaluate(child, NULL, 0, v);
}

static int set_ports(const char *path, uint64_t data, uint64_t command) {
    if(!data || !command || data > 0xffff || command > 0xffff || data == command)
        return AML_BOUNDS;
    if(strlen(path) >= sizeof(device))
        return AML_LIMIT;
    strcpy(device,path);
    data_port = data;
    command_port = command;
    return AML_OK;
}

static int ecdt_ports(const char *path) {
    acpi_table_t *t = acpi_find("ECDT");
    if(!t || !t->checksum_ok || t->length < 66)
        return AML_NOT_FOUND;
    const uint8_t *p = t->data + 36;
    acpi_gas_t command, data;
    memcpy(&command,p,sizeof(command));
    memcpy(&data,p+12,sizeof(data));
    const char *id = (const char *)p+29;
    size_t length = t->length - 65;
    size_t n = 0;
    while(n < length && id[n]) ++n;
    if(n == length || n != strlen(path) || memcmp(id,path,n))
        return AML_NOT_FOUND;
    if(command.space != 1 || data.space != 1 ||
       command.bit_width != 8 || data.bit_width != 8 ||
       command.bit_offset || data.bit_offset ||
       command.access_size > 1 || data.access_size > 1)
        return AML_UNSUPPORTED;
    return set_ports(path,data.address,command.address);
}

int acpi_ec_bind(const char *path) {
    if(data_port)
        return !strcmp(device,path) ? AML_OK : AML_UNSUPPORTED;
    /* Global Lock sharing with SMI is not implemented. */
    struct aml_value v;
    int rc = evaluate(path,"_GLK",&v);
    if(rc != AML_NOT_FOUND && (rc || v.type != AML_INTEGER || v.integer))
        return AML_UNSUPPORTED;
    rc = ecdt_ports(path);
    if(!rc)
        return AML_OK;
    if(rc != AML_NOT_FOUND)
        return rc;
    rc = evaluate(path,"_CRS",&v);
    if(rc)
        return rc;
    const uint8_t *bytes;
    size_t used, declared, off = 0;
    if((rc = aml_buffer_view(&v,&bytes,&used,&declared)))
        return rc;
    uint16_t ports[2];
    unsigned count = 0;
    int ended = 0;
    struct aml_resource r;
    while(!(rc = aml_resource_next(bytes,used,&off,&r))) {
        if(r.end) { ended = 1; break; }
        if(r.large)
            continue;
        uint16_t port;
        if(r.type == 8 && r.length == 7 && r.data[6] == 1 &&
           r.data[1] == r.data[3] && r.data[2] == r.data[4])
            port = r.data[1] | ((uint16_t)r.data[2] << 8);
        else if(r.type == 9 && r.length == 3 && r.data[2] == 1)
            port = r.data[0] | ((uint16_t)r.data[1] << 8);
        else
            continue;
        if(count == 2)
            return AML_UNSUPPORTED;
        ports[count++] = port;
    }
    return ended && count == 2 ? set_ports(path,ports[0],ports[1]) : AML_UNSUPPORTED;
}

int acpi_ec_ready(void) { return data_port && !failed; }
int acpi_ec_owned(void) {
    acpi_info_t *info = acpi_get_info();
    return acpi_ec_ready() && info->pm1a_cnt && info->pm1a_cnt <= 0xffff &&
           (inportw(info->pm1a_cnt) & 1);
}
const char *acpi_ec_path(void) { return device; }

/* ACPI EC commands: bounded waiting, never spin indefinitely. A timed-out
 * transaction is not blindly retried because command state may be unknown. */
static int wait_status(unsigned mask, unsigned value) {
    uint64_t start = clock_ns();
    for(unsigned i=0;i<2000;++i) {
        if((inportb(command_port) & mask) == value)
            return AML_OK;
        if(clock_ns()-start >= 20000000ULL)
            break;
        udelay(10);
    }
    failed = 1;
    return AML_IO;
}

int acpi_ec_access(void *context, const char *region, unsigned space,
                   uint64_t address, unsigned width, int write, uint64_t *value) {
    (void)context;
    if(!acpi_ec_ready() || space != 3 || width != 1 || address > 255 || !value)
        return AML_UNSUPPORTED;
    size_t n = strlen(device);
    if(strncmp(region,device,n) || region[n] != '.')
        return AML_IO;
    /* Never compete with firmware when legacy ownership is still active.
     * SCI/GPE takeover is intentionally not performed by this driver. */
    if(!acpi_ec_owned())
        return AML_UNSUPPORTED;
    int rc = wait_status(3,0); /* no stale OBF, IBF clear */
    if(rc)
        return rc;
    outportb(command_port,write ? 0x81 : 0x80);
    if((rc = wait_status(2,0)))
        return rc;
    outportb(data_port,address);
    if(write) {
        if((rc = wait_status(2,0)))
            return rc;
        outportb(data_port,*value);
        return wait_status(2,0);
    }
    if((rc = wait_status(1,1)))
        return rc;
    *value = inportb(data_port);
    return AML_OK;
}

/* Query only when the EC explicitly reports SCI_EVT; caller dispatches _Qxx
 * in thread context, not in the interrupt handler. */
int acpi_ec_query(uint8_t *code) {
    if(!code || !acpi_ec_owned())
        return AML_UNSUPPORTED;
    if(!(inportb(command_port) & 0x20))
        return AML_NOT_FOUND;
    int rc = wait_status(3,0);
    if(rc)
        return rc;
    outportb(command_port,0x84);
    if((rc = wait_status(1,1)))
        return rc;
    *code = inportb(data_port);
    return AML_OK;
}
