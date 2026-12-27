/*
 * libauth: the client side of authd (include/auth.h)
 */

#include <auth.h>
#include <string.h>
#include <stdio.h>
#include <termios.h>
#include <unistd.h>

extern char **environ;

static const char *role_names[] = { "system", "admin", "user" };

const char *auth_role_name(uint32_t role) {
    return role <= AUTH_ROLE_USER ? role_names[role] : "?";
}

int auth_role_parse(const char *name, uint32_t *role) {
    for(uint32_t i = 0; i <= AUTH_ROLE_USER; i++) {
        if(strcmp(name, role_names[i]) == 0) {
            *role = i;
            return 1;
        }
    }
    return 0;
}

// Passwords don't stay in memory (volatile: the compiler keeps the writes)
static void wipe(void *p, size_t n) {
    for(volatile char *c = p; n; n--)
        *c++ = 0;
}

static int put(char *dst, size_t size, const char *src) {
    size_t n = src ? strlen(src) : 0;
    if(n >= size)
        return 0;
    if(n)
        memcpy(dst, src, n);
    dst[n] = 0;
    return 1;
}

static mx_status_t registry_or_own(mx_handle_t *registry) {
    return *registry != MX_HANDLE_INVALID ? MX_OK : mx_svc_root(registry);
}

mx_status_t auth_connect(mx_handle_t registry, mx_duration_t timeout, mx_handle_t *out) {
    *out = MX_HANDLE_INVALID;
    mx_status_t st = registry_or_own(&registry);
    if(st != MX_OK)
        return st;
    mx_time_t end = mx_deadline_after(timeout);
    while((st = mx_svc_connect(registry, AUTH_SERVICE_NAME, out)) == MX_ERR_NOT_FOUND &&
          mx_clock_get_monotonic() < end)
        mx_nanosleep(MX_MSEC(50));
    return st;
}

// Wipes the request
static mx_status_t send(mx_handle_t auth, auth_request_t *req) {
    mx_status_t st = mx_channel_write(auth, req, sizeof(*req), 0, 0);
    wipe(req, sizeof(*req));
    return st;
}

static mx_status_t receive(mx_handle_t auth, uint32_t op, mx_duration_t timeout, auth_user_t *user,
                           mx_handle_t *subject) {
    auth_reply_t rep;
    mx_handle_t h = MX_HANDLE_INVALID;
    uint32_t nb = 0, nh = 0;
    mx_status_t st = mx_channel_read_wait(auth, &rep, sizeof(rep), &h, 1, timeout, &nb, &nh);
    if(st == MX_OK && (nb != sizeof(rep) || rep.op != op))
        st = MX_ERR_INVALID_ARGS;
    if(st == MX_OK)
        st = rep.status;
    if(st == MX_OK && subject && nh == 0)
        st = MX_ERR_INVALID_ARGS;
    if(nh && (st != MX_OK || subject == 0))
        mx_handle_close(h);
    if(st != MX_OK)
        return st;
    if(subject)
        *subject = h;
    if(user)
        *user = rep.user;
    return MX_OK;
}

// Wipes the request
static mx_status_t call(mx_handle_t auth, auth_request_t *req, auth_user_t *user, mx_handle_t *subject) {
    uint32_t op = req->op;
    mx_status_t st = send(auth, req);
    return st == MX_OK ? receive(auth, op, MX_TIME_INFINITE, user, subject) : st;
}

mx_status_t auth_login_start(mx_handle_t auth, const char *name, const char *password) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_LOGIN;
    if(!put(req.name, sizeof(req.name), name) || !put(req.password, sizeof(req.password), password))
        return MX_ERR_ACCESS_DENIED;
    return send(auth, &req);
}

mx_status_t auth_login_finish(mx_handle_t auth, auth_user_t *user, mx_handle_t *subject) {
    *subject = MX_HANDLE_INVALID;
    return receive(auth, AUTH_OP_LOGIN, 0, user, subject);
}

mx_status_t auth_login(mx_handle_t auth, const char *name, const char *password, auth_user_t *user,
                       mx_handle_t *subject) {
    *subject = MX_HANDLE_INVALID;
    mx_status_t st = auth_login_start(auth, name, password);
    return st == MX_OK ? receive(auth, AUTH_OP_LOGIN, MX_TIME_INFINITE, user, subject) : st;
}

