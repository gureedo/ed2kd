#include <gmock/gmock.h>

#include "ed2kd.hpp"

TEST(Hex, Hex2Bin)
{
    unsigned char bin[4];
    EXPECT_EQ(0, hex2bin("DEADbeef", bin, sizeof(bin)));
    EXPECT_THAT(bin, testing::ElementsAre(0xDE, 0xAD, 0xBE, 0xEF));
}

TEST(Hex, Hex2BinRejectsInvalidDigits)
{
    unsigned char bin[2];
    EXPECT_EQ(-1, hex2bin("12g4", bin, sizeof(bin)));
    EXPECT_EQ(-1, hex2bin(" 123", bin, sizeof(bin)));
    EXPECT_EQ(-1, hex2bin("0x12", bin, sizeof(bin)));
    EXPECT_EQ(-1, hex2bin("123", bin, sizeof(bin)));
}

TEST(Hex, Bin2Hex)
{
    const unsigned char bin[] = {0xDE, 0xAD, 0x00, 0x0F};
    char hex[sizeof(bin) * 2 + 1];
    EXPECT_EQ(0, bin2hex(bin, hex, sizeof(hex)));
    EXPECT_STREQ("dead000f", hex);
    // no place for null character
    EXPECT_EQ(-1, bin2hex(bin, hex, sizeof(hex) - 1));
}

TEST(FileType, Known)
{
    EXPECT_EQ(FT_AUDIO, get_ed2k_file_type("Audio", 5));
    EXPECT_EQ(FT_VIDEO, get_ed2k_file_type("Video", 5));
    EXPECT_EQ(FT_IMAGE, get_ed2k_file_type("Image", 5));
    EXPECT_EQ(FT_DOCUMENT, get_ed2k_file_type("Doc", 3));
    EXPECT_EQ(FT_PROGRAM, get_ed2k_file_type("Pro", 3));
    EXPECT_EQ(FT_ARCHIVE, get_ed2k_file_type("Arc", 3));
    EXPECT_EQ(FT_CDIMAGE, get_ed2k_file_type("Iso", 3));
    EXPECT_EQ(FT_EMULECOLLECTION, get_ed2k_file_type("EmuleCollection", 15));
    // not null terminated
    EXPECT_EQ(FT_PROGRAM, get_ed2k_file_type("Program", 3));
}

TEST(FileType, UnknownIsAny)
{
    EXPECT_EQ(FT_ANY, get_ed2k_file_type("", 0));
    EXPECT_EQ(FT_ANY, get_ed2k_file_type("A", 1));
    EXPECT_EQ(FT_ANY, get_ed2k_file_type("Audiobook", 9));
    EXPECT_EQ(FT_ANY, get_ed2k_file_type("foo", 3));
}

TEST(FileExtension, Find)
{
    EXPECT_STREQ("mp3", file_extension("song.mp3", 8));
    EXPECT_STREQ("gz", file_extension("a.tar.gz", 0));
    EXPECT_EQ(nullptr, file_extension("README", 6));
    EXPECT_EQ(nullptr, file_extension(".bashrc", 7));
    // dot after the end of name
    EXPECT_EQ(nullptr, file_extension("name.ext", 4));
}

TEST(CopyStr, Truncates)
{
    char dst[4];
    EXPECT_EQ(2u, copy_str(dst, sizeof(dst), "ab"));
    EXPECT_STREQ("ab", dst);
    EXPECT_EQ(3u, copy_str(dst, sizeof(dst), "abcdef"));
    EXPECT_STREQ("abc", dst);
}

TEST(MsecToTimeval, Convert)
{
    struct timeval tv;
    msec_to_timeval(20500, &tv);
    EXPECT_EQ(20, tv.tv_sec);
    EXPECT_EQ(500000, tv.tv_usec);
}

TEST(TokenBucket, RefillsUpToMaximum)
{
    struct token_bucket bucket = {0, time(NULL) - 100};
    EXPECT_TRUE(token_bucket_update(&bucket, 2));
    EXPECT_LE(bucket.tokens, 2);
    EXPECT_GE(bucket.tokens, 1);
}

TEST(TokenBucket, EmptyBucketRejects)
{
    struct token_bucket bucket = {0, time(NULL) + 1};
    EXPECT_FALSE(token_bucket_update(&bucket, 2));
}

TEST(TokenBucket, ClockGoingBackwardsDoesNotTakeTokens)
{
    struct token_bucket bucket = {2, time(NULL) + 3600};
    EXPECT_TRUE(token_bucket_update(&bucket, 2));
    EXPECT_GE(bucket.tokens, 1);
}
