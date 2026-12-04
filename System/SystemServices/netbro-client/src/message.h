#ifndef NETBRO_CLIENT_MESSAGE_H
#define NETBRO_CLIENT_MESSAGE_H

#include <punos/syscall/types.h>

struct Message {
    char type[65];
    char request_id[65];
    char session_id[65];
    u64 revision;
    int has_revision;
};

/* Parse a complete JSON object, retaining only NetBro's routing fields.
 * Missing, duplicate, or ill-typed fields are reported as absent. */
int message_parse(const char *data, size_t length, struct Message *out);

#endif
