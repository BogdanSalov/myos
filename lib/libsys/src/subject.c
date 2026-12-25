/*
 * libsys: subjects (on whose behalf programs run)
 */

#include "sys.h"

mx_status_t mx_subject_self(mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_out_handle(mx_syscall0(MX_SYS_SUBJECT_SELF), out);
}

mx_status_t mx_subject_create(const mx_subject_args_t *args, mx_handle_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    *out = MX_HANDLE_INVALID;
    if(args == 0 || args->num_rules > MX_SUBJECT_MAX_RULES || (args->num_rules && args->rules == 0))
        return MX_ERR_INVALID_ARGS;
    mx_subject_args_t a = *args;
    a.size = sizeof(a);
    return mx_out_handle(mx_syscall1(MX_SYS_SUBJECT_CREATE, &a), out);
}

mx_status_t mx_subject_get_info(mx_handle_t subject, mx_subject_info_t *out) {
    if(out == 0)
        return MX_ERR_INVALID_ARGS;
    return mx_st(mx_syscall2(MX_SYS_SUBJECT_INFO, subject, out));
}
