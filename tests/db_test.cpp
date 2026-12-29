#include <gmock/gmock.h>
#include <sqlite3.h>

#include <atomic>
#include <deque>
#include <set>
#include <string>
#include <thread>
#include <vector>

#include "bytes.hpp"

using testing::ElementsAre;
using testing::UnorderedElementsAre;

namespace {

class Db : public testing::Test {
  protected:
    void SetUp() override
    {
        // connections belong to threads; the one which creates the database keeps it alive
        std::thread([] { ASSERT_TRUE(db_create()); }).join();
        ASSERT_TRUE(db_open());
        owner_.id = 0x01020304;
        owner_.port = 4662;
    }

    void TearDown() override
    {
        // index must match the files table whatever the triggers did
        exec("INSERT INTO fnames(fnames, rank) VALUES('integrity-check', 1)");
        EXPECT_TRUE(db_close());
    }

    static void exec(const char *query)
    {
        sqlite3 *db;
        char *error = nullptr;
        ASSERT_EQ(SQLITE_OK, sqlite3_open_v2("file:memdb?mode=memory&cache=shared", &db,
                                             SQLITE_OPEN_READWRITE | SQLITE_OPEN_SHAREDCACHE | SQLITE_OPEN_URI, NULL));
        EXPECT_EQ(SQLITE_OK, sqlite3_exec(db, query, NULL, NULL, &error)) << error;
        sqlite3_free(error);
        sqlite3_close(db);
    }

    static struct pub_file file(char hash, const std::string &name, uint64_t size = 100)
    {
        struct pub_file f = {};
        memcpy(f.hash, hash_of(hash).data(), sizeof(f.hash));
        f.name_len = static_cast<uint16_t>(name.size());
        memcpy(f.name, name.data(), name.size());
        f.size = size;
        return f;
    }

    int share(const std::vector<struct pub_file> &files) { return db_share_files(files.data(), files.size(), &owner_); }

    struct search_node *node(enum search_node_type type)
    {
        nodes_.push_back({});
        nodes_.back().type = type;
        return &nodes_.back();
    }

    struct search_node *str(const std::string &value, enum search_node_type type = ST_STRING)
    {
        struct search_node *n = node(type);
        strings_.push_back(value);
        n->str_val = strings_.back().data();
        n->str_len = static_cast<uint16_t>(value.size());
        n->string_term = ST_STRING == type;
        return n;
    }

    struct search_node *num(enum search_node_type type, uint64_t value)
    {
        struct search_node *n = node(type);
        n->int_val = value;
        return n;
    }

    struct search_node *op(enum search_node_type type, struct search_node *left, struct search_node *right)
    {
        struct search_node *n = node(type);
        n->left = left;
        n->right = right;
        left->parent = right->parent = n;
        n->string_term = left->string_term && right->string_term;
        return n;
    }

    /* returns first letters of hashes of found files */
    std::multiset<char> search(struct search_node *root, size_t limit = 200)
    {
        std::multiset<char> res;
        struct evbuffer *buf = evbuffer_new();
        size_t count = limit;
        if (!db_search_files(root, buf, &count)) {
            ADD_FAILURE() << "search failed";
            evbuffer_free(buf);
            return res;
        }
        for (size_t i = 0; i < count; ++i) {
            struct search_file_entry entry;
            evbuffer_remove(buf, &entry, sizeof(entry));
            res.insert(static_cast<char>(entry.hash[0]));
            for (; entry.tag_count; --entry.tag_count) {
                struct tag_header hdr;
                uint16_t len = 0;
                evbuffer_copyout(buf, &hdr, sizeof(hdr));
                evbuffer_drain(buf, sizeof(hdr) - 1 + hdr.name_len);
                switch (hdr.type) {
                case TT_STRING:
                    evbuffer_remove(buf, &len, sizeof(len));
                    break;
                case TT_UINT16:
                    len = 2;
                    break;
                case TT_UINT32:
                    len = 4;
                    break;
                case TT_UINT64:
                    len = 8;
                    break;
                default:
                    ADD_FAILURE() << "unexpected tag type " << int(hdr.type);
                }
                evbuffer_drain(buf, len);
            }
        }
        EXPECT_EQ(0u, evbuffer_get_length(buf));
        evbuffer_free(buf);
        return res;
    }

    std::vector<uint32_t> sources(char hash)
    {
        struct file_source src[200];
        uint8_t count = 200;
        std::vector<uint32_t> res;
        EXPECT_TRUE(db_get_sources(reinterpret_cast<const unsigned char *>(hash_of(hash).data()), src, &count));
        res.reserve(count);
        for (int i = 0; i < count; ++i)
            res.push_back(src[i].ip);
        return res;
    }

    struct client owner_ = {};

