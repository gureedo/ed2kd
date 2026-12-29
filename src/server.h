#pragma once

/**
@file server.h General server configuration variables and routines
*/

#include <stdbool.h>
#include <stdint.h>
#include <threads.h>
#include <event2/util.h> /* struct timeval */
#include "job.h"
#include <stdatomic.h>

struct event_base;
struct evconnlistener;
struct bufferevent;
struct client;

#define MAX_WELCOMEMSG_LEN        1024
#define MAX_SERVER_NAME_LEN        64
#define MAX_SERVER_DESCR_LEN            64
#define MAX_SEARCH_FILES                200
#define MAX_SEARCH_NODES                256
#define MAX_PACKET_SIZE                 (300*1024)

struct server_config {
    /* listen ip address */
    char *listen_addr;

    /* listen ip address (parsed) */
    uint32_t listen_addr_inaddr;

    /* listen port */
    uint16_t listen_port;

    /* listen backlog */
    int listen_backlog;

    /* server hash */
    unsigned char hash[16];

    /* server TCP capabilities flags */
    uint32_t srv_tcp_flags;

    /* welcome message length */
    size_t welcome_msg_len;
    /* welcome message */
    char welcome_msg[MAX_WELCOMEMSG_LEN + 1];

    /* server name length */
    size_t server_name_len;
    /* server name */
    char server_name[MAX_SERVER_NAME_LEN + 1];

    /* server description length */
    size_t server_descr_len;
    /* server description */
    char server_descr[MAX_SERVER_DESCR_LEN + 1];

    /* port check timeout */
    struct timeval portcheck_timeout_tv;

    /* server status sending interval */
    struct timeval status_notify_tv;

    /* maximum connected clients */
    size_t max_clients;

    /* maximum shared files */
    size_t max_files;

    /* maximum shared files per client */
    size_t max_files_per_client;

    /* maximum offers limit */
    size_t max_offers_limit;

    /* maximum searches limit */
    size_t max_searches_limit;

    /* allow lowid clients flag */
    bool allow_lowid:1;
};

struct server_instance {
    /* general event base */
    struct event_base *evbase_tcp;
    /* login event base */
    struct event_base *evbase_main;
    /* tcp connection listener */
    struct evconnlistener *tcp_listener;
    /* server configuration loaded from file */
    const struct server_config *cfg;
    /* working threads count */
    size_t thread_count;
    /* connected users count */
    _Atomic(uint32_t) user_count;
    /* shared files count */
    _Atomic(uint32_t) file_count;
    /* lowid counter */
    _Atomic(uint32_t) lowid_counter;

    /* termination flag */
    _Atomic(uint32_t) terminate;
    /* job queue mutex */
    mtx_t job_mutex;
    /* job access condition */
    cnd_t job_cond;
    /* job queue */
    struct job *jqueue;

    /* common timeval for port check timeout */
    const struct timeval *portcheck_timeout_tv;
    /* common server status notify interval */
    const struct timeval *status_notify_tv;
};

extern struct server_instance g_srv;

/**
@brief loads server configuration from given file
@param path full or relative path to configuration file
@return true on success
*/
bool server_load_config(const char *path);

/**
@brief frees server configuration
*/
void server_free_config(void);

/**
@brief start main loop and accept incoming connections
@return true on success
*/
bool server_listen(void);

/**
@brief breaks all running event loops
*/
void server_stop(void);

/**
@param arg
@return
*/
int server_base_worker(void *arg);

/**
@param ctx
@return
*/
int server_job_worker(void *ctx);

/**
@param job
*/
void server_add_job(struct job *job);

/**
@brief process all complete packets received from client
*/
void server_read(struct client *clnt);

void server_event(struct client *clnt, short events);
