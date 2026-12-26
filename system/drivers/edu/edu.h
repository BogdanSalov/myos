#ifndef EDU_H
#define EDU_H

#include <stdint.h>

/*
 * Requests of the class "edu" (driver_client.h carries them)
 */
#define EDU_OP_NOP          0       // only an answer
#define EDU_OP_FACTORIAL    1       // arg[0]: n -> value: n! in 32 bits
#define EDU_OP_INTERRUPT    2       // the device interrupts -> the answer
// The device reads arg[2] bytes of a buffer into its own memory, then writes them
// to another place. arg[0], arg[1]: from and to, EDU_PLACE(buffer id, offset), each in one page
#define EDU_OP_COPY         3
#define EDU_PLACE(id, off)  ((uint64_t) (id) << 32 | (uint32_t) (off))

typedef struct edu_request {
    uint32_t id;                    // for the client: comes back in the reply
    uint32_t op;
    uint64_t arg[3];
} edu_request_t;

typedef struct edu_reply {
    uint32_t id;
    int32_t status;
    uint64_t value;
} edu_reply_t;

#endif
