#include "policy.h"

void power_summarize(const mx_power_supply_record_t *r, unsigned count,
                     power_status_t *out) {
    *out = (power_status_t){ .version = POWER_PROTOCOL, .status = MX_OK,
        .percent = MX_POWER_UNKNOWN, .remaining_minutes = MX_POWER_UNKNOWN,
        .health = MX_POWER_UNKNOWN };
    uint64_t full = 0, remaining = 0, design = 0, rate = 0;
    unsigned valid = 0, design_known = 0, rate_known = 0, unit = MX_POWER_UNKNOWN;
    int mixed = 0, adapters = 0, online = 0, adapter_unknown = 0;
    unsigned charging = 0, discharging = 0;
    for(unsigned i=0;i<count;++i) {
        const mx_power_supply_record_t *p = &r[i];
        if(p->kind == MX_POWER_ADAPTER) {
            if(!(p->flags & MX_POWER_PRESENT)) {
                if(p->flags & MX_POWER_STALE) adapter_unknown = 1;
                continue;
            }
            ++adapters;
            if(!(p->flags & MX_POWER_VALID)) adapter_unknown = 1;
            else if(p->flags & MX_POWER_ONLINE) online = 1;
            continue;
        }
        if(p->kind != MX_POWER_BATTERY)
            continue;
        if(p->flags & MX_POWER_STALE) out->flags |= MX_POWER_STALE;
        if(!(p->flags & MX_POWER_PRESENT))
            continue;
        ++out->batteries;
        out->flags |= p->flags & MX_POWER_CRITICAL;
        if(p->flags & MX_POWER_CHARGING) ++charging;
        if(p->flags & MX_POWER_DISCHARGING) ++discharging;
        if(!(p->flags & MX_POWER_VALID) || p->unit > 1 ||
           !p->full_capacity || p->full_capacity == MX_POWER_UNKNOWN ||
           p->remaining == MX_POWER_UNKNOWN)
            continue;
        if(unit == MX_POWER_UNKNOWN) unit = p->unit;
        if(unit != p->unit) mixed = 1;
        ++valid;
        full += p->full_capacity;
        remaining += p->remaining;
        if(p->design_capacity && p->design_capacity != MX_POWER_UNKNOWN) {
            design += p->design_capacity;
            ++design_known;
        }
        if(p->rate != MX_POWER_UNKNOWN && p->rate) {
            rate += p->rate;
            ++rate_known;
        }
    }
    out->ac = online ? POWER_AC_ONLINE :
              adapters && !adapter_unknown ? POWER_AC_OFFLINE : POWER_AC_UNKNOWN;
    if(charging) out->flags |= MX_POWER_CHARGING;
    if(discharging) out->flags |= MX_POWER_DISCHARGING;
    /* Do not mix charge and energy units or pretend a missing battery is zero. */
    if(valid && valid == out->batteries && !mixed && full &&
       !(out->flags & MX_POWER_STALE)) {
        out->flags |= MX_POWER_VALID;
        uint64_t percent = remaining * 100 / full;
        out->percent = percent > 100 ? 100 : (uint32_t)percent;
        if(design_known == valid && design) {
            uint64_t health = full * 100 / design;
            out->health = health > 100 ? 100 : (uint32_t)health;
        }
        if(rate_known == valid && rate) {
            uint64_t minutes = MX_POWER_UNKNOWN;
            if(discharging == valid && !charging)
                minutes = remaining * 60 / rate;
            else if(charging == valid && !discharging)
                minutes = (remaining < full ? full-remaining : 0) * 60 / rate;
            if(minutes < MX_POWER_UNKNOWN)
                out->remaining_minutes = (uint32_t)minutes;
        }
    }
    if(out->flags & MX_POWER_CRITICAL ||
       (out->ac == POWER_AC_OFFLINE && out->percent != MX_POWER_UNKNOWN &&
        out->percent <= 20))
        out->recommended_profile = POWER_PROFILE_SAVER;
    else if(out->ac != POWER_AC_UNKNOWN || out->percent != MX_POWER_UNKNOWN)
        out->recommended_profile = POWER_PROFILE_BALANCED;
}
