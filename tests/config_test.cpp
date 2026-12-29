#include <gmock/gmock.h>

#include <cstdio>
#include <fstream>
#include <map>
#include <string>

#include "ed2kd.hpp"

using testing::HasSubstr;
using testing::StartsWith;

namespace {

class Config : public testing::Test {
  protected:
    void TearDown() override
    {
        if (g_srv.cfg)
            server_free_config();
        std::remove(path_.c_str());
    }

    int load()
    {
        std::ofstream file(path_);
        for (const auto &[key, value] : options_)
            file << key << " = " << value << "\n";
        file.close();
        return server_load_config(path_.c_str());
    }

    std::map<std::string, std::string> options_ = {
        {"server_hash",            "cc9039c4e1b90e12756c50885dbe0e6f"},
        {"listen_addr",            "127.0.0.1"                       },
        {"listen_port",            "4661"                            },
        {"listen_backlog",         "5"                               },
        {"allow_lowid",            "1"                               },
        {"portcheck_timeout",      "20500"                           },
        {"status_notify_interval", "5000"                            },
        {"max_clients",            "100"                             },
        {"max_files",              "1000"                            },
        {"max_files_per_client",   "10"                              },
        {"max_offers_limit",       "2"                               },
        {"max_searches_limit",     "10"                              },
    };

  private:
    // tests may run in parallel
    std::string path_ =
        testing::TempDir() + "ed2kd_" + testing::UnitTest::GetInstance()->current_test_info()->name() + ".conf";
};

TEST_F(Config, Load)
{
    options_["server_name"] = "name";
    ASSERT_TRUE(load());
    EXPECT_EQ(0xcc, g_srv.cfg->hash[0]);
    EXPECT_EQ(0x6f, g_srv.cfg->hash[15]);
    EXPECT_STREQ("127.0.0.1", g_srv.cfg->listen_addr);
    EXPECT_EQ(htonl(INADDR_LOOPBACK), g_srv.cfg->listen_addr_inaddr);
    EXPECT_EQ(4661, g_srv.cfg->listen_port);
    EXPECT_TRUE(g_srv.cfg->allow_lowid);
    EXPECT_EQ(20, g_srv.cfg->portcheck_timeout_tv.tv_sec);
    EXPECT_EQ(500000, g_srv.cfg->portcheck_timeout_tv.tv_usec);
    EXPECT_EQ(100u, g_srv.cfg->max_clients);
    EXPECT_STREQ("name", g_srv.cfg->server_name);
    EXPECT_EQ(4u, g_srv.cfg->server_name_len);
    EXPECT_EQ(0u, g_srv.cfg->server_descr_len);
}

TEST_F(Config, WelcomeMessageStartsWithVersion)
{
    options_["welcome_message"] = "hello";
    ASSERT_TRUE(load());
    // clients parse this line
    EXPECT_THAT(g_srv.cfg->welcome_msg, StartsWith("server version " ED2KD_VER_STR " "));
    EXPECT_THAT(g_srv.cfg->welcome_msg, HasSubstr("\nhello"));
    EXPECT_EQ(strlen(g_srv.cfg->welcome_msg), g_srv.cfg->welcome_msg_len);
}

TEST_F(Config, LongNameIsTruncated)
{
    options_["server_name"] = std::string(100, 'x');
    ASSERT_TRUE(load());
    EXPECT_EQ(size_t(MAX_SERVER_NAME_LEN), g_srv.cfg->server_name_len);
}

TEST_F(Config, UnknownOptionIsIgnored)
{
    options_["foo"] = "bar";
    EXPECT_TRUE(load());
}

TEST_F(Config, MissingOption)
{
    options_.erase("max_files");
    EXPECT_FALSE(load());
    EXPECT_EQ(nullptr, g_srv.cfg);
}

TEST_F(Config, MissingFile) { EXPECT_FALSE(server_load_config("no/such/file.conf")); }

class ConfigInvalid : public Config, public testing::WithParamInterface<std::pair<const char *, const char *>> {};

TEST_P(ConfigInvalid, IsRejected)
{
    options_[GetParam().first] = GetParam().second;
    EXPECT_FALSE(load());
}

INSTANTIATE_TEST_SUITE_P(Values, ConfigInvalid,
                         testing::Values(std::make_pair("listen_port", "65536"), std::make_pair("listen_port", "-1"),
                                         std::make_pair("listen_port", "12abc"),
                                         std::make_pair("max_files", "99999999999999999999"),
                                         std::make_pair("server_hash", "cc90"),
                                         std::make_pair("server_hash", "zz9039c4e1b90e12756c50885dbe0e6f")),
                         [](const auto &info) { return "case" + std::to_string(info.index); });

} // namespace
