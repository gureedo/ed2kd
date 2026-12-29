#include "server.h"
#include <assert.h>
#include <stdlib.h>
#include <string.h>
#include <event2/event.h>
#include <event2/buffer.h>
#include <event2/bufferevent.h>
#include <utlist.h>
#include <zlib.h>

#include "ed2k_proto.h"
#include "packet.h"
#include "client.h"
#include "portcheck.h"
#include "db.h"
#include "log.h"

int server_base_worker(void *arg)
{
    struct event_base *evbase = (struct event_base *) arg;

    if (event_base_loop(evbase, EVLOOP_NO_EXIT_ON_EMPTY) < 0) {
        ED2KD_LOGERR("loop finished with error");
        return 1;
    }

    return 0;
}

void server_add_job(struct job *job)
{
    mtx_lock(&g_srv.job_mutex);
    client_addref(job->clnt);
    DL_APPEND(g_srv.jqueue, job);
    mtx_unlock(&g_srv.job_mutex);
    cnd_signal(&g_srv.job_cond);
}

static bool process_login_request(struct packet_buffer *pb, struct client *clnt)
{
    uint32_t tag_count;

    // user hash 16b
    PB_MEMCPY(pb, clnt->hash, sizeof clnt->hash);

    // user id 4b
    PB_SEEK(pb, sizeof(uint32_t));

    // user port 2b
    PB_READ_UINT16(pb, clnt->port);

    // tag count 4b
    PB_READ_UINT32(pb, tag_count);

    for (; tag_count > 0; --tag_count) {
        const struct tag_header *tag_hdr = (struct tag_header *) pb->ptr;

        PB_CHECK(PB_HAS(pb, sizeof(*tag_hdr)));

        // no new tags allowed here
        PB_CHECK((tag_hdr->type & 0x80) == 0);

        // only int-based tag names
        PB_CHECK(1 == tag_hdr->name_len);

        PB_SKIP_TAGHDR(pb, tag_hdr);

        switch (*tag_hdr->name) {
            case TN_NAME: {
                PB_CHECK(TT_STRING == tag_hdr->type);
                clnt->nick_len = MAX_NICK_LEN;
                PB_READ_STRING(pb, clnt->nick, clnt->nick_len);
                clnt->nick[clnt->nick_len] = 0;
                break;
            }

            case TN_PORT:
                PB_CHECK(TT_UINT16 == tag_hdr->type);
                PB_READ_UINT16(pb, clnt->port);
                break;

            case TN_VERSION: {
                uint32_t ver;
                PB_CHECK(TT_UINT32 == tag_hdr->type);
                PB_READ_UINT32(pb, ver);
                PB_CHECK(EDONKEYVERSION == ver);
                break;
            }

            case TN_SERVER_FLAGS:
                PB_CHECK(TT_UINT32 == tag_hdr->type);
                PB_READ_UINT32(pb, clnt->tcp_flags);
                break;

            case TN_EMULE_VERSION: {
                uint32_t emule_ver;
                (void) emule_ver;
                PB_CHECK(TT_UINT32 == tag_hdr->type);
                PB_READ_UINT32(pb, emule_ver);
                break;
            }

            default:
                PB_CHECK(0);
        }
    }

    // todo: search already connected with same ip:port

    client_portcheck_start(clnt);

    return true;

    malformed:
    return false;
}

static bool is_tag_name(const struct tag_header *tag_hdr, const char *name)
{
    return strlen(name) == tag_hdr->name_len && 0 == memcmp(name, tag_hdr->name, tag_hdr->name_len);
}

