/*
 * Subjects (kernel/proc/subject.c), the identity of clients in init's service registry,
 * authd and clipd
 */

#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <unistd.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <dirent.h>
#include <sys/mount.h>
#include <sys/stat.h>
#include <libsys.h>
#include <auth.h>
#include <clipboard.h>
#include "objtest.h"

#define DIR_T   "/tmp/subj"
#define DIR_L   "/subj"        // on the root, for the links of ext4
#define BADGE   ((5ULL << 32) | 7)

extern char **environ;

/* ---- The children: run in the restricted subject, count what is wrong ---- */

static int wrong;

static void expect(const char *what, int ok) {
    if(!ok) {
        printf("  subject child: FAIL %s (errno %d)\n", what, errno);
        wrong++;
    }
}

static int denied(int r) {
    return r < 0 && errno == EACCES;
}

static int can_open(const char *path, int flags) {
    int fd = open(path, flags, 0644);
    if(fd >= 0)
        close(fd);
    return fd >= 0 ? 0 : -1;
}

// "subject deep": in a subject derived by the restricted one, with nothing taken away
static int child_deep(void) {
    expect("a derived subject can't write what its parent can't", denied(can_open(DIR_T "/a", O_WRONLY)));
    expect("a derived subject can't see what its parent can't", denied(can_open(DIR_T "/open/shut/b", O_RDONLY)));
    expect("a derived subject can't signal its parent's processes", kill(getppid(), 0) == -1 && errno == EPERM);
    return wrong;
}

// "subject wait": until it is killed
static int child_wait(void) {
    sleep(60);
    return 1;
}

static mx_status_t run(char *mode, mx_handle_t subject, mx_handle_t *proc) {
    char *argv[] = { test_self, "subject", mode, NULL };
    mx_spawn_t s = { test_self, argv, environ, NULL, 0, 0, NULL };
    return mx_spawn_as(&s, subject, proc);
}

static int exit_code(mx_handle_t proc) {
    int32_t status = -1;
    mx_status_t st = mx_process_wait(proc, MX_SEC(20), &status);
    mx_handle_close(proc);
    return st == MX_OK && MX_WAIT_EXITED(status) ? MX_WAIT_EXIT_CODE(status) : -1;
}