mx_status_t auth_session(mx_handle_t auth, const char *name, auth_user_t *user, mx_handle_t *subject) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    *subject = MX_HANDLE_INVALID;
    req.op = AUTH_OP_SESSION;
    if(!put(req.name, sizeof(req.name), name))
        return MX_ERR_NOT_FOUND;
    return call(auth, &req, user, subject);
}

mx_status_t auth_lookup(mx_handle_t auth, const char *name, uint32_t uid, auth_user_t *user) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_LOOKUP;
    req.uid = uid;
    if((name && !name[0]) || !put(req.name, sizeof(req.name), name))
        return MX_ERR_NOT_FOUND;
    return call(auth, &req, user, 0);
}

mx_status_t auth_set_password(mx_handle_t auth, const char *name, const char *old_password,
                              const char *new_password) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_SET_PASSWORD;
    if(!put(req.name, sizeof(req.name), name))
        return MX_ERR_NOT_FOUND;
    if(!put(req.password, sizeof(req.password), old_password))
        return MX_ERR_ACCESS_DENIED;
    if(!put(req.new_password, sizeof(req.new_password), new_password)) {
        wipe(&req, sizeof(req));
        return MX_ERR_INVALID_ARGS;
    }
    return call(auth, &req, 0, 0);
}

mx_status_t auth_add_user(mx_handle_t auth, const char *name, uint32_t role, auth_user_t *user) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_ADD;
    req.role = role;
    if(!put(req.name, sizeof(req.name), name))
        return MX_ERR_INVALID_ARGS;
    return call(auth, &req, user, 0);
}

mx_status_t auth_remove_user(mx_handle_t auth, const char *name) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_REMOVE;
    if(!put(req.name, sizeof(req.name), name))
        return MX_ERR_NOT_FOUND;
    return call(auth, &req, 0, 0);
}

mx_status_t auth_list(mx_handle_t auth, uint32_t n, auth_user_t *user) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_LIST;
    req.uid = n;
    return call(auth, &req, user, 0);
}

mx_status_t auth_desktop(mx_handle_t auth, auth_user_t *user) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_DESKTOP;
    return call(auth, &req, user, 0);
}

mx_status_t auth_set_desktop(mx_handle_t auth, const char *name, int automatic, const char *password) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_SET_DESKTOP;
    req.flags = automatic ? AUTH_USER_AUTOMATIC : 0;
    if(!put(req.name, sizeof(req.name), name))
        return MX_ERR_NOT_FOUND;
    if(!put(req.password, sizeof(req.password), password))
        return MX_ERR_ACCESS_DENIED;
    return call(auth, &req, 0, 0);
}

mx_status_t auth_rename_user(mx_handle_t auth, const char *name, const char *new_name,
                             const char *password, auth_user_t *user) {
    auth_request_t req;
    memset(&req, 0, sizeof(req));
    req.op = AUTH_OP_RENAME;
    if(!put(req.name, sizeof(req.name), name))
        return MX_ERR_NOT_FOUND;
    if(!put(req.new_name, sizeof(req.new_name), new_name))
        return MX_ERR_INVALID_ARGS;
    if(!put(req.password, sizeof(req.password), password))
        return MX_ERR_ACCESS_DENIED;
    return call(auth, &req, user, 0);
}

void auth_environment(const auth_user_t *user, char *const base[], auth_env_t *env) {
    snprintf(env->home, sizeof(env->home), "HOME=%s", user->home);
    snprintf(env->user, sizeof(env->user), "USER=%s", user->name);
    snprintf(env->logname, sizeof(env->logname), "LOGNAME=%s", user->name);
    snprintf(env->shell, sizeof(env->shell), "SHELL=%s", user->shell);
    char *own[] = { env->home, env->user, env->logname, env->shell };
    int n = 0;
    for(; n < 4; n++)
        env->envp[n] = own[n];
    for(int i = 0; base && base[i] && n < AUTH_ENV_MAX; i++) {
        int replaced = 0;
        for(int k = 0; k < 4 && !replaced; k++)
            replaced = strncmp(base[i], own[k], strchr(own[k], '=') + 1 - own[k]) == 0;
        if(!replaced)
            env->envp[n++] = base[i];
    }
    env->envp[n] = 0;
}

