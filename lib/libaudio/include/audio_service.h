#ifndef AUDIO_SERVICE_H
#define AUDIO_SERVICE_H

#include <libsys.h>

#define AUDIO_SERVICE_NAME "audio"
#define AUDIO_PATH_SIZE 512
#define AUDIO_PROTOCOL_VERSION 2
#define AUDIO_ERROR_SIZE 160

enum { AUDIO_STATUS = 1, AUDIO_PLAY, AUDIO_STOP };
enum { AUDIO_IDLE, AUDIO_PLAYING, AUDIO_FINISHED, AUDIO_FAILED };

typedef struct {
    uint32_t version;
    uint32_t operation;
    char path[AUDIO_PATH_SIZE];
} audio_request_t;

typedef struct {
    uint32_t version;
    uint32_t operation;
    int32_t status;
    uint32_t state;
    int32_t exit_code;
    char path[AUDIO_PATH_SIZE];
    char error[AUDIO_ERROR_SIZE];
} audio_reply_t;

mx_status_t audio_connect(mx_handle_t *channel);
mx_status_t audio_call(mx_handle_t channel, uint32_t operation, const char *path,
                       audio_reply_t *reply);

#endif
