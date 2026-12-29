#ifndef MYOS_POWER_H
#define MYOS_POWER_H
#include <libsys.h>
#define POWER_SERVICE "power"
#define POWER_PROTOCOL 1u
#define POWER_PROFILE_UNKNOWN 0u
#define POWER_PROFILE_SAVER 1u
#define POWER_PROFILE_BALANCED 2u
#define POWER_PROFILE_PERFORMANCE 3u
#define POWER_AC_UNKNOWN 0u
#define POWER_AC_OFFLINE 1u
#define POWER_AC_ONLINE 2u
typedef struct power_status {
    uint32_t version;
    int32_t status;
    uint32_t batteries, ac, percent, flags;
    uint32_t remaining_minutes, health, recommended_profile, reserved;
} power_status_t;
/* Read-only telemetry and advisory policy; no hardware controls yet.
 * MX_POWER_UNKNOWN represents an unavailable numeric value. */
mx_status_t power_get_status(power_status_t *out);
#endif
