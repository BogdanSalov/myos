#ifndef AMD_TMR_OWNERSHIP_H
#define AMD_TMR_OWNERSHIP_H
enum amd_tmr_owner_status {
    AMD_TMR_OWNER_UNCHECKED, AMD_TMR_OWNER_NO_GRANT, AMD_TMR_OWNER_DEVICE,
    AMD_TMR_OWNER_LAYOUT, AMD_TMR_OWNER_EXCLUSION, AMD_TMR_OWNER_RAM,
    AMD_TMR_OWNER_BUSY, AMD_TMR_OWNER_VERIFIED
};
const char *amd_tmr_owner_name(enum amd_tmr_owner_status s);
#endif
