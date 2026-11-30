/*
 * Systole - proto.h: control-channel protocol (QNX native message passing).
 *
 * supervisord registers "systole_ctl" with name_attach(); systolectl and gatewayd connect with
 * name_open() and send a request with MsgSend(). The client blocks until supervisord replies, and
 * the server thread runs at the client's priority for the duration (priority inheritance).
 */
#ifndef SYSTOLE_PROTO_H
#define SYSTOLE_PROTO_H

#include <stdint.h>
#ifdef __QNX__
#include <sys/neutrino.h>
#endif

#define CTL_NAME      "systole_ctl"
#define CTL_MSG_TYPE  0x5359u          /* above _IO_MAX so it never collides with resmgr messages */
#define CTL_TEXT_MAX  120
#define CTL_REPLY_MAX 1024

typedef struct {
    uint16_t type;                     /* CTL_MSG_TYPE                     */
    uint16_t subtype;                  /* reserved                         */
    char     text[CTL_TEXT_MAX];       /* e.g. "scenario afib", "kill vitalsd" */
} ctl_req_t;

typedef struct {
    int32_t status;                    /* 0 = ok, else errno-style         */
    char    text[CTL_REPLY_MAX];
} ctl_rep_t;

/* pulse codes used inside the daemons */
#define PULSE_TICK      (_PULSE_CODE_MINAVAIL + 0)
#define PULSE_CHILD     (_PULSE_CODE_MINAVAIL + 1)
#define PULSE_WATCHDOG  (_PULSE_CODE_MINAVAIL + 2)
#define PULSE_QUIT      (_PULSE_CODE_MINAVAIL + 3)

/* /dev/ecg0 binary read format: header followed by `count` ecg_sample_t records */
typedef struct {
    uint32_t count;                    /* samples that follow                      */
    uint32_t dropped;                  /* samples lost since the previous read     */
    uint32_t head;                     /* sensor's total sample count              */
    uint32_t frozen;                   /* sensor fault injected                    */
} ecg_read_hdr_t;

#endif
