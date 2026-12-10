// SPDX-License-Identifier: Apache-2.0
#pragma once
#include "xhttp.h"

// Private to the product browser and the SDK objects it links. No syscall ABI.
typedef struct XHttpTransportTrace
{
    unsigned long long tls_wire_rx, tls_read_waits, remaining;
    unsigned int family, local_port, peer_port, events, socket_state;
    unsigned int http_buffered, request_sent, request_size, tls_buffered, tls_want;
    int transport_error, query_result;
} XHttpTransportTrace;

#ifdef __cplusplus
extern "C" {
#endif
XNetResult xapi_HttpGetTransportTrace(XHttpHandle handle, XHttpTransportTrace *trace);
#ifdef __cplusplus
}
#endif
