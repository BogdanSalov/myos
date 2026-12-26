#include <audio_service.h>
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <pcm.h>
#include <sys/ioctl.h>
#include <sys/wait.h>

#define AUDIO_CLIENTS 16

static mx_handle_t clients[AUDIO_CLIENTS];
static int player = -1;
static unsigned state = AUDIO_IDLE;
static int exit_code;
static char current[AUDIO_PATH_SIZE];
static char player_error[AUDIO_ERROR_SIZE];
static int error_fd = -1;

static void close_error_pipe(void) {
    if(error_fd >= 0) {
        close(error_fd);
        error_fd = -1;
    }
}

static void reap_player(void) {
    if(player < 0)
        return;
    int status;
    int pid = waitpid(player, &status, WNOHANG);
    if(pid == player) {
        player = -1;
        if(error_fd >= 0) {
            ssize_t n = read(error_fd, player_error, sizeof(player_error) - 1);
            if(n > 0) {
                while(n > 0 && (player_error[n - 1] == '\n' || player_error[n - 1] == '\r'))
                    n--;
                player_error[n] = 0;
            }
            close_error_pipe();
        }
        exit_code = WIFEXITED(status) ? WEXITSTATUS(status) : 128 + WTERMSIG(status);
        state = exit_code == 0 ? AUDIO_FINISHED : AUDIO_FAILED;
    }
}

static void stop_player(void) {
    if(player < 0)
        return;
    kill(player, SIGKILL);
    int status;
    while(waitpid(player, &status, 0) < 0 && errno == EINTR)
        ;
    player = -1;
    close_error_pipe();
    player_error[0] = 0;
    state = AUDIO_IDLE;
    exit_code = 0;
}

static int play(const char *path) {
    if(path[0] != '/')
        return -EINVAL;
    int fd = open(path, O_RDONLY);
    if(fd < 0)
        return -errno;
    close(fd);
    stop_player();
    player_error[0] = 0;
    int errors[2];
    if(pipe(errors) < 0)
        return -errno;
    if(fcntl(errors[0], F_SETFL, O_NONBLOCK) < 0) {
        int error = errno;
        close(errors[0]);
        close(errors[1]);
        return -error;
    }
    int pid = fork();
    if(pid < 0) {
        int error = errno;
        close(errors[0]);
        close(errors[1]);
        return -error;
    }
    if(pid == 0) {
        close(errors[0]);
        if(dup2(errors[1], 2) < 0)
            exit(127);
        if(errors[1] != 2)
            close(errors[1]);
        char *argv[] = { "pcmplay", (char *)path, NULL };
        execvp(argv[0], argv);
        fprintf(stderr, "pcmplay: cannot start: %s\n", strerror(errno));
        exit(127);
    }
    close(errors[1]);
    error_fd = errors[0];
    player = pid;
    state = AUDIO_PLAYING;
    exit_code = 0;
    memcpy(current, path, strlen(path) + 1);
    return 0;
}

/* The driver keeps the volume, so a restarted audiod finds it as it was. */
static int volume_ioctl(unsigned long request, pcm_volume_t *volume) {
    int fd = open(PCM_DEVICE, O_RDONLY);
    if(fd < 0)
        return -errno;
    int rc = ioctl(fd, request, volume) < 0 ? -errno : 0;
    close(fd);
    return rc;
}

static int set_volume(const audio_request_t *request) {
    if(request->volume < 0 || request->volume > AUDIO_VOLUME_MAX || request->muted > 1)
        return -EINVAL;
    pcm_volume_t volume = { (uint32_t)request->volume, request->muted };
    return volume_ioctl(PCM_SET_VOLUME, &volume);
}