static int child_main(void) {
    char path[64];
    struct stat st;
    mx_subject_info_t me, info;
    int up = getppid();
    expect("badge and name", mx_subject_get_info(MX_HANDLE_INVALID, &me) == MX_OK && me.badge == BADGE &&
           strcmp(me.name, "tester") == 0 && me.privs == MX_PRIV_NET);
    expect("getuid and getgid come from the badge", getuid() == 7 && getgid() == 5);

    // Path rules
    expect("read", can_open(DIR_T "/a", O_RDONLY) == 0);
    expect("no write", denied(can_open(DIR_T "/a", O_WRONLY)));
    expect("no truncate", denied(can_open(DIR_T "/a", O_RDWR | O_TRUNC)));
    expect("no create", denied(can_open(DIR_T "/new", O_WRONLY | O_CREAT)));
    expect("no unlink, mkdir, rename", denied(unlink(DIR_T "/a")) && denied(mkdir(DIR_T "/d", 0755)) &&
           denied(rename(DIR_T "/a", DIR_T "/open/a")) && denied(rename(DIR_T "/open/f", DIR_T "/f")));
    expect("a writable directory", can_open(DIR_T "/open/n", O_WRONLY | O_CREAT) == 0 &&
           rename(DIR_T "/open/n", DIR_T "/open/m") == 0 && unlink(DIR_T "/open/m") == 0);
    expect("but not its name", denied(rmdir(DIR_T "/open")) && denied(rename(DIR_T "/open", "/tmp/x")));
    expect("a closed directory in it", denied(stat(DIR_T "/open/shut", &st)) && opendir(DIR_T "/open/shut") == NULL &&
           denied(can_open(DIR_T "/open/shut/b", O_RDONLY)) && denied(can_open(DIR_T "/open/x/../shut/b", O_RDONLY)) &&
           denied(chdir(DIR_T "/open/shut")));
    DIR *d = opendir(DIR_T "/list/in");
    struct dirent *de;
    int seen = 0;
    while(d && (de = readdir(d)) != NULL)
        seen |= strcmp(de->d_name, "c") == 0;
    if(d)
        closedir(d);
    expect("directories that can only be listed", seen && access(DIR_T "/list", R_OK | X_OK) == 0 &&
           stat(DIR_T "/list/in/c", &st) == 0 && denied(can_open(DIR_T "/list/in/c", O_RDONLY)) &&
           denied(access(DIR_T "/list/in/c", R_OK)) && denied(can_open(DIR_T "/list/in/c", O_RDONLY | O_CREAT)) &&
           denied(can_open(DIR_T "/list/new", O_WRONLY | O_CREAT)) && denied(unlink(DIR_T "/list/in/c")));
    expect("no way around by renaming what is around it", denied(rename(DIR_T "/open/mid", DIR_T "/open/mid2")));
    if(lstat(DIR_L "/cfg", &st) == 0) {
        expect("a link leads to what the rules let it", can_open(DIR_L "/hello", O_RDONLY) == 0 &&
               denied(can_open(DIR_L "/hello", O_WRONLY)));
        expect("a link isn't a way around them", denied(can_open(DIR_L "/cfg", O_RDONLY)) &&
               denied(access(DIR_L "/cfg", R_OK)) && symlink("../config/netd", DIR_L "/net") == 0 &&
               denied(can_open(DIR_L "/net/dns.cfg", O_RDONLY)) && denied(stat(DIR_L "/net/dns.cfg", &st)) &&
               denied(unlink(DIR_L "/net/dns.cfg")) && unlink(DIR_L "/net") == 0);
        expect("nor is a second name", denied(link("/config/netd/dns.cfg", DIR_L "/hard")) &&
               denied(link("/hello.txt", DIR_L "/hard")));
    }
    expect("the case of a name doesn't matter (FAT)", denied(can_open("/CONFIG/Netd/dns.cfg", O_RDONLY)));
    expect("access and the mode agree", denied(access(DIR_T "/a", W_OK)) && access(DIR_T "/a", R_OK) == 0 &&
           stat(DIR_T "/a", &st) == 0 && (st.st_mode & 0222) == 0);
    expect("/dev: only what is open", denied(can_open("/dev/zero", O_RDONLY)) && can_open("/dev/null", O_RDWR) == 0 &&
           denied(can_open("/dev", O_RDONLY)) && stat("/dev", &st) == 0);

    // Other processes
    expect("no signal to the system's processes", kill(up, 0) == -1 && errno == EPERM &&
           kill(-getpgid(up), 0) == 0);     // the group has this process too
    snprintf(path, sizeof(path), "/proc/%d/maps", up);
    expect("their memory is closed", denied(can_open(path, O_RDONLY)));
    snprintf(path, sizeof(path), "/proc/%d/status", up);
    expect("so is their status, as part of the whole system", denied(can_open(path, O_RDONLY)));

    // Privileges
    mx_handle_t h = MX_HANDLE_INVALID;
    expect("no look at the whole system", mx_system_open(&h) == MX_ERR_NOT_PERMITTED);
    expect("no mount", mount("tmpfs", DIR_T "/open", "tmpfs", 0, NULL) == -1 && errno == EPERM);
    expect("no input devices", mx_input_connect(MX_INPUT_KEYBOARD, 0, &h) == MX_ERR_NOT_PERMITTED);
    expect("no hardware", mx_device_open(0, 0, &h) == MX_ERR_NOT_PERMITTED);
    expect("the network with its privilege", mx_net_connect(MX_NET_CONTROL, 0, &h) == MX_OK);
    mx_handle_close(h);

    // Derived subjects
    mx_subject_args_t a;
    memset(&a, 0, sizeof(a));
    a.privs = MX_PRIV_ALL;
    a.options = MX_SUBJECT_SET_IDENTITY;
    expect("no other identity", mx_subject_create(&a, &h) == MX_ERR_NOT_PERMITTED);
    a.options = 0;
    a.badge = 0;
    expect("a derived subject has the badge and no more privileges",
           mx_subject_create(&a, &h) == MX_OK && mx_subject_get_info(h, &info) == MX_OK && info.badge == BADGE &&
           info.privs == MX_PRIV_NET && info.parent_koid == me.koid);
    mx_handle_t p = MX_HANDLE_INVALID;
    expect("a derived subject is not wider", run("deep", h, &p) == MX_OK && exit_code(p) == 0);
    mx_process_info_t pi;
    int32_t status = 0;
    expect("it controls the programs of a derived subject", run("wait", h, &p) == MX_OK &&
           mx_process_get_info(p, &pi) == MX_OK && kill(pi.pid, SIGKILL) == 0 &&
           mx_process_wait(p, MX_SEC(5), &status) == MX_OK && MX_WAIT_SIGNALED(status));
    return wrong;
}

