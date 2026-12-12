#include <stdio.h>
#include <unistd.h>

/*
 * fork demo: the child and the parent print their pids, the parent waits for
 * the child and shows its exit code
 */
int main() {
    int shared = 1;
    pid_t pid = fork();
    if(pid < 0) {
        perror("fork");
        return 1;
    }
    if(pid == 0) {
        shared = 2;     // only the child's copy changes
        printf("child: pid %d, shared = %d\n", getpid(), shared);
        exit(7);
    }
    int status = 0;
    waitpid(pid, &status, 0);
    printf("parent: pid %d, child %d ended with %d, shared = %d\n", getpid(), pid, WEXITSTATUS(status), shared);
    return 0;
}
