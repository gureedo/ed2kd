#include "server_fixture.hpp"

#include <zlib.h>

#include <atomic>
#include <chrono>
#include <thread>

using testing::DoAll;
using testing::ElementsAre;
using testing::Field;
using testing::Return;
using testing::SetArgPointee;

MockDb *MockDb::instance;

extern "C" {

bool db_share_files(const struct pub_file *files, size_t count, const struct client *owner)
{
    return MockDb::instance->share_files(files, count, owner);
}

bool db_remove_source(const struct client *clnt) { return MockDb::instance->remove_source(clnt); }

bool db_search_files(struct search_node *root, struct evbuffer *buf, size_t *count)
{
    return MockDb::instance->search_files(root, buf, count);
}

bool db_get_sources(const unsigned char *hash, struct file_source *sources, uint8_t *count)
{
    return MockDb::instance->get_sources(hash, sources, count);
}

bool db_open(void) { return true; }

bool db_close(void) { return true; }
}

void ServerTest::SetUp()
{
    static const struct timeval timeout = {60, 0};
    struct sockaddr_in sa = {};
    sa.sin_family = AF_INET;
    sa.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    MockDb::instance = &db_;

    cfg_.allow_lowid = 1;
    cfg_.max_clients = 10;
    cfg_.max_files = 1000;
    cfg_.max_files_per_client = 500;
    cfg_.max_offers_limit = 100;
    cfg_.max_searches_limit = 100;

    memset(static_cast<void *>(&g_srv), 0, sizeof(g_srv));
    g_srv.cfg = &cfg_;
    g_srv.evbase_tcp = event_base_new();
    g_srv.portcheck_timeout_tv = &timeout;
    g_srv.status_notify_tv = &timeout;
    // client_new() and client_delete() turn it on and off
    g_srv.tcp_listener = evconnlistener_new_bind(g_srv.evbase_tcp, NULL, NULL, LEV_OPT_CLOSE_ON_FREE, 1,
                                                 reinterpret_cast<struct sockaddr *>(&sa), sizeof(sa));
    ASSERT_NE(nullptr, g_srv.tcp_listener);

    struct bufferevent *pair[2];
    ASSERT_EQ(0, bufferevent_pair_new(g_srv.evbase_tcp, 0, pair));
    bufferevent_enable(pair[0], EV_READ | EV_WRITE);
    bufferevent_enable(pair[1], EV_READ | EV_WRITE);

    clnt_ = client_new();
    clnt_->bev = pair[0];
    clnt_->ip = htonl(INADDR_LOOPBACK);
    peer_ = pair[1];
    // the test holds the client like a job does
    client_addref(clnt_);
}

void ServerTest::TearDown()
{
    if (!disconnected()) {
        if (clnt_->file_count)
            EXPECT_CALL(db_, remove_source(clnt_)).WillOnce(Return(true));
        client_delete(clnt_);
    }
    client_decref(clnt_);
    EXPECT_EQ(0u, atomic_load(&g_srv.user_count));
    EXPECT_EQ(0u, atomic_load(&g_srv.file_count));

    bufferevent_free(peer_);
    evconnlistener_free(g_srv.tcp_listener);
    event_base_free(g_srv.evbase_tcp);
    g_srv.cfg = nullptr;
}

void ServerTest::login()
{
    clnt_->port = 4662;
    client_portcheck_finish(clnt_, PORTCHECK_SUCCESS);
    received();
}

void ServerTest::flush() { event_base_loop(g_srv.evbase_tcp, EVLOOP_NONBLOCK); }

void ServerTest::send(const std::string &data)
{
    bufferevent_write(peer_, data.data(), data.size());
    flush();
    server_read(clnt_);
}

