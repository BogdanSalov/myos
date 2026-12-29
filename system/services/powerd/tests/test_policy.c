#include "../policy.h"
#include <assert.h>
int main(void) {
    mx_power_supply_record_t records[]={
        {.kind=MX_POWER_BATTERY,.flags=MX_POWER_PRESENT|MX_POWER_VALID|MX_POWER_DISCHARGING,
         .unit=0,.design_capacity=60000,.full_capacity=50000,.remaining=10000,.rate=10000},
        {.kind=MX_POWER_ADAPTER,.flags=MX_POWER_PRESENT|MX_POWER_VALID}
    };
    power_status_t s;
    power_summarize(records,2,&s);
    assert(s.percent==20 && s.remaining_minutes==60 && s.health==83);
    assert(s.ac==POWER_AC_OFFLINE && s.recommended_profile==POWER_PROFILE_SAVER);
    records[0].flags=MX_POWER_PRESENT|MX_POWER_VALID|MX_POWER_CHARGING;
    records[1].flags|=MX_POWER_ONLINE;
    power_summarize(records,2,&s);
    assert(s.remaining_minutes==240 && s.ac==POWER_AC_ONLINE);
    records[0].flags=MX_POWER_PRESENT|MX_POWER_STALE;
    power_summarize(records,2,&s);
    assert(s.percent==MX_POWER_UNKNOWN && s.remaining_minutes==MX_POWER_UNKNOWN);
    power_summarize(0,0,&s);
    assert(!s.batteries && s.ac==POWER_AC_UNKNOWN && s.percent==MX_POWER_UNKNOWN);
    return 0;
}