static bool process_offer_files(struct packet_buffer *pb, struct client *clnt)
{
    size_t i;
    uint32_t count;
    struct pub_file *files = NULL, *cur_file;

    PB_READ_UINT32(pb, count);
    PB_CHECK(count <= 200);

    i = count;
    // todo: limit total files count on server

    cur_file = files = (struct pub_file *) calloc(count, sizeof(*files));

    while (i-- > 0) {
        uint32_t tag_count, id;
        uint16_t port;

        PB_MEMCPY(pb, cur_file->hash, sizeof(cur_file->hash));

        PB_READ_UINT32(pb, id);
        PB_READ_UINT16(pb, port);

        if ((0xfbfbfbfb == id) && (0xfbfb == port)) {
            cur_file->complete = 1;
        }

        PB_READ_UINT32(pb, tag_count);

        for (; tag_count > 0; --tag_count) {
            struct tag_header *tag_hdr = (struct tag_header *) pb->ptr;

            PB_CHECK(PB_HAS(pb, sizeof(*tag_hdr)));

            // todo: new tags support
            PB_CHECK((tag_hdr->type & 0x80) == 0);

            PB_CHECK(tag_hdr->name_len > 0);

            PB_SKIP_TAGHDR(pb, tag_hdr);

            // string-named tags
            if (tag_hdr->name_len > 1) {
                if (is_tag_name(tag_hdr, TNS_MEDIA_LENGTH)) {
                    if (TT_UINT32 == tag_hdr->type) {
                        PB_READ_UINT32(pb, cur_file->media_length);
                    } else if (TT_STRING == tag_hdr->type) {
                        // todo: support string values ( hh:mm:ss )
                        uint16_t len;
                        PB_READ_UINT16(pb, len);
                        PB_SEEK(pb, len);
                    } else {
                        PB_CHECK(0);
                    }
                } else if (is_tag_name(tag_hdr, TNS_MEDIA_BITRATE)) {
                    PB_CHECK(TT_UINT32 == tag_hdr->type);
                    PB_READ_UINT32(pb, cur_file->media_bitrate);
                } else if (is_tag_name(tag_hdr, TNS_MEDIA_CODEC)) {
                    uint16_t len = MAX_MCODEC_LEN;
                    PB_CHECK(TT_STRING == tag_hdr->type);
                    PB_READ_STRING(pb, cur_file->media_codec, len);
                    cur_file->media_codec[len] = 0;
                    cur_file->media_codec_len = len;
                } else {
                    PB_CHECK(0);
                }
            } else {
                switch (*tag_hdr->name) {

                    case TN_FILENAME:
                        PB_CHECK(TT_STRING == tag_hdr->type);
                        cur_file->name_len = MAX_FILENAME_LEN;
                        PB_READ_STRING(pb, cur_file->name, cur_file->name_len);
                        cur_file->name[cur_file->name_len] = 0;
                        break;

                    // low and high parts come in any order
                    case TN_FILESIZE: {
                        uint32_t size_lo;
                        PB_CHECK(TT_UINT32 == tag_hdr->type);
                        PB_READ_UINT32(pb, size_lo);
                        cur_file->size = (cur_file->size & ~(uint64_t) UINT32_MAX) | size_lo;
                        break;
                    }

                    case TN_FILESIZE_HI: {
                        uint32_t size_hi;
                        PB_CHECK(TT_UINT32 == tag_hdr->type);
                        PB_READ_UINT32(pb, size_hi);
                        cur_file->size = (uint64_t) size_hi << 32 | (cur_file->size & UINT32_MAX);
                        break;
                    }

                    case TN_FILERATING:
                        PB_CHECK(TT_UINT32 == tag_hdr->type);
                        PB_READ_UINT32(pb, cur_file->rating);
                        if (cur_file->rating > 5) {
                            cur_file->rating = 5;
                        }
                        break;

                    case TN_FILETYPE:
                        if (TT_UINT32 == tag_hdr->type) {
                            PB_READ_UINT32(pb, cur_file->type);
                        } else if (TT_STRING == tag_hdr->type) {
                            uint16_t len;
                            PB_READ_UINT16(pb, len);
                            cur_file->type = get_ed2k_file_type((const char *) pb->ptr, len);
                            PB_SEEK(pb, len);
                        } else {
                            PB_CHECK(0);
                        }
                        break;

                    default:
                        PB_CHECK(0);
                }
            }
        }

        cur_file++;
    }

    client_share_files(clnt, files, count);
    free(files);

    return true;

    malformed:
    free(files);
    return false;
}

