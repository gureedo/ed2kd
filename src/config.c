#include "server.h"
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <ini.h>

#include "log.h"
#include "ed2k_proto.h"
#include "config.h"
#include "util.h"

#define CFG_DEFAULT_PATH "ed2kd.conf"
#define SERVER_VERSION_MSG "server version " ED2KD_VER_STR " (ed2kd)"

enum cfg_key {
    CFG_LISTEN_ADDR,
    CFG_LISTEN_PORT,
    CFG_LISTEN_BACKLOG,
    CFG_WELCOME_MESSAGE,
    CFG_SERVER_HASH,
    CFG_SERVER_NAME,
    CFG_SERVER_DESCR,
    CFG_ALLOW_LOWID,
    CFG_PORTCHECK_TIMEOUT,
    CFG_STATUS_NOTIFY_INTERVAL,
    CFG_MAX_CLIENTS,
    CFG_MAX_FILES,
    CFG_MAX_FILES_PER_CLIENT,
    CFG_MAX_OFFERS_LIMIT,
    CFG_MAX_SEARCHES_LIMIT,
    CFG_KEY_COUNT
};

static const struct {
    const char *name;
    bool required;
} s_keys[CFG_KEY_COUNT] = {
        [CFG_LISTEN_ADDR] = {"listen_addr", true},
        [CFG_LISTEN_PORT] = {"listen_port", true},
        [CFG_LISTEN_BACKLOG] = {"listen_backlog", true},
        [CFG_WELCOME_MESSAGE] = {"welcome_message", false},
        [CFG_SERVER_HASH] = {"server_hash", true},
        [CFG_SERVER_NAME] = {"server_name", false},
        [CFG_SERVER_DESCR] = {"server_descr", false},
        [CFG_ALLOW_LOWID] = {"allow_lowid", true},
        [CFG_PORTCHECK_TIMEOUT] = {"portcheck_timeout", true},
        [CFG_STATUS_NOTIFY_INTERVAL] = {"status_notify_interval", true},
        [CFG_MAX_CLIENTS] = {"max_clients", true},
        [CFG_MAX_FILES] = {"max_files", true},
        [CFG_MAX_FILES_PER_CLIENT] = {"max_files_per_client", true},
        [CFG_MAX_OFFERS_LIMIT] = {"max_offers_limit", true},
        [CFG_MAX_SEARCHES_LIMIT] = {"max_searches_limit", true},
};

struct cfg_context {
    struct server_config *cfg;
    bool seen[CFG_KEY_COUNT];
};

/* parses non-negative decimal integer, returns true on success */
static bool parse_int(const char *str, long max, int *val)
{
    char *end;
    long res;

    errno = 0;
    res = strtol(str, &end, 10);
    if (end == str || *end || errno || res < 0 || res > max)
        return false;

    *val = (int) res;
    return true;
}

/* inih callback, returns non-zero on success */
static int config_handler(void *user, const char *section, const char *name, const char *value)
{
    struct cfg_context *ctx = (struct cfg_context *) user;
    struct server_config *cfg = ctx->cfg;
    int key, val = 0;
    bool ok = true;

    for (key = 0; key < CFG_KEY_COUNT; ++key) {
        if (!*section && 0 == strcmp(s_keys[key].name, name))
            break;
    }

    switch (key) {
        case CFG_LISTEN_ADDR:
            free(cfg->listen_addr);
            cfg->listen_addr = strdup(value);
            ok = NULL != cfg->listen_addr;
            break;

        case CFG_WELCOME_MESSAGE:
            evutil_snprintf(cfg->welcome_msg, sizeof(cfg->welcome_msg), "%s\n%s", SERVER_VERSION_MSG, value);
            cfg->welcome_msg_len = strlen(cfg->welcome_msg);
            break;

        case CFG_SERVER_HASH:
            ok = ED2K_HASH_SIZE * 2 == strlen(value) && 0 == hex2bin(value, cfg->hash, ED2K_HASH_SIZE);
            break;

        case CFG_SERVER_NAME:
            cfg->server_name_len = copy_str(cfg->server_name, sizeof(cfg->server_name), value);
            break;

        case CFG_SERVER_DESCR:
            cfg->server_descr_len = copy_str(cfg->server_descr, sizeof(cfg->server_descr), value);
            break;

        case CFG_LISTEN_PORT:
            ok = parse_int(value, UINT16_MAX, &val);
            cfg->listen_port = (uint16_t) val;
            break;

        case CFG_KEY_COUNT:
            ED2KD_LOGWRN("config: unknown option '%s' ignored", name);
            return 1;

        default:
            ok = parse_int(value, INT_MAX, &val);
            switch (key) {
                case CFG_LISTEN_BACKLOG:
                    cfg->listen_backlog = val;
                    break;
                case CFG_ALLOW_LOWID:
                    cfg->allow_lowid = (val != 0);
                    break;
                case CFG_PORTCHECK_TIMEOUT:
                    msec_to_timeval(val, &cfg->portcheck_timeout_tv);
                    break;
                case CFG_STATUS_NOTIFY_INTERVAL:
                    msec_to_timeval(val, &cfg->status_notify_tv);
                    break;
                case CFG_MAX_CLIENTS:
                    cfg->max_clients = val;
                    break;
                case CFG_MAX_FILES:
                    cfg->max_files = val;
                    break;
                case CFG_MAX_FILES_PER_CLIENT:
                    cfg->max_files_per_client = val;
                    break;
                case CFG_MAX_OFFERS_LIMIT:
                    cfg->max_offers_limit = val;
                    break;
                case CFG_MAX_SEARCHES_LIMIT:
                    cfg->max_searches_limit = val;
                    break;
            }
            break;
    }

    ctx->seen[key] = true;
    if (!ok)
        ED2KD_LOGERR("config: invalid value '%s' for %s", value, name);

    return ok;
}

bool server_load_config(const char *path)
{
    struct cfg_context ctx;
    struct server_config *cfg;
    int key, err;
    bool ret = true;

    memset(&ctx, 0, sizeof(ctx));
    cfg = ctx.cfg = (struct server_config *) calloc(1, sizeof(*cfg));
    if (NULL == cfg)
        return false;

    if (NULL == path) {
        path = CFG_DEFAULT_PATH;
    }

    /* default welcome message, extended by welcome_message option */
    cfg->welcome_msg_len = copy_str(cfg->welcome_msg, sizeof(cfg->welcome_msg), SERVER_VERSION_MSG);

    err = ini_parse(path, config_handler, &ctx);
    if (err < 0) {
        ED2KD_LOGERR("config: failed to read %s", path);
        ret = false;
    } else if (err > 0) {
        ED2KD_LOGERR("config: failed to parse %s (error at line %d)", path, err);
        ret = false;
    } else {
        for (key = 0; key < CFG_KEY_COUNT; ++key) {
            if (s_keys[key].required && !ctx.seen[key]) {
                ED2KD_LOGERR("config: %s missing", s_keys[key].name);
                ret = false;
            }
        }
    }

    if (!ret) {
        free(cfg->listen_addr);
        free(cfg);
        return false;
    }

    cfg->srv_tcp_flags = SRV_TCPFLG_COMPRESSION | SRV_TCPFLG_TYPETAGINTEGER | SRV_TCPFLG_LARGEFILES;
    evutil_inet_pton(AF_INET, cfg->listen_addr, &cfg->listen_addr_inaddr);
    g_srv.cfg = cfg;

    return true;
}

void server_free_config(void)
{
    struct server_config *cfg = (struct server_config *) g_srv.cfg;
    g_srv.cfg = NULL;
    free(cfg->listen_addr);
    free(cfg);
}