std::vector<Packet> ServerTest::received()
{
    std::vector<Packet> res;
    struct evbuffer *input = bufferevent_get_input(peer_);
    struct packet_header hdr;

    flush();
    while (evbuffer_copyout(input, &hdr, sizeof(hdr)) == sizeof(hdr)) {
        std::string data(sizeof(hdr) + hdr.length, 0);
        EXPECT_EQ(int(data.size()), evbuffer_remove(input, data.data(), data.size()));
        EXPECT_EQ(PROTO_EDONKEY, hdr.proto);
        res.push_back({static_cast<uint8_t>(data[sizeof(hdr)]), data.substr(sizeof(hdr) + 1)});
    }
    return res;
}

namespace {

using testing::_;

auto Opcode(uint8_t opcode) { return Field(&Packet::opcode, opcode); }

// --- packet framing

using Server = ServerTest;

TEST_F(Server, IncompletePacketWaitsForTheRest)
{
    login();
    const std::string packet = Bytes().packet(OP_GETSERVERLIST);
    send(packet.substr(0, 3));
    send(packet.substr(3, 2));
    EXPECT_THAT(received(), ElementsAre());
    send(packet.substr(5));
    EXPECT_THAT(received(), ElementsAre(Opcode(OP_SERVERIDENT)));
}

TEST_F(Server, SeveralPacketsAtOnce)
{
    login();
    send(Bytes().packet(OP_GETSERVERLIST) + Bytes().packet(OP_CALLBACKREQUEST));
    EXPECT_THAT(received(), ElementsAre(Opcode(OP_SERVERIDENT), Opcode(OP_CALLBACK_FAIL)));
}

TEST_F(Server, ServerIdent)
{
    memcpy(cfg_.hash, hash_of('s').data(), sizeof(cfg_.hash));
    cfg_.listen_addr_inaddr = 0x01020304;
    cfg_.listen_port = 4661;
    login();
    send(Bytes().packet(OP_GETSERVERLIST));
    auto packets = received();
    ASSERT_THAT(packets, ElementsAre(Opcode(OP_SERVERIDENT)));
    EXPECT_EQ(Bytes().raw(hash_of('s')).u32(0x01020304).u16(4661).u32(0).get(), packets[0].data);

    cfg_.server_name_len = copy_str(cfg_.server_name, sizeof(cfg_.server_name), "name");
    cfg_.server_descr_len = copy_str(cfg_.server_descr, sizeof(cfg_.server_descr), "description");
    send(Bytes().packet(OP_GETSERVERLIST));
    packets = received();
    ASSERT_THAT(packets, ElementsAre(Opcode(OP_SERVERIDENT)));
    EXPECT_EQ(Bytes()
                  .raw(hash_of('s'))
                  .u32(0x01020304)
                  .u16(4661)
                  .u32(2)
                  .tag(TT_STRING, TN_SERVERNAME)
                  .str("name")
                  .tag(TT_STRING, TN_DESCRIPTION)
                  .str("description")
                  .get(),
              packets[0].data);
}

TEST_F(Server, UnknownProtocolDisconnects)
{
    login();
    send(Bytes().packet(OP_GETSERVERLIST, 0x42));
    EXPECT_TRUE(disconnected());
}

TEST_F(Server, EmptyPacketDisconnects)
{
    login();
    send(Bytes().u8(PROTO_EDONKEY).u32(0).u8(0).get());
    EXPECT_TRUE(disconnected());
}

TEST_F(Server, UnknownOpcodeDisconnects)
{
    login();
    send(Bytes().packet(0x99));
    EXPECT_TRUE(disconnected());
}

// otherwise server buffers up to 4 GB per client
TEST_F(Server, HugePacketDisconnectsWithoutWaitingForData)
{
    login();
    send(Bytes().u8(PROTO_EDONKEY).u32(0xffffffff).u8(OP_OFFERFILES).get());
    EXPECT_TRUE(disconnected());
}

TEST_F(Server, PackedPacket)
{
    login();
    const std::string data = hash_of('h');
    std::string packed(compressBound(static_cast<uLong>(data.size())), 0);
    uLongf len = static_cast<uLongf>(packed.size());
    ASSERT_EQ(Z_OK, compress(reinterpret_cast<Bytef *>(packed.data()), &len,
                             reinterpret_cast<const Bytef *>(data.data()), static_cast<uLong>(data.size())));
    packed.resize(len);

    EXPECT_CALL(db_, get_sources(_, _, _)).WillOnce(DoAll(SetArgPointee<2>(0), Return(true)));
    send(Bytes().raw(packed).packet(OP_GETSOURCES, PROTO_PACKED));
    EXPECT_THAT(received(), ElementsAre(Opcode(OP_FOUNDSOURCES)));
}

TEST_F(Server, BrokenPackedPacketDisconnects)
{
    login();
    send(Bytes().raw("not a zlib stream").packet(OP_GETSOURCES, PROTO_PACKED));
    EXPECT_TRUE(disconnected());
}

TEST_F(Server, EofDisconnects)
{
    server_event(clnt_, BEV_EVENT_EOF);
    EXPECT_TRUE(disconnected());
}

TEST(ServerBaseWorker, RunsWithoutEventsUntilStopped)
{
    struct event_base *evbase = event_base_new();
    thrd_t thread;
    std::atomic_bool fired = false;
    int res = -1;

    ASSERT_EQ(thrd_success, thrd_create(&thread, server_base_worker, evbase));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    // is delivered only if the loop is still running
    event_base_once(
        evbase, -1, EV_TIMEOUT, [](evutil_socket_t, short, void *ctx) { *static_cast<std::atomic_bool *>(ctx) = true; },
        &fired, NULL);
    for (int i = 0; i < 200 && !fired; ++i)
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    EXPECT_TRUE(fired);

    event_base_loopexit(evbase, NULL);
    thrd_join(thread, &res);
    EXPECT_EQ(0, res);
    event_base_free(evbase);
}

// --- login

TEST_F(Server, PacketBeforeLoginDisconnects)
{
    send(Bytes().packet(OP_GETSERVERLIST));
    EXPECT_TRUE(disconnected());
}

TEST_F(Server, LoginStartsPortCheck)
{
    send(Bytes()
             .raw(hash_of('u'))
             .u32(0)
             .u16(1)
             .u32(4)
             .tag(TT_STRING, TN_NAME)
             .str("nick")
             .tag(TT_UINT16, TN_PORT)
             .u16(4662)
             .tag(TT_UINT32, TN_VERSION)
             .u32(EDONKEYVERSION)
             .tag(TT_UINT32, TN_SERVER_FLAGS)
             .u32(CLI_CAP_ZLIB)
             .packet(OP_LOGINREQUEST));
    ASSERT_FALSE(disconnected());
    EXPECT_STREQ("nick", clnt_->nick);
    EXPECT_EQ(uint32_t(CLI_CAP_ZLIB), clnt_->tcp_flags);
    EXPECT_EQ('u', clnt_->hash[0]);
    EXPECT_TRUE(clnt_->bev_pc || clnt_->portcheck_finished);
}

TEST_F(Server, MalformedLoginDisconnects)
{
    send(Bytes()
             .raw(hash_of('u'))
             .u32(0)
             .u16(1)
             .u32(1)
             .tag(TT_STRING, TN_NAME)
             .u16(100)
             .raw("short")
             .packet(OP_LOGINREQUEST));
    EXPECT_TRUE(disconnected());
}

TEST_F(Server, SecondLoginDisconnects)
{
    login();
    send(Bytes().raw(hash_of('u')).u32(0).u16(1).u32(0).packet(OP_LOGINREQUEST));
    EXPECT_TRUE(disconnected());
}

TEST_F(Server, HighIdIsIpAddress)
{
    client_portcheck_finish(clnt_, PORTCHECK_SUCCESS);
    EXPECT_EQ(clnt_->ip, clnt_->id);
    EXPECT_THAT(received(), ElementsAre(Opcode(OP_IDCHANGE)));
}

TEST_F(Server, LowIdStaysBelowLimit)
{
    // high ids start from MAX_LOWID
    atomic_store(&g_srv.lowid_counter, MAX_LOWID - 1);
    client_portcheck_finish(clnt_, PORTCHECK_FAILED);
    EXPECT_EQ(1u, clnt_->id);
    EXPECT_THAT(received(), ElementsAre(Opcode(OP_SERVERMESSAGE), Opcode(OP_IDCHANGE)));
}

TEST_F(Server, LowIdIsNotAllowed)
{
    cfg_.allow_lowid = 0;
    client_portcheck_finish(clnt_, PORTCHECK_FAILED);
    EXPECT_TRUE(disconnected());
}

// --- sources

TEST_F(Server, GetSources)
{
    static const struct file_source source = {0x01020304, 4662};
    login();
    EXPECT_CALL(db_, get_sources(_, _, _)).WillOnce([](auto hash, auto sources, auto count) {
        EXPECT_EQ('h', hash[0]);
        EXPECT_GE(*count, 1);
        sources[0] = source;
        *count = 1;
        return true;
    });
    send(Bytes().raw(hash_of('h')).packet(OP_GETSOURCES));

    const auto packets = received();
    ASSERT_THAT(packets, ElementsAre(Opcode(OP_FOUNDSOURCES)));
    EXPECT_EQ(Bytes().raw(hash_of('h')).u8(1).u32(0x01020304).u16(4662).get(), packets[0].data);
}

// newer clients append file size: 4 bytes or, for large files, 4 zero bytes and 8 bytes
TEST_F(Server, GetSourcesWithFileSize)
{
    login();
    EXPECT_CALL(db_, get_sources(_, _, _)).Times(2).WillRepeatedly(DoAll(SetArgPointee<2>(0), Return(true)));
    send(Bytes().raw(hash_of('h')).u32(100).packet(OP_GETSOURCES));
    ASSERT_FALSE(disconnected());
    send(Bytes().raw(hash_of('h')).u32(0).u64(1ULL << 33).packet(OP_GETSOURCES));
    EXPECT_FALSE(disconnected());
}

TEST_F(Server, GetSourcesWithShortHashDisconnects)
{
    login();
    send(Bytes().raw("short").packet(OP_GETSOURCES));
    EXPECT_TRUE(disconnected());
}

// --- offers

class Offer : public ServerTest {
  protected:
    void SetUp() override
    {
        ServerTest::SetUp();
        login();
    }