static bool process_search_request(struct packet_buffer *pb, struct client *clnt)
{
    struct search_node *n, root;
    size_t node_count = 1;
    n = &root;

    memset(&root, 0, sizeof(root));

    while (n) {
        if ((ST_AND <= n->type) && (ST_NOT >= n->type)) {
            if (!n->left) {
                struct search_node *new_node;
                PB_CHECK(node_count++ < MAX_SEARCH_NODES);
                new_node = (struct search_node *) alloca(sizeof(struct search_node));
                memset(new_node, 0, sizeof(struct search_node));
                new_node->parent = n;
                n->left = new_node;
                n = new_node;
                continue;
            } else if (!n->right) {
                struct search_node *new_node;
                PB_CHECK(node_count++ < MAX_SEARCH_NODES);
                new_node = (struct search_node *) alloca(sizeof(struct search_node));
                memset(new_node, 0, sizeof(struct search_node));
                new_node->parent = n;
                n->right = new_node;
                n = new_node;
                continue;
            } else if (n->left->string_term && n->right->string_term) {
                n->string_term = 1;
            }
        } else if (ST_EMPTY == n->type) {
            // the shortest node is longer than operator code
            PB_CHECK(PB_HAS(pb, sizeof(uint16_t)));

            if (SO_AND == PB_PTR_UINT16(pb)) {
                n->type = ST_AND;
                PB_SEEK(pb, sizeof(uint16_t));
                continue;

            } else if (SO_OR == PB_PTR_UINT16(pb)) {
                n->type = ST_OR;
                PB_SEEK(pb, sizeof(uint16_t));
                continue;

            } else if (SO_NOT == PB_PTR_UINT16(pb)) {
                n->type = ST_NOT;
                PB_SEEK(pb, sizeof(uint16_t));
                continue;

            } else if (SO_STRING_TERM == PB_PTR_UINT8(pb)) {
                n->type = ST_STRING;
                PB_SEEK(pb, 1);
                PB_READ_UINT16(pb, n->str_len);
                n->str_val = (const char *) pb->ptr;
                PB_SEEK(pb, n->str_len);
                n->string_term = 1;

            } else if (SO_STRING_CONSTR == PB_PTR_UINT8(pb)) {
                uint16_t tail1;
                uint8_t tail2;
                PB_SEEK(pb, 1);
                PB_READ_UINT16(pb, n->str_len);
                n->str_val = (const char *) pb->ptr;
                PB_SEEK(pb, n->str_len);
                PB_READ_UINT16(pb, tail1);
                PB_READ_UINT8(pb, tail2);
                // todo: add macro for this magic constants
                if ((0x0001 == tail1) && (0x04 == tail2)) {
                    n->type = ST_EXTENSION;
                } else if ((0x0001 == tail1) && (0xd5 == tail2)) {
                    n->type = ST_CODEC;
                } else if ((0x0001 == tail1) && (0x03 == tail2)) {
                    n->type = ST_TYPE;
                } else {
                    PB_CHECK(0);
                }

            } else if ((SO_UINT32 == PB_PTR_UINT8(pb)) || (SO_UINT64 == PB_PTR_UINT8(pb))) {
                uint32_t constr;
                uint8_t type;
                PB_READ_UINT8(pb, type);

                if (SO_UINT32 == type) {
                    PB_READ_UINT32(pb, n->int_val);
                } else {
                    PB_READ_UINT64(pb, n->int_val);
                }

                PB_READ_UINT32(pb, constr);
                if (SC_MINSIZE == constr) {
                    n->type = ST_MINSIZE;
                } else if (SC_MAXSIZE == constr) {
                    n->type = ST_MAXSIZE;
                } else if (SC_SRCAVAIL == constr) {
                    n->type = ST_SRCAVAIL;
                } else if (SC_SRCCMPLETE == constr) {
                    n->type = ST_SRCCOMLETE;
                } else if (SC_MINBITRATE == constr) {
                    n->type = ST_MINBITRATE;
                } else if (SC_MINLENGTH == constr) {
                    n->type = ST_MINLENGTH;
                } else {
                    PB_CHECK(0);
                }
            } else {
                PB_CHECK(0);
            }

        }

        n = n->parent;
    }

    client_search_files(clnt, &root);
    return true;

    malformed:
    return false;
}

