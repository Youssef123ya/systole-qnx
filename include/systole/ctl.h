/*
 * Systole - ctl.h: client side of the supervisord control channel.
 */
#ifndef SYSTOLE_CTL_H
#define SYSTOLE_CTL_H

#include <stddef.h>

/* Send a text command to supervisord and wait for its reply. Returns the reply status
 * (0 = ok) or -1 if supervisord could not be reached. */
int ctl_send(const char *cmd, char *reply, size_t reply_len);

#endif