int mode_subject(int argc, char **argv) {
    if(argc > 2 && strcmp(argv[2], "deep") == 0)
        return child_deep();
    if(argc > 2 && strcmp(argv[2], "wait") == 0)
        return child_wait();
    return child_main();
}

/* ---- The registry ---- */

// root: the system's registry channel; user: a clone that speaks for the subject koid
static void test_identity(mx_handle_t root, mx_handle_t user, mx_koid_t koid) {
    mx_handle_t svc = 0, own = 0, cl = 0, srv = 0, who = 0, h = 0;
    mx_subject_info_t info;
    int ok = mx_svc_register(root, "objtest.sys", &svc) == MX_OK &&
             mx_svc_connect(user, "objtest.sys", &cl) == MX_OK &&
             mx_svc_accept_client(svc, MX_SEC(1), &srv, &who) == MX_OK && who != MX_HANDLE_INVALID &&
             mx_subject_get_info(who, &info) == MX_OK && info.koid == koid;
    check("registry: a service gets the subject of its client", ok);
    mx_handle_close(cl);
    mx_handle_close(srv);
    mx_handle_close(who);
    ok = mx_svc_connect(root, "objtest.sys", &cl) == MX_OK &&
         mx_svc_accept_client(svc, MX_SEC(1), &srv, &who) == MX_OK && who == MX_HANDLE_INVALID;
    check("registry: a client of the system comes without one", ok);
    mx_handle_close(cl);
    mx_handle_close(srv);
    check("registry: a name of the system can't be taken",
          mx_svc_register(user, "objtest.sys", &h) == MX_ERR_ALREADY_EXISTS);
    ok = mx_svc_register(user, "objtest.own", &own) == MX_OK &&
         mx_svc_connect(root, "objtest.own", &h) == MX_ERR_NOT_FOUND &&
         mx_svc_clone(user, &h) == MX_OK && mx_svc_connect(h, "objtest.own", &cl) == MX_OK;
    check("registry: a name of a subject is seen only by that subject", ok);
    mx_handle_close(h);
    mx_handle_close(cl);
    mx_handle_close(own);
    mx_handle_close(svc);
}

/* ---- authd, with its files in a directory of the test ---- */

