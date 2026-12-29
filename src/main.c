#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <signal.h>

#include <parg.h>
#include <event2/event.h>
#include <event2/thread.h>
#include <event2/listener.h>

#include "config.h"
#include "util.h"
#include "log.h"
#include "ed2k_proto.h"
#include "server.h"
#include "db.h"

struct server_instance g_srv;

// command line options
static const char *optString = "vhg";
static const struct parg_option longOpts[] = {
        {"version", PARG_NOARG, NULL, 'v'},
        {"help", PARG_NOARG, NULL, 'h'},
        {"genhash", PARG_NOARG, NULL, 'g'},
        {NULL, PARG_NOARG, NULL, 0}
};

static void display_version(void)
{
    puts(
            "ed2kd v" ED2KD_VER_STR "\n"
                    "Build on: "__DATE__ " " __TIME__
    );
}

static void display_usage(void)
{
    puts(
            "Options:\n"
                    "--help, -h\tshow this help\n"
                    "--version, -v\tprint version\n"
                    "--genhash, -g\tgenerate random ed2k hash"
    );
}

static void sigint_cb(evutil_socket_t fd, short what, void *ctx)
{
    (void) fd;
    (void) what;
    (void) ctx;
    ED2KD_LOGNFO("caught SIGINT, terminating...");
    server_stop();
}

static void display_libevent_info(void)
{
    int i;
    const char **methods = event_get_supported_methods();
    if (NULL == methods) {
        ED2KD_LOGERR("failed to get supported libevent methods");
        return;
    }
    ED2KD_LOGNFO("using libevent %s. available methods are:", event_get_version());
    for (i = 0; methods[i] != NULL; ++i) {
        ED2KD_LOGNFO("    %s", methods[i]);
    }
}

int main(int argc, char *argv[])
{
    size_t i;
    int ret, opt, exit_code = EXIT_SUCCESS;
    struct event *evsig_int;
    struct parg_state ps;
    thrd_t tcp_thread, *job_threads;

#ifdef _WIN32
    {
        WSADATA wsa_data;
        if (0 != WSAStartup(MAKEWORD(2, 2), &wsa_data)) {
            ED2KD_LOGERR("WSAStartup failed");
            return EXIT_FAILURE;
        }
    }
#endif

    if (evutil_secure_rng_init() < 0) {
        ED2KD_LOGERR("failed to seed random number generator");
        return EXIT_FAILURE;
    }

    /* parse command line arguments */
    parg_init(&ps);
    opt = parg_getopt_long(&ps, argc, argv, optString, longOpts, NULL);
    while (opt != -1) {
        switch (opt) {
            case 'v':
                display_version();
                return EXIT_SUCCESS;

            case 'g': {
                unsigned char hash[ED2K_HASH_SIZE];
                char hex_hash[sizeof(hash) * 2 + 1];
                get_random_user_hash(hash);
                bin2hex(hash, hex_hash, sizeof(hex_hash));
                puts(hex_hash);
                return EXIT_SUCCESS;
            }

            case 'h':
                display_usage();
                return EXIT_SUCCESS;

            case 1: // ignore non-option arguments
                break;

            default:
                fprintf(stderr, "%s: unknown option or missing argument: %s\n", argv[0], argv[ps.optind - 1]);
                return EXIT_FAILURE;
        }
        opt = parg_getopt_long(&ps, argc, argv, optString, longOpts, NULL);
    }

    if (!server_load_config(NULL)) {
        ED2KD_LOGERR("failed to load configuration file");
        return EXIT_FAILURE;
    }

    display_libevent_info();

#ifdef _WIN32
    ret = evthread_use_windows_threads();
#else
    ret = evthread_use_pthreads();
#endif
    if (ret < 0) {
        ED2KD_LOGERR("failed to init libevent threading model");
        return EXIT_FAILURE;
    }

    g_srv.evbase_main = event_base_new();
    if (NULL == g_srv.evbase_main) {
        ED2KD_LOGERR("failed to create main event loop");
        return EXIT_FAILURE;
    }
    g_srv.evbase_tcp = event_base_new();
    if (NULL == g_srv.evbase_tcp) {
        ED2KD_LOGERR("failed to create tcp event loop");
        return EXIT_FAILURE;
    }

    evsig_int = evsignal_new(g_srv.evbase_main, SIGINT, sigint_cb, NULL);
    evsignal_add(evsig_int, NULL);

    // common timers timevals
    g_srv.portcheck_timeout_tv = event_base_init_common_timeout(g_srv.evbase_tcp, &g_srv.cfg->portcheck_timeout_tv);
    g_srv.status_notify_tv = event_base_init_common_timeout(g_srv.evbase_tcp, &g_srv.cfg->status_notify_tv);

    if (!db_create()) {
        ED2KD_LOGERR("failed to create database");
        return EXIT_FAILURE;
    }

    g_srv.thread_count = get_cpu_count() + 1;

    cnd_init(&g_srv.job_cond);
    mtx_init(&g_srv.job_mutex, mtx_plain);
    g_srv.jqueue = NULL;

    job_threads = (thrd_t *) malloc(g_srv.thread_count * sizeof(*job_threads));

    // start tcp worker threads
    for (i = 0; i < g_srv.thread_count; ++i) {
        thrd_create(&job_threads[i], server_job_worker, NULL);
    }

    // start tcp dispatch thread
    thrd_create(&tcp_thread, server_base_worker, g_srv.evbase_tcp);

    // start tcp listen loop
    if (!server_listen()) {
        ED2KD_LOGERR("failed to start server listener");
        exit_code = EXIT_FAILURE;
        server_stop();
    }

    thrd_join(tcp_thread, NULL);

    for (i = 0; i < g_srv.thread_count; ++i) {
        thrd_join(job_threads[i], NULL);
    }

    free(job_threads);

    cnd_destroy(&g_srv.job_cond);
    mtx_destroy(&g_srv.job_mutex);

    // todo: free job queue items

    if (g_srv.tcp_listener)
        evconnlistener_free(g_srv.tcp_listener);
    event_free(evsig_int);
    event_base_free(g_srv.evbase_tcp);
    event_base_free(g_srv.evbase_main);

    if (!db_destroy()) {
        ED2KD_LOGERR("failed to destroy database");
    }

    server_free_config();

    return exit_code;
}