mx_status_t auth_spawn(mx_handle_t registry, mx_handle_t subject, const auth_user_t *user,
                       const mx_spawn_t *s, mx_handle_t *proc) {
    *proc = MX_HANDLE_INVALID;
    if(s->num_handles >= MX_SPAWN_MAX_HANDLES)
        return MX_ERR_INVALID_ARGS;
    mx_status_t st = registry_or_own(&registry);
    mx_handle_t hv[MX_SPAWN_MAX_HANDLES];
    if(st == MX_OK)
        st = mx_svc_clone_as(registry, subject, &hv[0]);
    if(st != MX_OK)
        return st;
    for(uint32_t i = 0; i < s->num_handles; i++)
        hv[i + 1] = s->handles[i];
    auth_env_t env;
    auth_environment(user, s->envp, &env);
    mx_spawn_t own = *s;
    own.envp = env.envp;
    own.handles = hv;
    own.num_handles = s->num_handles + 1;
    st = mx_spawn_as(&own, subject, proc);
    if(st != MX_OK)
        mx_handle_close(hv[0]);     // a failed spawn moves none
    return st;
}

mx_status_t auth_spawn_session(mx_handle_t registry, mx_handle_t subject, const auth_user_t *user,
                               const char *path, char *const argv[], char *const envp[],
                               uint32_t options, mx_handle_t *proc) {
    char *shell[] = { (char *) user->shell, 0 };
    mx_spawn_t s = { path ? path : user->shell, argv ? argv : shell, envp, 0, 0, options, user->home };
    mx_status_t st = auth_spawn(registry, subject, user, &s, proc);
    if(st == MX_ERR_NOT_FOUND || st == MX_ERR_ACCESS_DENIED) {
        s.cwd = "/";            // no home directory
        st = auth_spawn(registry, subject, user, &s, proc);
    }
    return st;
}

int auth_run_session(mx_handle_t subject, const auth_user_t *user, const char *path, char *const argv[]) {
    mx_handle_t proc;
    mx_status_t st = auth_spawn_session(MX_HANDLE_INVALID, subject, user, path, argv, environ, 0, &proc);
    mx_handle_close(subject);
    if(st != MX_OK) {
        fprintf(stderr, "%s: %s\n", path ? path : user->shell, strerror(-st));
        return 1;
    }
    int32_t status = 0;
    while((st = mx_process_wait(proc, MX_TIME_INFINITE, &status)) == MX_ERR_INTERRUPTED)
        ;
    mx_handle_close(proc);
    return st == MX_OK && MX_WAIT_EXITED(status) ? MX_WAIT_EXIT_CODE(status) : 1;
}

void auth_open_accounts(mx_handle_t auth, char *out, size_t size) {
    auth_user_t u;
    out[0] = 0;
    for(uint32_t i = 0; auth_list(auth, i, &u) == MX_OK; i++) {
        size_t n = strlen(out);
        if(u.flags & AUTH_USER_NO_PASSWORD)
            snprintf(out + n, size - n, "%s%s", n ? ", " : "Accounts without a password: ", u.name);
    }
}

int auth_ask(const char *prompt, char *out, size_t size, int hidden) {
    struct termios old, t;
    // The prompt and the newline go around stdio, like the answer below
    write(1, (char *) prompt, strlen(prompt));
    int tty = tcgetattr(0, &old) == 0;
    if(tty) {
        t = old;
        t.c_lflag |= ICANON | ECHO | ISIG;
        t.c_iflag |= ICRNL;
        if(hidden)
            t.c_lflag &= ~ECHO;
        tcsetattr(0, TCSANOW, &t);
    }
    // One read is one line. Not through stdio: the rest would stay in its buffer
    // instead of going to the shell
    size_t n = 0;
    long r;
    char c;
    while((r = read(0, &c, 1)) == 1 && c != '\n')
        if(n < size - 1)
            out[n++] = c;
    out[n] = 0;
    if(tty)
        tcsetattr(0, TCSANOW, &old);
    if(hidden || r != 1)
        write(1, "\n", 1);
    return r == 1;
}