static void test_authd(mx_handle_t root, mx_handle_t user) {
    char *argv[] = { "/system/services/authd", "-d", DIR_T "/auth", NULL };
    mx_handle_t reg = 0, proc = 0, sys = 0, usr = 0, s = 0, s2 = 0;
    mx_subject_info_t info, info2;
    auth_user_t u;
    mkdir(DIR_T "/auth", 0755);
    int ok = mx_svc_clone(root, &reg) == MX_OK;
    mx_spawn_t sp = { argv[0], argv, environ, &reg, 1, 0, NULL };
    if(!ok || mx_spawn(&sp, &proc) != MX_OK || auth_connect(root, MX_SEC(5), &sys) != MX_OK) {
        check("authd starts", 0);
        return;
    }
    check("authd: a new disk has root and user, open to the consoles",
          auth_lookup(sys, "root", 0, &u) == MX_OK && u.uid == 0 && (u.flags & AUTH_USER_NO_PASSWORD) &&
          auth_login(sys, "user", "", &u, &s) == MX_OK && u.uid == 1000 && u.role == AUTH_ROLE_ADMIN &&
          mx_subject_get_info(s, &info) == MX_OK && auth_badge_uid(info.badge) == 1000 && strcmp(info.name, "user") == 0);
    check("authd: the sessions of a user share a subject", auth_session(sys, "user", &u, &s2) == MX_OK &&
          mx_subject_get_info(s2, &info2) == MX_OK && info2.koid == info.koid);
    mx_handle_close(s);
    mx_handle_close(s2);
    ok = auth_connect(user, 0, &usr) == MX_OK && auth_login(usr, "root", "", &u, &s) == MX_ERR_ACCESS_DENIED &&
         auth_session(usr, "user", &u, &s) == MX_ERR_ACCESS_DENIED &&
         auth_add_user(usr, "eve", AUTH_ROLE_SYSTEM, &u) == MX_ERR_ACCESS_DENIED;
    check("authd: users can't use open accounts, sessions without a password or add users", ok);
    ok = auth_set_password(sys, "user", "", "secret") == MX_OK &&
         auth_login(usr, "user", "Secret", &u, &s) == MX_ERR_ACCESS_DENIED &&
         auth_login(usr, "user", "secret", &u, &s) == MX_OK && mx_subject_get_info(s, &info2) == MX_OK &&
         info2.koid == info.koid;
    check("authd: a password gives the user's subject, a wrong one doesn't", ok);
    mx_handle_close(s);
    ok = auth_add_user(sys, "../x", AUTH_ROLE_USER, &u) == MX_ERR_INVALID_ARGS &&
         auth_add_user(sys, "bob", AUTH_ROLE_USER, &u) == MX_OK && u.uid == 1001 &&
         auth_add_user(sys, "bob", AUTH_ROLE_USER, &u) == MX_ERR_ALREADY_EXISTS;
    // What was written is what the next start reads
    mx_handle_close(sys);
    mx_handle_close(usr);
    mx_process_kill(proc);
    exit_code(proc);
    ok = ok && mx_svc_clone(root, &reg) == MX_OK && mx_spawn(&sp, &proc) == MX_OK &&
         auth_connect(root, MX_SEC(5), &sys) == MX_OK && auth_lookup(sys, NULL, 1001, &u) == MX_OK &&
         strcmp(u.name, "bob") == 0 && auth_lookup(sys, "user", 0, &u) == MX_OK && !(u.flags & AUTH_USER_NO_PASSWORD) &&
         auth_remove_user(sys, "bob") == MX_OK && auth_lookup(sys, "bob", 0, &u) == MX_ERR_NOT_FOUND;
    check("authd: accounts are added, kept and removed", ok);
    // The running program keeps its home directory, the name waits for its end
    mx_handle_t p = MX_HANDLE_INVALID;
    struct stat st;
    ok = auth_session(sys, "user", &u, &s) == MX_OK && run("wait", s, &p) == MX_OK &&
         auth_rename_user(sys, "user", "root", NULL, &u) == MX_ERR_ALREADY_EXISTS &&
         auth_rename_user(sys, "user", "ann", NULL, &u) == MX_OK && strcmp(u.name, "user") == 0 &&
         strcmp(u.new_name, "ann") == 0 && auth_add_user(sys, "ann", AUTH_ROLE_USER, &u) == MX_ERR_ALREADY_EXISTS &&
         stat(DIR_T "/auth/home/user/Documents", &st) == 0;
    mx_process_kill(p);
    exit_code(p);
    mx_handle_close(s);
    ok = ok && auth_login(sys, "user", "secret", &u, &s) == MX_OK && strcmp(u.name, "ann") == 0 &&
         strcmp(u.home, "/home/ann") == 0 && u.uid == 1000 && stat(DIR_T "/auth/home/ann/Documents", &st) == 0 &&
         stat(DIR_T "/auth/home/user", &st) < 0 && mx_subject_get_info(s, &info) == MX_OK && strcmp(info.name, "ann") == 0;
    check("authd: a new name and home directory wait for the programs of the user", ok);
    mx_handle_close(s);
    ok = auth_desktop(sys, &u) == MX_OK && strcmp(u.name, "ann") == 0 &&
         auth_add_user(sys, "bob", AUTH_ROLE_ADMIN, &u) == MX_OK && auth_set_desktop(sys, "bob", 1, NULL) == MX_OK &&
         auth_set_desktop(sys, "root", 0, NULL) == MX_ERR_NOT_PERMITTED && auth_desktop(sys, &u) == MX_OK &&
         strcmp(u.name, "bob") == 0 && (u.flags & AUTH_USER_AUTOMATIC);
    mx_handle_t as_ann = MX_HANDLE_INVALID;
    ok = ok && auth_session(sys, "ann", &u, &s) == MX_OK && mx_svc_clone_as(root, s, &as_ann) == MX_OK &&
         auth_connect(as_ann, 0, &usr) == MX_OK && auth_set_desktop(usr, "bob", 1, NULL) == MX_ERR_ACCESS_DENIED &&
         auth_set_desktop(usr, "ann", 1, "wrong") == MX_ERR_ACCESS_DENIED &&
         auth_rename_user(usr, "bob", "eve", NULL, &u) == MX_ERR_ACCESS_DENIED &&
         auth_set_desktop(usr, "ann", 1, "secret") == MX_OK && auth_desktop(usr, &u) == MX_OK &&
         strcmp(u.name, "ann") == 0 && (u.flags & AUTH_USER_AUTOMATIC);
    check("authd: the desktop of the start, without a question only for the own account", ok);
    mx_handle_close(as_ann);
    mx_handle_close(usr);
    mx_handle_close(s);
    mx_handle_close(sys);
    mx_process_kill(proc);
    exit_code(proc);
}