static bool process_packet(struct packet_buffer *pb, uint8_t opcode, struct client *clnt)
{
    PB_CHECK(clnt->portcheck_finished || (OP_LOGINREQUEST == opcode));

    switch (opcode) {
        case OP_LOGINREQUEST:
            /* client already logged in or waits for port check */
            PB_CHECK(!clnt->id && !clnt->bev_pc);

            send_server_message(clnt->bev, g_srv.cfg->welcome_msg, g_srv.cfg->welcome_msg_len);
            if (!g_srv.cfg->allow_lowid) {
                static const char msg_highid[] = "WARNING: Only HighID clients!";
                send_server_message(clnt->bev, msg_highid, sizeof(msg_highid) - 1);
            }
            PB_CHECK(process_login_request(pb, clnt));
            return true;

        case OP_GETSERVERLIST:
            send_server_ident(clnt->bev);
            send_server_list(clnt->bev);
            return true;

        case OP_SEARCHREQUEST:
            if (!token_bucket_update(&clnt->limit_search, g_srv.cfg->max_searches_limit)) {
                ED2KD_LOGDBG("search limit reached for %u", clnt->id);
                client_delete(clnt);
                return false;
            }
            process_search_request(pb, clnt);
            return true;

        case OP_QUERY_MORE_RESULT:
            return true;

        case OP_DISCONNECT:
            client_delete(clnt);
            return false;

        case OP_GETSOURCES:
            // newer clients append file size
            PB_CHECK(PB_HAS(pb, ED2K_HASH_SIZE));
            client_get_sources(clnt, pb->ptr);
            return true;

        case OP_OFFERFILES:
            if (!token_bucket_update(&clnt->limit_offer, g_srv.cfg->max_offers_limit)) {
                ED2KD_LOGDBG("offer limit reached for %u", clnt->id);
                client_delete(clnt);
                return false;
            }
            PB_CHECK(process_offer_files(pb, clnt));
            return true;

        case OP_CALLBACKREQUEST:
            send_callback_fail(clnt->bev);
            return true;

        case OP_GETSOURCES_OBFU:
            return true;

        case OP_REJECT:
            return true;

        default:
            PB_CHECK(0);
    }

    malformed:
    ED2KD_LOGDBG("malformed tcp packet (opcode:%u)", opcode);
    client_delete(clnt);
    return false;
}

void server_read(struct client *clnt)
{
    struct evbuffer *input = bufferevent_get_input(clnt->bev);
    size_t src_len = evbuffer_get_length(input);

    while (!clnt->deleted && src_len > sizeof(struct packet_header)) {
        unsigned char *data;
        struct packet_buffer pb;
        size_t packet_len;
        int ret;
        const struct packet_header *header =
                (struct packet_header *) evbuffer_pullup(input, sizeof(struct packet_header));

        if ((PROTO_PACKED != header->proto) && (PROTO_EDONKEY != header->proto)) {
            ED2KD_LOGDBG("unknown packet protocol from %s:%u", clnt->dbg.ip_str, clnt->port);
            client_delete(clnt);
            return;
        }

        // opcode is mandatory
        if (!header->length) {
            ED2KD_LOGDBG("empty packet from %s:%u", clnt->dbg.ip_str, clnt->port);
            client_delete(clnt);
            return;
        }

        // do not let client to fill up the memory
        if (header->length > MAX_PACKET_SIZE) {
            ED2KD_LOGDBG("too big packet from %s:%u", clnt->dbg.ip_str, clnt->port);
            client_delete(clnt);
            return;
        }

        // wait for full length packet
        packet_len = header->length + sizeof(struct packet_header);
        if (packet_len > src_len)
            return;

        data = evbuffer_pullup(input, packet_len);
        header = (struct packet_header *) data;
        data += sizeof(struct packet_header);

        if (PROTO_PACKED == header->proto) {
            size_t unpacked_len = MAX_PACKET_SIZE;
            unsigned char *unpacked = (unsigned char *) malloc(unpacked_len);

            ret = uncompress_z(unpacked, &unpacked_len, data + 1, header->length - 1);
            if (Z_OK == ret) {
                PB_INIT(&pb, unpacked, unpacked_len);
                ret = process_packet(&pb, *data, clnt);
            } else {
                ED2KD_LOGDBG("failed to unpack packet from %s:%u", clnt->dbg.ip_str, clnt->port);
                client_delete(clnt);
                ret = 0;
            }
            free(unpacked);
        } else {
            PB_INIT(&pb, data + 1, header->length - 1);
            ret = process_packet(&pb, *data, clnt);
        }

        // buffers are already freed if client was deleted while processing packet
        if (!ret || clnt->deleted)
            return;

        evbuffer_drain(input, packet_len);
        src_len = evbuffer_get_length(input);
    }
}