    std::vector<struct pub_file> offer(uint32_t tag_count, const Bytes &tags, uint32_t id = 0, uint16_t port = 0)
    {
        std::vector<struct pub_file> res;
        EXPECT_CALL(db_, share_files(_, _, clnt_))
            .Times(testing::AtMost(1))
            .WillRepeatedly([&res](auto files, auto count, auto) {
                res.assign(files, files + count);
                return true;
            });
        send(Bytes()
                 .u32(1)
                 .raw(hash_of(next_hash_++))
                 .u32(id)
                 .u16(port)
                 .u32(tag_count)
                 .raw(tags.get())
                 .packet(OP_OFFERFILES));
        testing::Mock::VerifyAndClearExpectations(&db_);
        return res;
    }

    static Bytes name(const std::string &value) { return Bytes().tag(TT_STRING, TN_FILENAME).str(value); }

    char next_hash_ = 'a';
};

TEST_F(Offer, AllTags)
{
    const auto files = offer(7,
                             name("song.mp3")
                                 .tag(TT_UINT32, TN_FILESIZE)
                                 .u32(1000)
                                 .tag(TT_STRING, TN_FILETYPE)
                                 .str("Audio")
                                 .tag(TT_UINT32, TN_FILERATING)
                                 .u32(9)
                                 .tag(TT_UINT32, TNS_MEDIA_LENGTH)
                                 .u32(100)
                                 .tag(TT_UINT32, TNS_MEDIA_BITRATE)
                                 .u32(320)
                                 .tag(TT_STRING, TNS_MEDIA_CODEC)
                                 .str("lame"),
                             0xfbfbfbfb, 0xfbfb);
    ASSERT_EQ(1u, files.size());
    EXPECT_STREQ("song.mp3", files[0].name);
    EXPECT_EQ(1000u, files[0].size);
    EXPECT_EQ(uint32_t(FT_AUDIO), files[0].type);
    EXPECT_EQ(5u, files[0].rating);
    EXPECT_EQ(100u, files[0].media_length);
    EXPECT_EQ(320u, files[0].media_bitrate);
    EXPECT_STREQ("lame", files[0].media_codec);
    EXPECT_TRUE(files[0].complete);
    EXPECT_EQ(1u, clnt_->file_count);
    EXPECT_EQ(1u, atomic_load(&g_srv.file_count));
}

TEST_F(Offer, LargeFileSizeInAnyTagOrder)
{
    const uint64_t size = 0x500000001ULL;
    auto files = offer(3, name("a").tag(TT_UINT32, TN_FILESIZE).u32(1).tag(TT_UINT32, TN_FILESIZE_HI).u32(5));
    ASSERT_EQ(1u, files.size());
    EXPECT_EQ(size, files[0].size);

    files = offer(3, name("b").tag(TT_UINT32, TN_FILESIZE_HI).u32(5).tag(TT_UINT32, TN_FILESIZE).u32(1));
    ASSERT_EQ(1u, files.size());
    EXPECT_EQ(size, files[0].size);
}

TEST_F(Offer, TagNamePrefixIsNotEnough)
{
    offer(2, name("a").tag(TT_UINT32, "le").u32(1));
    EXPECT_TRUE(disconnected());
}

TEST_F(Offer, EmptyTagNameDisconnects)
{
    offer(2, name("a").tag(TT_UINT32, "").u32(TN_FILESIZE));
    EXPECT_TRUE(disconnected());
}

TEST_F(Offer, TruncatedPacketDisconnects)
{
    offer(2, name("a"));
    EXPECT_TRUE(disconnected());
}

TEST_F(Offer, TooManyFilesDisconnects)
{
    send(Bytes().u32(201).packet(OP_OFFERFILES));
    EXPECT_TRUE(disconnected());
}

TEST_F(Offer, FileWithoutNameIsNotCounted)
{
    offer(1, Bytes().tag(TT_UINT32, TN_FILESIZE).u32(1));
    EXPECT_FALSE(disconnected());
    EXPECT_EQ(0u, clnt_->file_count);
    EXPECT_EQ(0u, atomic_load(&g_srv.file_count));
}

TEST_F(Offer, SameFileIsCountedOnce)
{
    offer(1, name("a"));
    next_hash_--;
    const auto files = offer(1, name("a"));
    EXPECT_EQ(1u, clnt_->file_count);
    for (const auto &file : files)
        EXPECT_EQ(0, file.name_len) << "duplicate must be marked as invalid";
}

TEST_F(Offer, CanBeRepeatedAfterDatabaseFailure)
{
    EXPECT_CALL(db_, share_files(_, _, _)).WillOnce(Return(false));
    send(Bytes().u32(1).raw(hash_of(next_hash_)).u32(0).u16(0).u32(1).raw(name("a").get()).packet(OP_OFFERFILES));
    testing::Mock::VerifyAndClearExpectations(&db_);
    EXPECT_EQ(0u, clnt_->file_count);

    const auto files = offer(1, name("a"));
    ASSERT_EQ(1u, files.size());
    EXPECT_EQ(1, files[0].name_len);
    EXPECT_EQ(1u, clnt_->file_count);
}

TEST_F(Offer, ClientLimit)
{
    cfg_.max_files_per_client = 1;
    EXPECT_EQ(1u, offer(1, name("a")).size());
    EXPECT_EQ(0u, offer(1, name("b")).size());
    EXPECT_THAT(received(), ElementsAre(Opcode(OP_SERVERMESSAGE)));
    EXPECT_FALSE(disconnected());
}

TEST_F(Offer, ServerLimit)
{
    cfg_.max_files = 1;
    EXPECT_EQ(1u, offer(1, name("a")).size());
    EXPECT_EQ(0u, offer(1, name("b")).size());
    EXPECT_THAT(received(), ElementsAre(Opcode(OP_SERVERMESSAGE)));
}

TEST_F(Offer, RateLimitDisconnects)
{
    clnt_->limit_offer.tokens = 0;
    clnt_->limit_offer.last_update = time(NULL) + 1;
    offer(1, name("a"));
    EXPECT_TRUE(disconnected());
}

TEST_F(Offer, DisconnectRemovesSources)
{
    offer(1, name("a"));
    EXPECT_CALL(db_, remove_source(clnt_)).WillOnce(Return(true));
    send(Bytes().packet(OP_DISCONNECT));
    EXPECT_TRUE(disconnected());
}

// --- search

class Search : public Offer {
  protected:
    static Bytes term(const std::string &value) { return Bytes().u8(SO_STRING_TERM).str(value); }

