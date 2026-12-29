#include "packet.h"

#include <math.h>   /* floor */
#include <string.h> /* memcpy */

#include <event2/buffer.h>
#include <event2/bufferevent.h>

#include "ed2k_proto.h"
#include "server.h"
#include "util.h"

void send_id_change(struct bufferevent *bev, uint32_t id)
{
    struct packet_id_change data;

    data.hdr.proto = PROTO_EDONKEY;
    data.hdr.length = sizeof(data) - sizeof(data.hdr);
    data.opcode = OP_IDCHANGE;
    data.user_id = id;
    data.tcp_flags = g_srv.cfg->srv_tcp_flags;

    bufferevent_write(bev, &data, sizeof(data));
}

void send_server_message(struct bufferevent *bev, const char *msg, uint16_t len)
{
    struct packet_server_message data;

    data.hdr.proto = PROTO_EDONKEY;
    data.hdr.length = sizeof(data) - sizeof(data.hdr) + len;
    data.opcode = OP_SERVERMESSAGE;
    data.msg_len = len;

    bufferevent_write(bev, &data, sizeof(data));
    bufferevent_write(bev, msg, len);
}

void send_server_status(struct bufferevent *bev)
{
    struct packet_server_status data;

    data.hdr.proto = PROTO_EDONKEY;
    data.hdr.length = sizeof(data) - sizeof(data.hdr);
    data.opcode = OP_SERVERSTATUS;
    data.user_count = atomic_load(&g_srv.user_count);
    data.file_count = atomic_load(&g_srv.file_count);

    bufferevent_write(bev, &data, sizeof(data));
}

static void add_tag_header(struct evbuffer *buf, uint8_t type, const char *name, uint16_t name_len)
{
    evbuffer_add(buf, &type, sizeof(type));
    evbuffer_add(buf, &name_len, sizeof(name_len));
    evbuffer_add(buf, name, name_len);
}

static void add_string(struct evbuffer *buf, const char *str, uint16_t len)
{
    evbuffer_add(buf, &len, sizeof(len));
    evbuffer_add(buf, str, len);
}

/* tags with integer names */

static void add_string_tag(struct evbuffer *buf, enum tag_name name, const char *str, uint16_t len)
{
    const char name_char = (char)name;
    add_tag_header(buf, TT_STRING, &name_char, 1);
    add_string(buf, str, len);
}

static void add_int_tag(struct evbuffer *buf, enum tag_type type, enum tag_name name, const void *val, size_t size)
{
    const char name_char = (char)name;
    add_tag_header(buf, type, &name_char, 1);
    evbuffer_add(buf, val, size);
}

void send_server_ident(struct bufferevent *bev)
{
    const struct server_config *cfg = g_srv.cfg;
    struct packet_server_ident data;
    struct packet_header *ph;
    struct evbuffer *buf = evbuffer_new();

    data.hdr.proto = PROTO_EDONKEY;
    data.opcode = OP_SERVERIDENT;
    memcpy(data.hash, cfg->hash, sizeof(data.hash));
    data.ip = cfg->listen_addr_inaddr;
    data.port = cfg->listen_port;
    data.tag_count = (cfg->server_name_len > 0) + (cfg->server_descr_len > 0);
    evbuffer_add(buf, &data, sizeof(data));

    if (cfg->server_name_len > 0)
        add_string_tag(buf, TN_SERVERNAME, cfg->server_name, (uint16_t)cfg->server_name_len);
    if (cfg->server_descr_len > 0)
        add_string_tag(buf, TN_DESCRIPTION, cfg->server_descr, (uint16_t)cfg->server_descr_len);

    ph = (struct packet_header *)evbuffer_pullup(buf, sizeof(*ph));
    ph->length = (uint32_t)(evbuffer_get_length(buf) - sizeof(*ph));

    bufferevent_write_buffer(bev, buf);
    evbuffer_free(buf);
}

void send_server_list(struct bufferevent *bev)
{
    (void)bev;
    // TODO: implement me :)
}