void server_event(struct client *clnt, short events)
{
    if (events & (BEV_EVENT_EOF | BEV_EVENT_ERROR)) {
        ED2KD_LOGDBG("got EOF or error from %s:%u", clnt->dbg.ip_str, clnt->port);
        client_delete(clnt);
    }
}

int server_job_worker(void *ctx)
{
    (void) ctx;

    if (!db_open()) {
        ED2KD_LOGERR("failed to open database");
        return 1;
    }

    for (; ;) {
        struct job *job = 0;

        mtx_lock(&g_srv.job_mutex);
        for (; ;) {
            struct job *j, *jtmp;

            if (atomic_load(&g_srv.terminate)) {
                mtx_unlock(&g_srv.job_mutex);
                goto exit;
            }

            DL_FOREACH_SAFE(g_srv.jqueue, j, jtmp) {
                uint32_t old_val = 0;
                if (atomic_compare_exchange_strong(&j->clnt->locked, &old_val, 1)) {
                    DL_DELETE(g_srv.jqueue, j);
                    job = j;
                    break;
                }
            }

            if (job)
                break;

            cnd_wait(&g_srv.job_cond, &g_srv.job_mutex);
        }

        mtx_unlock(&g_srv.job_mutex);

        if (!atomic_load(&job->clnt->deleted)) {
            switch (job->type) {

                case JOB_SERVER_EVENT: {
                    struct job_event *j = (struct job_event *) job;
                    //ED2KD_LOGDBG("JOB_SERVER_EVENT event");
                    server_event(j->hdr.clnt, j->events);
                    break;
                }

                case JOB_SERVER_READ:
                    //ED2KD_LOGDBG("JOB_SERVER_READ event");
                    server_read(job->clnt);
                    break;

                case JOB_SERVER_STATUS_NOTIFY:
                    //ED2KD_LOGDBG("JOB_SERVER_STATUS_NOTIFY event");
                    send_server_status(job->clnt->bev);
                    event_add(job->clnt->evtimer_status_notify, g_srv.status_notify_tv);
                    break;

                case JOB_PORTCHECK_EVENT: {
                    struct job_event *j = (struct job_event *) job;
                    //ED2KD_LOGDBG("JOB_PORTCHECK_EVENT event");
                    portcheck_event(job->clnt, j->events);
                    break;
                }

                case JOB_PORTCHECK_READ:
                    //ED2KD_LOGDBG("JOB_PORTCHECK_READ event");
                    portcheck_read(job->clnt);
                    break;

                case JOB_PORTCHECK_TIMEOUT:
                    portcheck_timeout(job->clnt);
                    break;

                default:
                    assert(0);
                    break;
            }
        }

        atomic_store(&job->clnt->locked, 0);
        client_decref(job->clnt);
        free(job);
    }

    exit:
    if (!db_close())
        ED2KD_LOGERR("failed to close database");

    return 0;
}

void server_stop(void)
{
    event_base_loopbreak(g_srv.evbase_main);
    // unlike loopbreak, loopexit also works when loop is not running yet
    event_base_loopexit(g_srv.evbase_tcp, NULL);

    mtx_lock(&g_srv.job_mutex);
    atomic_store(&g_srv.terminate, 1);
    cnd_broadcast(&g_srv.job_cond);
    mtx_unlock(&g_srv.job_mutex);
}