    static Bytes op(uint16_t oper) { return Bytes().u16(oper); }
};

TEST_F(Search, Tree)
{
    // cats AND (dogs NOT size > 5)
    EXPECT_CALL(db_, search_files(_, _, _)).WillOnce([](auto root, auto, auto count) {
        EXPECT_EQ(ST_AND, root->type);
        EXPECT_FALSE(root->string_term);
        EXPECT_EQ(ST_STRING, root->left->type);
        EXPECT_EQ("cats", std::string(root->left->str_val, root->left->str_len));
        EXPECT_EQ(ST_NOT, root->right->type);
        EXPECT_EQ(ST_STRING, root->right->left->type);
        EXPECT_EQ(ST_MINSIZE, root->right->right->type);
        EXPECT_EQ(5u, root->right->right->int_val);
        *count = 0;
        return true;
    });
    send(op(SO_AND)
             .raw(term("cats").get())
             .raw(op(SO_NOT).get())
             .raw(term("dogs").get())
             .u8(SO_UINT32)
             .u32(5)
             .u32(SC_MINSIZE)
             .packet(OP_SEARCHREQUEST));

    const auto packets = received();
    ASSERT_THAT(packets, ElementsAre(Opcode(OP_SEARCHRESULT)));
    EXPECT_EQ(Bytes().u32(0).get(), packets[0].data);
}

TEST_F(Search, StringConstraints)
{
    EXPECT_CALL(db_, search_files(_, _, _)).WillOnce([](auto root, auto, auto) {
        EXPECT_EQ(ST_OR, root->type);
        EXPECT_EQ(ST_EXTENSION, root->left->type);
        EXPECT_EQ(ST_TYPE, root->right->type);
        return false;
    });
    send(op(SO_OR)
             .u8(SO_STRING_CONSTR)
             .str("mp3")
             .u16(1)
             .u8(0x04)
             .u8(SO_STRING_CONSTR)
             .str("Audio")
             .u16(1)
             .u8(0x03)
             .packet(OP_SEARCHREQUEST));
}

TEST_F(Search, TruncatedTreeIsNotExecuted)
{
    send(op(SO_AND).raw(term("cats").get()).packet(OP_SEARCHREQUEST));
    send(Bytes().u8(SO_STRING_TERM).u16(100).raw("short").packet(OP_SEARCHREQUEST));
    EXPECT_THAT(received(), ElementsAre());
}

TEST_F(Search, TooDeepTreeIsNotExecuted)
{
    Bytes tree;
    for (int i = 0; i < MAX_SEARCH_NODES; ++i)
        tree.u16(SO_AND);
    for (int i = 0; i <= MAX_SEARCH_NODES; ++i)
        tree.raw(term("a").get());
    send(tree.packet(OP_SEARCHREQUEST));
    EXPECT_THAT(received(), ElementsAre());
}

} // namespace
