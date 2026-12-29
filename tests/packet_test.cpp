#include <gmock/gmock.h>

#include "bytes.hpp"

namespace {

class SearchFile : public testing::Test {
  protected:
    SearchFile()
    {
        file_.hash = reinterpret_cast<const unsigned char *>(hash_.data());
        file_.client_id = 0x01020304;
        file_.client_port = 4662;
        file_.name = "a.mp3";
        file_.name_len = 5;
        file_.ext = "mp3";
        file_.ext_len = 3;
        file_.size = 0x123456789aULL;
        file_.srcavail = 4;
        file_.srccomplete = 3;
    }

    std::string write()
    {
        struct evbuffer *buf = evbuffer_new();
        write_search_file(buf, &file_);
        std::string res(evbuffer_get_length(buf), 0);
        evbuffer_remove(buf, res.data(), res.size());
        evbuffer_free(buf);
        return res;
    }

    Bytes expected(uint32_t tag_count) const
    {
        return Bytes()
            .raw(hash_)
            .u32(0x01020304)
            .u16(4662)
            .u32(tag_count)
            .tag(TT_STRING, TN_FILENAME)
            .str("a.mp3")
            .tag(TT_UINT64, TN_FILESIZE)
            .u64(file_.size)
            .tag(TT_STRING, TN_FILEFORMAT)
            .str("mp3")
            .tag(TT_UINT32, TN_SOURCES)
            .u32(file_.srcavail)
            .tag(TT_UINT32, TN_COMPLETE_SOURCES)
            .u32(file_.srccomplete);
    }

    const std::string hash_ = hash_of('h');
    struct search_file file_ = {};
};

TEST_F(SearchFile, RequiredTags) { EXPECT_EQ(expected(5).get(), write()); }

TEST_F(SearchFile, MediaTags)
{
    file_.media_length = 100;
    file_.media_bitrate = 320;
    file_.media_codec = "lame";
    file_.media_codec_len = 4;
    EXPECT_EQ(expected(8)
                  .tag(TT_UINT32, TNS_MEDIA_LENGTH)
                  .u32(100)
                  .tag(TT_UINT32, TNS_MEDIA_BITRATE)
                  .u32(320)
                  .tag(TT_STRING, TNS_MEDIA_CODEC)
                  .str("lame")
                  .get(),
              write());
}

// high byte: percentage of sources which rated the file, low byte: average rating * 51
TEST_F(SearchFile, Rating)
{
    file_.rated_count = 1;
    file_.rating = 5;
    EXPECT_EQ(expected(6).tag(TT_UINT16, TN_FILERATING).u16(25 << 8 | 255).get(), write());

    file_.rated_count = 4;
    file_.rating = 12;
    EXPECT_EQ(expected(6).tag(TT_UINT16, TN_FILERATING).u16(100 << 8 | 3 * 51).get(), write());
}

TEST(PacketBuffer, StringIsTruncatedButSkippedCompletely)
{
    const std::string data = Bytes().str("abcdef").u8(42).get();
    struct packet_buffer buf, *pb = &buf;
    char dst[4] = {};
    size_t len = 3;
    uint8_t next = 0;

    PB_INIT(pb, reinterpret_cast<const unsigned char *>(data.data()), data.size());
    PB_READ_STRING(pb, dst, len);
    PB_READ_UINT8(pb, next);
    EXPECT_STREQ("abc", dst);
    EXPECT_EQ(3u, len);
    EXPECT_EQ(42, next);
    return;

malformed:
    FAIL();
}

} // namespace