/* ---- clipd ---- */

static int clip_is(mx_handle_t reg, const char *want) {
    char *text;
    size_t n;
    if(clipboard_get(reg, CLIPBOARD_TEXT, &text, &n) != MX_OK)
        return want == NULL;
    int same = want && n == strlen(want) && strcmp(text, want) == 0;
    free(text);
    return same;
}

static void test_clipd(mx_handle_t root, mx_handle_t user) {
    char *argv[] = { "/system/services/clipd", NULL };
    mx_handle_t reg = MX_HANDLE_INVALID, proc = MX_HANDLE_INVALID, ch = MX_HANDLE_INVALID, vmo = MX_HANDLE_INVALID;
    mx_status_t st = mx_svc_clone(root, &reg);
    if(st == MX_OK) {
        mx_spawn_t s = { argv[0], argv, environ, &reg, 1, 0, NULL };
        st = mx_spawn(&s, &proc);
    }
    for(int i = 0; st == MX_OK && i < 100 && (st = mx_svc_connect(root, CLIPBOARD_SERVICE_NAME, &ch)) != MX_OK; i++) {
        mx_nanosleep(MX_MSEC(20));
        st = MX_OK;
    }
    if(ch == MX_HANDLE_INVALID) {
        check("clipd starts", 0);
        return;
    }
    check("clipd: text goes from one program to another", clip_is(root, NULL) &&
          clipboard_set(root, CLIPBOARD_TEXT, "first", 5) == MX_OK && clip_is(root, "first"));
    check("clipd: every subject has its own", clip_is(user, NULL) &&
          clipboard_set(user, CLIPBOARD_TEXT, "mine", 4) == MX_OK && clip_is(user, "mine") && clip_is(root, "first"));

    // The sender still has its VMO, a reader gets one it can't change
    clipboard_msg_t req = { CLIPBOARD_OP_SET, 0, CLIPBOARD_TEXT, 4 }, rep = {0};
    mx_handle_t give = MX_HANDLE_INVALID, got = MX_HANDLE_INVALID;
    uint32_t nb = 0, nh = 0;
    uint64_t done = 0;
    mx_channel_call_args_t set = { &req, &give, sizeof(req), 1, &rep, &got, sizeof(rep), 1 };
    int ok = mx_vmo_create(4, 0, &vmo) == MX_OK && mx_vmo_write(vmo, "good", 0, 4, &done) == MX_OK &&
             mx_handle_duplicate(vmo, MX_RIGHT_SAME_RIGHTS, &give) == MX_OK &&
             mx_channel_call(ch, &set, MX_SEC(5), &nb, &nh) == MX_OK && rep.status == MX_OK && nh == 0 &&
             mx_vmo_write(vmo, "evil", 0, 4, &done) == MX_OK && clip_is(root, "good");
    req = (clipboard_msg_t) { CLIPBOARD_OP_GET, 0, CLIPBOARD_TEXT, 0 };
    mx_channel_call_args_t get = { &req, NULL, sizeof(req), 0, &rep, &got, sizeof(rep), 1 };
    ok = ok && mx_channel_call(ch, &get, MX_SEC(5), &nb, &nh) == MX_OK && rep.status == MX_OK && nh == 1 &&
         mx_vmo_write(got, "evil", 0, 4, &done) == MX_ERR_ACCESS_DENIED && clip_is(root, "good");
    check("clipd: nobody can change what was copied", ok);
    mx_handle_close(vmo);
    mx_handle_close(got);
    mx_handle_close(ch);
    mx_process_kill(proc);
    exit_code(proc);
}