void send_reject(struct bufferevent *bev)
{
    static const unsigned char data[] = {PROTO_EDONKEY, 1, 0, 0, 0, OP_REJECT};
    bufferevent_write(bev, &data, sizeof(data));
}

void send_callback_fail(struct bufferevent *bev)
{
    static const unsigned char data[] = {PROTO_EDONKEY, 1, 0, 0, 0, OP_CALLBACK_FAIL};
    bufferevent_write(bev, &data, sizeof(data));
}

void send_found_sources(struct bufferevent *bev, const unsigned char *hash, struct file_source *sources, size_t count)
{
    struct packet_found_sources data;
    size_t srcs_len = count * sizeof(*sources);

    data.hdr.proto = PROTO_EDONKEY;
    memcpy(data.hash, hash, sizeof(data.hash));
    data.hdr.length = sizeof(data) - sizeof(data.hdr) + srcs_len;
    data.opcode = OP_FOUNDSOURCES;
    data.count = count;
    bufferevent_write(bev, &data, sizeof(data));
    if (count)
        bufferevent_write(bev, sources, srcs_len);
}

void send_search_result(struct bufferevent *bev, struct evbuffer *result, size_t count)
{
    struct packet_search_result data;

    data.hdr.proto = PROTO_EDONKEY;
    data.hdr.length = sizeof(data) - sizeof(data.hdr) + evbuffer_get_length(result);
    data.opcode = OP_SEARCHRESULT;
    data.files_count = count;
    evbuffer_prepend(result, &data, sizeof(data));

    bufferevent_write_buffer(bev, result);
}

void write_search_file(struct evbuffer *buf, const struct search_file *file)
{
    struct search_file_entry sfe;

    memcpy(sfe.hash, file->hash, sizeof sfe.hash);
    sfe.id = file->client_id;
    sfe.port = file->client_port;
    sfe.tag_count = 1 + 1 + /*(0!=file->type)+*/ (file->ext_len > 0) + 1 + 1 + (file->rated_count > 0) +
                    (file->media_length > 0) + (file->media_bitrate > 0) + (file->media_codec_len > 0);
    evbuffer_add(buf, &sfe, sizeof sfe);

    add_string_tag(buf, TN_FILENAME, file->name, file->name_len);
    add_int_tag(buf, TT_UINT64, TN_FILESIZE, &file->size, sizeof(file->size));
    if (file->ext_len)
        add_string_tag(buf, TN_FILEFORMAT, file->ext, file->ext_len);
    add_int_tag(buf, TT_UINT32, TN_SOURCES, &file->srcavail, sizeof(file->srcavail));
    add_int_tag(buf, TT_UINT32, TN_COMPLETE_SOURCES, &file->srccomplete, sizeof(file->srccomplete));

    if (file->rated_count > 0) {
        uint32_t percent = file->srcavail ? (uint32_t)(100ULL * file->rated_count / file->srcavail) : 100;
        uint16_t data;

        // hi-byte: percentage of sources rated this file
        data = (percent > 100 ? 100 : percent) << 8;
        // lo-byte: average rating
        data += ((uint16_t)floor((double)file->rating / (double)file->rated_count + 0.5f) * 51) & 0xFF;
        add_int_tag(buf, TT_UINT16, TN_FILERATING, &data, sizeof(data));
    }

    if (file->media_length) {
        add_tag_header(buf, TT_UINT32, TNS_MEDIA_LENGTH, sizeof(TNS_MEDIA_LENGTH) - 1);
        evbuffer_add(buf, &file->media_length, sizeof(file->media_length));
    }
    if (file->media_bitrate) {
        add_tag_header(buf, TT_UINT32, TNS_MEDIA_BITRATE, sizeof(TNS_MEDIA_BITRATE) - 1);
        evbuffer_add(buf, &file->media_bitrate, sizeof(file->media_bitrate));
    }
    if (file->media_codec_len) {
        add_tag_header(buf, TT_STRING, TNS_MEDIA_CODEC, sizeof(TNS_MEDIA_CODEC) - 1);
        add_string(buf, file->media_codec, file->media_codec_len);
    }
}
