#ifndef PUNOS_LOCATIONSERV_WIRE_H
#define PUNOS_LOCATIONSERV_WIRE_H

#include <special/ipc.h>

#define LOC_GET_FIX            1u
#define LOC_GET_FIX_RESULT     2u
#define LOC_SUBSCRIBE          3u
#define LOC_SUBSCRIBE_RESULT   4u
#define LOC_UNSUBSCRIBE        5u
#define LOC_UNSUBSCRIBE_RESULT 6u
#define LOC_UPDATE             7u
#define LOC_FIX_LOST           8u
#define LOC_ERROR              9u

#define LOC_PROTOCOL_VERSION   1u

#define LOC_STATE_DISCONNECTED 0u
#define LOC_STATE_NO_FIX       1u
#define LOC_STATE_VALID        2u

#define LOC_FIX_SIZE           26u
#define LOC_FIX_RESULT_SIZE    30u

#endif