  private:
    std::deque<struct search_node> nodes_;
    std::deque<std::string> strings_;
};

TEST_F(Db, Sources)
{
    ASSERT_TRUE(share({file('a', "a.mp3")}));
    struct client other = {};
    other.id = 5;
    const struct pub_file f = file('a', "a.mp3");
    ASSERT_TRUE(db_share_files(&f, 1, &other));

    EXPECT_THAT(sources('a'), UnorderedElementsAre(0x01020304u, 5u));
    EXPECT_THAT(sources('b'), ElementsAre());
    ASSERT_TRUE(db_remove_source(&other));
    EXPECT_THAT(sources('a'), ElementsAre(0x01020304u));
}

TEST_F(Db, FileIsRemovedWithItsLastSource)
{
    ASSERT_TRUE(share({file('a', "cats.mp3")}));
    EXPECT_THAT(search(str("cats")), ElementsAre('a'));
    ASSERT_TRUE(db_remove_source(&owner_));
    EXPECT_THAT(search(str("cats")), ElementsAre());
}

TEST_F(Db, FileIsFoundByNewNameOnly)
{
    ASSERT_TRUE(share({file('a', "cats.mp3")}));
    ASSERT_TRUE(share({file('a', "dogs.mp3")}));
    EXPECT_THAT(search(str("cats")), ElementsAre());
    EXPECT_THAT(search(str("dogs")), ElementsAre('a'));
}

TEST_F(Db, Limit)
{
    ASSERT_TRUE(share({file('a', "cats 1"), file('b', "cats 2"), file('c', "cats 3")}));
    EXPECT_EQ(2u, search(str("cats"), 2).size());
}

TEST_F(Db, StringOperators)
{
    ASSERT_TRUE(share({file('a', "cats"), file('b', "dogs"), file('c', "cats dogs")}));
    EXPECT_THAT(search(op(ST_AND, str("cats"), str("dogs"))), ElementsAre('c'));
    EXPECT_THAT(search(op(ST_OR, str("cats"), str("dogs"))), ElementsAre('a', 'b', 'c'));
    EXPECT_THAT(search(op(ST_NOT, str("cats"), str("dogs"))), ElementsAre('a'));
}

TEST_F(Db, SeveralWordsInOneString)
{
    ASSERT_TRUE(share({file('a', "big black cats"), file('b', "black dogs")}));
    EXPECT_THAT(search(str("cats big")), ElementsAre('a'));
    EXPECT_THAT(search(str("\"black cats\"")), ElementsAre('a'));
    EXPECT_THAT(search(str("\"cats black\"")), ElementsAre());
}

TEST_F(Db, Constraints)
{
    struct pub_file a = file('a', "cats.mp3", 100), b = file('b', "cats.avi", 5000);
    a.type = FT_AUDIO;
    a.media_bitrate = 320;
    a.media_length = 60;
    a.media_codec_len = 4;
    memcpy(a.media_codec, "lame", 4);
    b.type = FT_VIDEO;
    b.complete = 1;
    ASSERT_TRUE(share({a, b}));

    EXPECT_THAT(search(op(ST_AND, str("cats"), num(ST_MINSIZE, 1000))), ElementsAre('b'));
    EXPECT_THAT(search(op(ST_AND, num(ST_MAXSIZE, 1000), str("cats"))), ElementsAre('a'));
    EXPECT_THAT(search(op(ST_AND, str("cats"), num(ST_MINBITRATE, 200))), ElementsAre('a'));
    EXPECT_THAT(search(op(ST_AND, str("cats"), num(ST_MINLENGTH, 30))), ElementsAre('a'));
    EXPECT_THAT(search(op(ST_AND, str("cats"), num(ST_SRCAVAIL, 1))), ElementsAre());
    EXPECT_THAT(search(op(ST_AND, str("cats"), num(ST_SRCCOMLETE, 0))), ElementsAre('a', 'b'));
    EXPECT_THAT(search(op(ST_AND, str("cats"), str("avi", ST_EXTENSION))), ElementsAre('b'));
    EXPECT_THAT(search(op(ST_AND, str("cats"), str("lame", ST_CODEC))), ElementsAre('a'));
    EXPECT_THAT(search(op(ST_AND, str("cats"), str("Video", ST_TYPE))), ElementsAre('b'));
}

// used to be glued together: "catsdogs"
TEST_F(Db, StringsSeparatedByConstraint)
{
    ASSERT_TRUE(share({file('a', "cats dogs", 5000), file('b', "cats dogs", 10), file('c', "cats", 5000)}));
    EXPECT_THAT(search(op(ST_AND, str("cats"), op(ST_AND, str("dogs"), num(ST_MINSIZE, 1000)))), ElementsAre('a'));
}

TEST_F(Db, OperatorsApplyToConstraints)
{
    ASSERT_TRUE(share({file('a', "cats.mp3"), file('b', "cats.avi"), file('c', "cats.txt"), file('d', "dogs.txt")}));
    EXPECT_THAT(search(op(ST_NOT, str("cats"), str("avi", ST_EXTENSION))), ElementsAre('a', 'c'));
    EXPECT_THAT(search(op(ST_AND, str("cats"), op(ST_OR, str("mp3", ST_EXTENSION), str("avi", ST_EXTENSION)))),
                ElementsAre('a', 'b'));
}

// characters which are special for the full text search or SQL
TEST_F(Db, SpecialCharactersInString)
{
    ASSERT_TRUE(share({file('a', "cats (1999) it's.mp3"), file('b', "dogs AND name")}));
    EXPECT_THAT(search(str("cats (1999")), ElementsAre('a'));
    EXPECT_THAT(search(str("cats )")), ElementsAre('a'));
    EXPECT_THAT(search(str("\"cats")), ElementsAre('a'));
    EXPECT_THAT(search(str("cats - 1999")), ElementsAre('a'));
    EXPECT_THAT(search(str("it's")), ElementsAre('a'));
    EXPECT_THAT(search(str("AND")), ElementsAre('b'));
    EXPECT_THAT(search(str("name:dogs")), ElementsAre());
    EXPECT_THAT(search(str("cats.mp3")), ElementsAre());
    EXPECT_THAT(search(str("s.mp3")), ElementsAre('a'));
    EXPECT_THAT(search(str("mp3' OR 1=1 --")), ElementsAre());
    EXPECT_THAT(search(op(ST_AND, str("cats"), str("it' OR '1", ST_EXTENSION))), ElementsAre());
}

TEST_F(Db, StringWithoutWords)
{
    ASSERT_TRUE(share({file('a', "cats")}));
    EXPECT_THAT(search(str("")), ElementsAre());
    EXPECT_THAT(search(str("-")), ElementsAre());
    EXPECT_THAT(search(op(ST_AND, str("cats"), str("-"))), ElementsAre('a'));
}

TEST_F(Db, WordPrefix)
{
    ASSERT_TRUE(share({file('a', "category"), file('b', "dog")}));
    EXPECT_THAT(search(str("cat")), ElementsAre());
    EXPECT_THAT(search(str("cat*")), ElementsAre('a'));
}

TEST_F(Db, NonAsciiPunctuationIsNotAWord)
{
    ASSERT_TRUE(share({file('a', "cats 1999")}));
    EXPECT_THAT(search(str("cats \xE2\x80\x94 1999")), ElementsAre('a'));
}

TEST_F(Db, NonAsciiName)
{
    ASSERT_TRUE(share({file('a', "\xD0\x9A\xD0\xBE\xD1\x82 1.mp3")}));
    EXPECT_THAT(search(str("\xD0\xBA\xD0\xBE\xD1\x82")), ElementsAre('a'));
}

TEST_F(Db, FailedShareIsRolledBack)
{
    struct pub_file bad = file('b', "cats 2");
    bad.rating = 99;
    exec("CREATE TRIGGER fail BEFORE INSERT ON sources WHEN new.rating=99 BEGIN SELECT RAISE(ABORT, 'test'); END");
    EXPECT_FALSE(share({file('a', "cats 1"), bad}));
    exec("DROP TRIGGER fail");

    EXPECT_THAT(search(str("cats")), ElementsAre());
    EXPECT_THAT(sources('a'), ElementsAre());
    EXPECT_TRUE(share({file('a', "cats 1")}));
    EXPECT_THAT(search(str("cats")), ElementsAre('a'));
}

TEST_F(Db, FileWithoutNameIsSkipped)
{
    ASSERT_TRUE(share({file('a', ""), file('b', "cats")}));
    EXPECT_THAT(sources('a'), ElementsAre());
    EXPECT_THAT(sources('b'), ElementsAre(0x01020304u));
}

// readers used to block writers: "database table is locked"
TEST_F(Db, ConcurrentAccess)
{
    std::atomic<int> failures = 0;
    std::vector<std::thread> threads;

    std::vector<struct pub_file> files;
    for (char c = 'A'; c <= 'Z'; ++c)
        files.push_back(file(c, std::string("cats ") + c));
    ASSERT_TRUE(share(files));

    for (uint32_t t = 1; t <= 4; ++t) {
        threads.emplace_back([&, t] {
            if (!db_open()) {
                ++failures;
                return;
            }
            struct client owner = {};
            struct search_node cats = {};
            owner.id = t;
            cats.type = ST_STRING;
            cats.string_term = 1;
            cats.str_val = "cats";
            cats.str_len = 4;
            for (int i = 0; i < 100; ++i) {
                struct evbuffer *buf = evbuffer_new();
                size_t count = 200;
                uint8_t src_count = 200;
                struct file_source src[200];
                failures += !db_share_files(files.data(), files.size(), &owner);
                failures += !db_search_files(&cats, buf, &count);
                failures += !db_get_sources(files[0].hash, src, &src_count);
                failures += !db_remove_source(&owner);
                evbuffer_free(buf);
            }
            db_close();
        });
    }
    for (auto &thread : threads)
        thread.join();

    EXPECT_EQ(0, failures);
    EXPECT_THAT(sources('A'), ElementsAre(0x01020304u));
}

} // namespace
