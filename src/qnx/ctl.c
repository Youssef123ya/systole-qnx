/*
 * Systole - ctl.c: control-channel client (name_open + MsgSend).
 */
#include "systole/ctl.h"
#include "systole/common.h"
#include "systole/proto.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

int ctl_send(const char *cmd, char *reply, size_t reply_len)
{
    int coid = name_open(CTL_NAME, 0);
    if (coid == -1) {
        snprintf(reply, reply_len, "supervisord not reachable (%s)", strerror(errno));
        return -1;
    }
    ctl_req_t req;                     /* on the stack: gatewayd calls this from several threads */
    ctl_rep_t rep;
    memset(&req, 0, sizeof req);
    memset(&rep, 0, sizeof rep);
    req.type = CTL_MSG_TYPE;
    sys_strlcpy(req.text, cmd, sizeof req.text);
    long r = MsgSend(coid, &req, sizeof req, &rep, sizeof rep);
    int err = errno;
    name_close(coid);
    if (r == -1) {
        snprintf(reply, reply_len, "MsgSend failed (%s)", strerror(err));
        return -1;
    }
    sys_strlcpy(reply, rep.text, reply_len);
    return rep.status;
}
