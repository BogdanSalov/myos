#ifndef POWERD_POLICY_H
#define POWERD_POLICY_H
#include <power.h>
void power_summarize(const mx_power_supply_record_t *r, unsigned count,
                     power_status_t *out);
#endif
