/*
 * git-upload-pack and the other names of one program of Git (GIT_ALIASES in build.mk).
 * In Linux they are links; FAT has none, and copies would be 4 MB each. Git finds out
 * what to do from argv[0]
 */
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define GIT_DIR "/system/bin/git/"

int main(int argc, char **argv) {
    (void) argc;
    const char *name = strrchr(argv[0], '/');
    name = name ? name + 1 : argv[0];
    execv(strncmp(name, "git-remote-", 11) == 0 ? GIT_DIR "git-remote-http" : GIT_DIR "git", argv);
    perror(name);
    return 127;
}
