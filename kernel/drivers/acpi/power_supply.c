#include <drivers/acpi_power.h>
#include <drivers/acpi_devices.h>
#include <drivers/acpi_ec.h>
#include <drivers/acpi_events.h>
#include <drivers/acpi.h>
#include <arch/x86_64/clock.h>
#include <proc/mutex.h>
#include <shared/handle.h>
#include <shared/string.h>

#define MAX_SUPPLIES 16
static mx_power_supply_record_t cache[MAX_SUPPLIES];
static unsigned count;
static int discovered, dirty;
static uint64_t sampled;
static mutex_t lock = MUTEX_INIT;

static void notify(void *ctx, const char *path, uint64_t value) {
    (void)ctx;
    (void)path;
    if(value == 0x80 || value == 0x81)
        dirty = 1;
}
static const struct aml_region_io io = {
    .access = acpi_ec_access, .notify = notify, .allow_integer_store = 1
};

static int find_ec(const char *path, void *ctx) {
    (void)ctx;
    if(!acpi_ec_ready() && acpi_device_is(path,"PNP0C09",0x090cd041u))
        acpi_ec_bind(path);
    return AML_OK;
}

static void connect_ec(void) {
    if(!acpi_ec_owned())
        return;
    /* _REG is only called for the bound EC scope. No broad _INI execution
     * until a complete device manager can order dependencies. */
    char path[AML_NAME_MAX];
    struct aml_value v;
    uint64_t args[] = {3,1};
    if(!aml_child_path(acpi_ec_path(),"_REG",path) && aml_has_object(path))
        aml_evaluate_io(path,args,2,&io,&v);
}

static int find_supply(const char *path, void *ctx) {
    (void)ctx;
    unsigned kind;
    if(acpi_device_is(path,"PNP0C0A",0x0a0cd041u))
        kind = MX_POWER_BATTERY;
    else if(acpi_device_is(path,"ACPI0003",0))
        kind = MX_POWER_ADAPTER;
    else
        return AML_OK;
    if(count == MAX_SUPPLIES)
        return AML_LIMIT;
    mx_power_supply_record_t *r = &cache[count++];
    memset(r,0,sizeof(*r));
    strcpy(r->path,path);
    r->kind = kind;
    return AML_OK;
}

static uint32_t number(const struct aml_value *v) {
    return v->type == AML_INTEGER && v->integer < MX_POWER_UNKNOWN ?
           (uint32_t)v->integer : MX_POWER_UNKNOWN;
}

static void unknown(mx_power_supply_record_t *r) {
    r->unit = r->design_capacity = r->full_capacity = r->remaining =
        r->rate = r->voltage_mv = r->cycles = MX_POWER_UNKNOWN;
}

static void update_supply(mx_power_supply_record_t *r) {
    struct aml_value v;
    uint64_t status;
    uint32_t previous = r->flags;
    r->flags = 0;
    unknown(r);
    if(acpi_device_status(r->path,&io,&status)) {
        r->flags = MX_POWER_STALE | (previous & MX_POWER_PRESENT);
        return;
    }
    if(!(status & 1))
        return;
    if(r->kind == MX_POWER_BATTERY && !(status & 0x10)) {
        char sta[AML_NAME_MAX];
        if(!aml_child_path(r->path,"_STA",sta) && aml_has_object(sta))
            return;
    }
    r->flags = MX_POWER_PRESENT;
    if(r->kind == MX_POWER_ADAPTER) {
        if(!acpi_device_eval(r->path,"_PSR",&io,&v) &&
           v.type == AML_INTEGER && v.integer <= 1)
            r->flags |= MX_POWER_VALID | (v.integer ? MX_POWER_ONLINE : 0);
        else
            r->flags |= MX_POWER_STALE;
        return;
    }
    struct aml_value values[9];
    int extended = !acpi_device_eval(r->path,"_BIX",&io,&v) && v.type == AML_PACKAGE;
    if(extended || (!acpi_device_eval(r->path,"_BIF",&io,&v) && v.type == AML_PACKAGE)) {
        unsigned first = extended ? 1 : 0;
        if(!aml_package_values(&v,extended ? 9 : 3,&io,values)) {
            r->unit = number(&values[first]);
            if(r->unit > 1) r->unit = MX_POWER_UNKNOWN;
            r->design_capacity = number(&values[first+1]);
            r->full_capacity = number(&values[first+2]);
            if(extended) r->cycles = number(&values[8]);
        }
    }
    if(acpi_device_eval(r->path,"_BST",&io,&v) || v.type != AML_PACKAGE ||
       aml_package_values(&v,4,&io,values)) {
        r->flags |= MX_POWER_STALE;
        return;
    }
    uint32_t state = number(&values[0]);
    r->rate = number(&values[1]);
    r->remaining = number(&values[2]);
    r->voltage_mv = number(&values[3]);
    if(state == MX_POWER_UNKNOWN) {
        r->flags |= MX_POWER_STALE;
        return;
    }
    if(state & 1) r->flags |= MX_POWER_DISCHARGING;
    if(state & 2) r->flags |= MX_POWER_CHARGING;
    if(state & 4) r->flags |= MX_POWER_CRITICAL;
    if(r->remaining != MX_POWER_UNKNOWN && r->full_capacity != MX_POWER_UNKNOWN &&
       r->full_capacity && r->unit != MX_POWER_UNKNOWN)
        r->flags |= MX_POWER_VALID;
    else
        r->flags |= MX_POWER_STALE;
}

void acpi_power_supplies(info_buf_t *b) {
    mutex_lock(&lock);
    uint64_t now = clock_ns();
    if(!discovered) {
        discovered = 1;
        aml_walk_devices(find_ec,NULL);
        connect_ec();
        acpi_events_start();
        aml_walk_devices(find_supply,NULL);
        dirty = 1;
    }
    if(acpi_events_pending()) {
        acpi_events_service(&io);
        dirty = 1;
    }
    /* Rate-limit even notifications; do not let queries flood the EC. */
    if(!sampled || now-sampled >= (dirty ? 1000000000ULL : 5000000000ULL)) {
        int changed = 0;
        dirty = 0;
        for(unsigned i=0;i<count;++i) {
            mx_power_supply_record_t old = cache[i];
            update_supply(&cache[i]);
            if(memcmp(&old,&cache[i],sizeof(old)))
                changed = 1;
        }
        sampled = clock_ns();
        if(changed)
            system_news(H_SIGNAL_POWER_CHANGED);
    }
    for(unsigned i=0;i<count;++i) {
        mx_power_supply_record_t *r = info_next(b);
        if(r) *r = cache[i];
    }
    mutex_unlock(&lock);
}
