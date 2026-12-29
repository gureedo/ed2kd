#pragma once

// everything the server headers include has to be included beforehand,
// it must not end up in the extern "C" block below
#include <threads.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <time.h>
#ifdef _WIN32
#include <malloc.h>
#else
#include <alloca.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#endif

#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <event2/event.h>
#include <event2/listener.h>
#include <event2/util.h>
#include <uthash.h>

extern "C" {
#include "client.h"
#include "config.h"
#include "db.h"
#include "ed2k_proto.h"
#include "job.h"
#include "packet.h"
#include "portcheck.h"
#include "server.h"
#include "util.h"
}
