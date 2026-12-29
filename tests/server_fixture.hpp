#pragma once

#include <gmock/gmock.h>

#include <string>
#include <vector>

#include "bytes.hpp"

class MockDb {
  public:
    MOCK_METHOD(bool, share_files, (const struct pub_file *files, size_t count, const struct client *owner));
    MOCK_METHOD(bool, remove_source, (const struct client *owner));
    MOCK_METHOD(bool, search_files, (struct search_node * root, struct evbuffer *buf, size_t *count));
    MOCK_METHOD(bool, get_sources, (const unsigned char *hash, struct file_source *sources, uint8_t *size));

    static MockDb *instance;
};

struct Packet {
    uint8_t opcode;
    std::string data;
};

/**
@brief client connected to the server by a pair of bufferevents, database is mocked
*/
class ServerTest : public testing::Test {
  protected:
    void SetUp() override;

    void TearDown() override;

    /* creates client, which has passed the port check */
    void login();

    void send(const std::string &data);

    std::vector<Packet> received();

    bool disconnected() const { return atomic_load(&clnt_->deleted); }

    testing::StrictMock<MockDb> db_;
    struct server_config cfg_ = {};
    struct client *clnt_ = nullptr;

  private:
    void flush();

    struct bufferevent *peer_ = nullptr;
};