void test_subjects(void) {
    mx_handle_t s = MX_HANDLE_INVALID, h = MX_HANDLE_INVALID, p = MX_HANDLE_INVALID;
    mx_subject_info_t info;
    check("subject: this program runs in the system's", mx_subject_get_info(MX_HANDLE_INVALID, &info) == MX_OK &&
          info.parent_koid == 0 && info.badge == 0 && info.privs == MX_PRIV_ALL && info.num_rules == 0);

    static const char *const dirs[] = { DIR_T, DIR_T "/open", DIR_T "/open/shut", DIR_T "/open/mid", DIR_T "/open/mid/shut",
                                       DIR_T "/list", DIR_T "/list/in" };
    static const char *const files[] = { DIR_T "/a", DIR_T "/open/f", DIR_T "/open/shut/b", DIR_T "/list/in/c" };
    for(int i = 0; i < 7; i++)
        mkdir(dirs[i], 0755);
    for(int i = 0; i < 4; i++)
        can_open(files[i], O_WRONLY | O_CREAT);
    mkdir(DIR_L, 0755);
    if(symlink("/config/netd/dns.cfg", DIR_L "/cfg") == 0)      // else the root is FAT
        symlink("../hello.txt", DIR_L "/hello");
    mx_subject_rule_t rules[] = {
        { "/", MX_PATH_READ, 0 }, { DIR_T "/open", MX_PATH_READ | MX_PATH_WRITE, 0 }, { DIR_T "/open/shut", 0, 0 },
        { DIR_T "/open/mid/shut", 0, 0 }, { "/config/netd", 0, 0 }, { "/dev", 0, 0 },
        { "/dev/null", MX_PATH_READ | MX_PATH_WRITE, 0 }, { DIR_T "/list", MX_PATH_LIST, 0 },
        { DIR_L, MX_PATH_READ | MX_PATH_WRITE, 0 },
    };
    mx_subject_args_t a;
    memset(&a, 0, sizeof(a));
    a.options = MX_SUBJECT_SET_IDENTITY;
    a.badge = BADGE;
    a.privs = MX_PRIV_NET;
    a.rules = rules;
    a.num_rules = sizeof(rules) / sizeof(rules[0]);
    strcpy(a.name, "tester");
    check("subject: create", mx_subject_create(&a, &s) == MX_OK);
    check("subject: a program in it can do what the rules say and no more",
          run("main", s, &p) == MX_OK && exit_code(p) == 0);
    unlink(DIR_L "/cfg");
    unlink(DIR_L "/hello");
    rmdir(DIR_L);
    rules[2].path = DIR_T "/open/long file name";
    check("subject: a rule that closes a name with a FAT alias is refused",
          mx_subject_create(&a, &h) == MX_ERR_INVALID_ARGS);
    mx_handle_t ro = MX_HANDLE_INVALID;
    check("subject: starting programs needs the WRITE right", mx_handle_duplicate(s, MX_RIGHT_READ, &ro) == MX_OK &&
          run("wait", ro, &p) == MX_ERR_ACCESS_DENIED && mx_subject_get_info(ro, &info) == MX_OK);
    mx_handle_close(ro);

    mx_handle_t root = MX_HANDLE_INVALID, user = MX_HANDLE_INVALID;
    if(mx_svc_root(&root) == MX_OK && mx_svc_clone_as(root, s, &user) == MX_OK) {
        test_identity(root, user, info.koid);
        test_authd(root, user);
        test_clipd(root, user);
        mx_handle_close(user);
    } else {
        printf("subject: no registry channel (not started by init), registry and authd not checked\n");
    }
    mx_handle_close(s);
}
