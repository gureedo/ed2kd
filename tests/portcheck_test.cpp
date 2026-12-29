#include "server_fixture.hpp"

namespace {

/**
@brief server side of the port check connection, the test acts as a client's listening port
*/
class PortCheck : public ServerTest {
  protected:
    void SetUp() override
    {
        ServerTest::SetUp();
        struct bufferevent *pair[2];
        ASSERT_EQ(0, bufferevent_pair_new(g_srv.evbase_tcp, 0, pair));
        bufferevent_enable(pair[0], EV_READ | EV_WRITE);
        bufferevent_enable(pair[1], EV_READ | EV_WRITE);
        clnt_->bev_pc = pair[0];
        remote_ = pair[1];
        memcpy(clnt_->hash, hash_of('u').data(), sizeof(clnt_->hash));
    }

    void TearDown() override
    {
        bufferevent_free(remote_);
        ServerTest::TearDown();
    }

    void answer(const std::string &data)
    {
        bufferevent_write(remote_, data.data(), data.size());
        event_base_loop(g_srv.evbase_tcp, EVLOOP_NONBLOCK);
        portcheck_read(clnt_);
    }

    struct bufferevent *remote_ = nullptr;
};

TEST_F(PortCheck, MatchingHashGivesHighId)
{
    answer(Bytes().raw(hash_of('u')).u32(0).packet(OP_HELLOANSWER));
    EXPECT_TRUE(clnt_->portcheck_finished);
    EXPECT_FALSE(clnt_->lowid);
    EXPECT_EQ(nullptr, clnt_->bev_pc);
}

TEST_F(PortCheck, WrongHashGivesLowId)
{
    answer(Bytes().raw(hash_of('x')).u32(0).packet(OP_HELLOANSWER));
    EXPECT_TRUE(clnt_->portcheck_finished);
    EXPECT_TRUE(clnt_->lowid);
}

TEST_F(PortCheck, OtherPacketsAreSkipped)
{
    answer(Bytes().packet(0x99));
    EXPECT_FALSE(clnt_->portcheck_finished);
}

TEST_F(PortCheck, HugePacketGivesLowIdWithoutWaitingForData)
{
    answer(Bytes().u8(PROTO_EDONKEY).u32(0xffffffff).u8(OP_HELLOANSWER).get());
    EXPECT_TRUE(clnt_->portcheck_finished);
    EXPECT_TRUE(clnt_->lowid);
}

TEST_F(PortCheck, ErrorGivesLowId)
{
    portcheck_event(clnt_, BEV_EVENT_ERROR);
    EXPECT_TRUE(clnt_->lowid);
}

TEST_F(PortCheck, TimeoutGivesLowId)
{
    portcheck_timeout(clnt_);
    EXPECT_TRUE(clnt_->lowid);
}

} // namespace