static int serve(mx_handle_t channel) {
    audio_request_t request;
    uint32_t bytes = 0, handles = 0;
    mx_status_t st = mx_channel_read(channel, &request, sizeof(request), NULL, 0, &bytes, &handles);
    if(st == MX_ERR_SHOULD_WAIT)
        return 1;
    if(st != MX_OK || bytes != sizeof(request) || handles != 0)
        return 0;
    reap_player();
    audio_reply_t reply = { .version = AUDIO_PROTOCOL_VERSION, .operation = request.operation };
    unsigned path_length = 0;
    while(path_length < sizeof(request.path) && request.path[path_length])
        path_length++;
    if(request.version != AUDIO_PROTOCOL_VERSION || path_length == sizeof(request.path))
        reply.status = -EINVAL;
    else if(request.operation == AUDIO_PLAY)
        reply.status = play(request.path);
    else if(request.operation == AUDIO_STOP) {
        stop_player();
        current[0] = 0;
    } else if(request.operation == AUDIO_SET_VOLUME)
        reply.status = set_volume(&request);
    else if(request.operation != AUDIO_STATUS)
        reply.status = -EINVAL;
    reply.state = state;
    reply.exit_code = exit_code;
    pcm_volume_t volume;
    reply.volume = -1;
    if(volume_ioctl(PCM_GET_VOLUME, &volume) == 0) {
        reply.volume = (int32_t)volume.volume;
        reply.muted = volume.muted;
    }
    memcpy(reply.path, current, sizeof(reply.path));
    memcpy(reply.error, player_error, sizeof(reply.error));
    return mx_channel_write(channel, &reply, sizeof(reply), NULL, 0) == MX_OK;
}

int main(void) {
    for(unsigned i = 0; i < AUDIO_CLIENTS; i++)
        clients[i] = MX_HANDLE_INVALID;
    mx_handle_t root, service;
    mx_status_t st = mx_svc_root(&root);
    if(st == MX_OK)
        st = mx_svc_register(root, AUDIO_SERVICE_NAME, &service);
    if(st != MX_OK) {
        fprintf(stderr, "audiod: cannot register service: %s\n", strerror(-st));
        return 1;
    }
    printf("audiod: registered audio service\n");
    for(;;) {
        mx_waitset_t waitset;
        mx_wait_result_t results[AUDIO_CLIENTS + 1];
        uint32_t count = 0;
        mx_waitset_init(&waitset);
        mx_waitset_add(&waitset, service, MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0);
        for(unsigned i = 0; i < AUDIO_CLIENTS; i++)
            if(clients[i] != MX_HANDLE_INVALID)
                mx_waitset_add(&waitset, clients[i], MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, i + 1);
        st = mx_waitset_wait(&waitset, MX_MSEC(100), results, AUDIO_CLIENTS + 1, &count);
        if(st != MX_OK && st != MX_ERR_TIMED_OUT && st != MX_ERR_INTERRUPTED)
            break;
        reap_player();
        if(mx_object_wait_one(service, MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK)
            break;
        for(;;) {
            mx_handle_t channel;
            if(mx_svc_accept(service, 0, &channel) != MX_OK)
                break;
            unsigned i;
            for(i = 0; i < AUDIO_CLIENTS && clients[i] != MX_HANDLE_INVALID; i++)
                ;
            if(i == AUDIO_CLIENTS)
                mx_handle_close(channel);
            else
                clients[i] = channel;
        }
        for(unsigned i = 0; i < AUDIO_CLIENTS; i++) {
            if(clients[i] == MX_HANDLE_INVALID)
                continue;
            mx_signals_t pending = 0;
            if(mx_object_wait_one(clients[i], MX_SIGNAL_READABLE | MX_SIGNAL_PEER_CLOSED, 0, &pending) != MX_OK)
                continue;
            if(((pending & MX_SIGNAL_READABLE) && !serve(clients[i])) ||
               mx_object_wait_one(clients[i], MX_SIGNAL_PEER_CLOSED, 0, NULL) == MX_OK) {
                mx_handle_close(clients[i]);
                clients[i] = MX_HANDLE_INVALID;
            }
        }
    }
    stop_player();
    return 1;
}
