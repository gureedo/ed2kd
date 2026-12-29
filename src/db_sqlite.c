#include "db.h"
#include <ctype.h>
#include <threads.h>
#include <string.h>

#include <sqlite3.h>
#include "ed2k_proto.h"
#include "packet.h"
#include "log.h"
#include "client.h"

static uint64_t sdbm(const unsigned char *str, size_t length)
{
    uint64_t hash = 0;
    size_t i;

    for (i = 0; i < length; ++i)
        hash = (*str++) + (hash << 6) + (hash << 16) - hash;

    return hash;
}

#define DB_NAME                 "file:memdb?mode=memory&cache=shared"
#define DB_OPEN_FLAGS           SQLITE_OPEN_CREATE|SQLITE_OPEN_READWRITE|SQLITE_OPEN_NOMUTEX|SQLITE_OPEN_SHAREDCACHE|SQLITE_OPEN_URI
#define MAX_NAME_TERM_LEN       2048

#define DB_CHECK(x)         if (!(x)) goto failed;
#define MAKE_FID(x)         sdbm((x), 16)
#define MAKE_SID(x)         ( ((uint64_t)(x)->id<<32) | (uint64_t)(x)->port )
#define GET_SID_ID(sid)     (uint32_t)((sid)>>32)
#define GET_SID_PORT(sid)   (uint16_t)(sid)

enum query_statements {
    SHARE_FILE,
    SHARE_SRC,
    REMOVE_SRC,
    GET_SRC,
    STMT_COUNT
};

/* Connections share the cache, where a table being read can not be written by
 * another connection (and vice versa): sqlite fails with SQLITE_LOCKED instead of waiting. */
static mtx_t s_db_mutex;

static void init_db_mutex(void)
{
    mtx_init(&s_db_mutex, mtx_plain);
}

static thread_local sqlite3 *s_db;
static thread_local sqlite3_stmt *s_stmt[STMT_COUNT];

bool db_create(void)
{
    static const char query[] =
            "PRAGMA synchronous = 0;"
                    "PRAGMA journal_mode = MEMORY;"

                    "CREATE TABLE IF NOT EXISTS files ("
                    "   fid INTEGER PRIMARY KEY,"
                    "	hash BLOB NOT NULL,"
                    "	name TEXT NOT NULL,"
                    "   ext TEXT,"
                    "   size INTEGER NOT NULL,"
                    "   type INTEGER NOT NULL,"
                    "   srcavail INTEGER DEFAULT 0,"
                    "   srccomplete INTEGER DEFAULT 0,"
                    "   rating INTEGER DEFAULT 0,"
                    "   rated_count INTEGER DEFAULT 0,"
                    "   mlength INTEGER,"
                    "   mbitrate INTEGER,"
                    "   mcodec TEXT"
                    ");"

                    "CREATE VIRTUAL TABLE IF NOT EXISTS fnames USING fts5 ("
                    "   name, content='files', content_rowid='fid', tokenize='unicode61'"
                    ");"

                    "CREATE TABLE IF NOT EXISTS sources ("
                    "   fid INTEGER NOT NULL,"
                    "   sid INTEGER NOT NULL,"
                    "   complete INTEGER,"
                    "   rating INTEGER"
                    ");"
                    "CREATE INDEX IF NOT EXISTS sources_fid_i"
                    "   ON sources(fid);"
                    "CREATE INDEX IF NOT EXISTS sources_sid_i"
                    "   ON sources(sid);"

                    "CREATE TRIGGER IF NOT EXISTS sources_ai AFTER INSERT ON sources BEGIN"
                    "   UPDATE files SET srcavail=srcavail+1,srccomplete=srccomplete+new.complete,"
                    "       rating=rating+new.rating, rated_count = CASE WHEN new.rating<>0 THEN rated_count+1 ELSE rated_count END"
                    "   WHERE fid=new.fid;"
                    "END;"
                    "CREATE TRIGGER IF NOT EXISTS sources_bd BEFORE DELETE ON sources BEGIN"
                    "   UPDATE files SET srcavail=srcavail-1,srccomplete=srccomplete-old.complete,"
                    "       rating=rating-old.rating, rated_count = CASE WHEN old.rating<>0 THEN rated_count-1 ELSE rated_count END"
                    "   WHERE fid=old.fid;"
                    "END;"

                    // delete when no sources available
                    " CREATE TRIGGER IF NOT EXISTS files_au AFTER UPDATE ON files WHEN new.srcavail=0 BEGIN"
                    "   DELETE FROM files WHERE fid=new.fid;"
                    "END;"

                    // update on file name change
                    "CREATE TRIGGER IF NOT EXISTS files_fts1 BEFORE UPDATE ON files WHEN new.name<>old.name BEGIN"
                    "   INSERT INTO fnames(fnames, rowid, name) VALUES('delete', old.fid, old.name);"
                    "END;"
                    "CREATE TRIGGER IF NOT EXISTS files_fts2 AFTER UPDATE ON files WHEN new.name<>old.name BEGIN"
                    "   INSERT INTO fnames(rowid, name) VALUES(new.fid, new.name);"
                    "END;"
                    // delete
                    "CREATE TRIGGER IF NOT EXISTS files_fts3 BEFORE DELETE ON files BEGIN"
                    "   INSERT INTO fnames(fnames, rowid, name) VALUES('delete', old.fid, old.name);"
                    "END;"
                    // insert
                    "CREATE TRIGGER IF NOT EXISTS files_fts4 AFTER INSERT ON files BEGIN"
                    "   INSERT INTO fnames(rowid, name) VALUES(new.fid, new.name);"
                    "END;"

                    "DELETE FROM files;"
                    "INSERT INTO fnames(fnames) VALUES('delete-all');"
                    "DELETE FROM sources;";

    static once_flag mutex_once = ONCE_FLAG_INIT;
    int err;

    call_once(&mutex_once, init_db_mutex);

    if (!sqlite3_threadsafe()) {
        ED2KD_LOGERR("sqlite3 must be threadsafe");
        return false;
    }

    err = sqlite3_open_v2(DB_NAME, &s_db, DB_OPEN_FLAGS, NULL);

    if (SQLITE_OK == err) {
        char *errmsg;

        err = sqlite3_exec(s_db, query, NULL, NULL, &errmsg);
        if (SQLITE_OK != err) {
            ED2KD_LOGERR("failed to execute database init script (%s)", errmsg);
            sqlite3_free(errmsg);
            return false;
        }
    } else {
        ED2KD_LOGERR("failed to create DB (%s)", sqlite3_errmsg(s_db));
        return false;
    }

    return true;
}

bool db_open(void)
{
    int err;
    size_t i;
    static const char *queries[STMT_COUNT] = {
            [SHARE_FILE] =
                    "INSERT INTO files(fid,hash,name,ext,size,type,mlength,mbitrate,mcodec) VALUES(?,?,?,?,?,?,?,?,?)"
                    "   ON CONFLICT(fid) DO UPDATE SET name=excluded.name,ext=excluded.ext,size=excluded.size,"
                    "       type=excluded.type,mlength=excluded.mlength,mbitrate=excluded.mbitrate,mcodec=excluded.mcodec",
            [SHARE_SRC] = "INSERT INTO sources(fid,sid,complete,rating) VALUES(?,?,?,?)",
            [REMOVE_SRC] = "DELETE FROM sources WHERE sid=?",
            [GET_SRC] = "SELECT sid FROM sources WHERE fid=? LIMIT ?",
    };

    mtx_lock(&s_db_mutex);

    err = sqlite3_open_v2(DB_NAME, &s_db, DB_OPEN_FLAGS, NULL);
    DB_CHECK(SQLITE_OK == err);

    for (i = 0; i < STMT_COUNT; ++i) {
        DB_CHECK(SQLITE_OK == sqlite3_prepare_v3(s_db, queries[i], -1, SQLITE_PREPARE_PERSISTENT, &s_stmt[i], NULL));
    }

    mtx_unlock(&s_db_mutex);
    return true;

    failed:
    ED2KD_LOGERR("failed to open DB (%s)", sqlite3_errmsg(s_db));
    db_close();
    mtx_unlock(&s_db_mutex);
    return false;
}

bool db_destroy(void)
{
    return SQLITE_OK == sqlite3_close(s_db);
}

bool db_close(void)
{
    size_t i;
    int err;

    for (i = 0; i < STMT_COUNT; ++i) {
        sqlite3_finalize(s_stmt[i]);
        s_stmt[i] = NULL;
    }

    err = sqlite3_close(s_db);
    s_db = NULL;
    return SQLITE_OK == err;
}

bool db_share_files(const struct pub_file *files, size_t count, const struct client *owner)
{
    mtx_lock(&s_db_mutex);

    DB_CHECK(SQLITE_OK == sqlite3_exec(s_db, "BEGIN", NULL, NULL, NULL));

    while (count-- > 0) {
        sqlite3_stmt *stmt;
        const char *ext;
        int ext_len;
        int i;
        uint64_t fid;

        if (!files->name_len) {
            files++;
            continue;
        }

        fid = MAKE_FID(files->hash);

        // find extension
        ext = file_extension(files->name, files->name_len);
        if (ext)
            ext_len = files->name + files->name_len - ext;
        else
            ext_len = 0;

        i = 1;
        stmt = s_stmt[SHARE_FILE];
        sqlite3_reset(stmt);
        DB_CHECK(SQLITE_OK == sqlite3_bind_int64(stmt, i++, fid));
        DB_CHECK(SQLITE_OK == sqlite3_bind_blob(stmt, i++, files->hash, sizeof(files->hash), SQLITE_STATIC));
        DB_CHECK(SQLITE_OK == sqlite3_bind_text(stmt, i++, files->name, files->name_len, SQLITE_STATIC));
        DB_CHECK(SQLITE_OK == sqlite3_bind_text(stmt, i++, ext, ext_len, SQLITE_STATIC));
        DB_CHECK(SQLITE_OK == sqlite3_bind_int64(stmt, i++, files->size));
        DB_CHECK(SQLITE_OK == sqlite3_bind_int(stmt, i++, files->type));
        DB_CHECK(SQLITE_OK == sqlite3_bind_int64(stmt, i++, files->media_length));
        DB_CHECK(SQLITE_OK == sqlite3_bind_int64(stmt, i++, files->media_bitrate));
        DB_CHECK(SQLITE_OK == sqlite3_bind_text(stmt, i++, files->media_codec, files->media_codec_len, SQLITE_STATIC));
        DB_CHECK(SQLITE_DONE == sqlite3_step(stmt));

        i = 1;
        stmt = s_stmt[SHARE_SRC];
        sqlite3_reset(stmt);
        DB_CHECK(SQLITE_OK == sqlite3_bind_int64(stmt, i++, fid));
        DB_CHECK(SQLITE_OK == sqlite3_bind_int64(stmt, i++, MAKE_SID(owner)));
        DB_CHECK(SQLITE_OK == sqlite3_bind_int(stmt, i++, files->complete));
        DB_CHECK(SQLITE_OK == sqlite3_bind_int(stmt, i++, files->rating));
        DB_CHECK(SQLITE_DONE == sqlite3_step(stmt));

        files++;
    }

    DB_CHECK(SQLITE_OK == sqlite3_exec(s_db, "COMMIT", NULL, NULL, NULL));
    mtx_unlock(&s_db_mutex);
    return true;

    failed:
    ED2KD_LOGERR("failed to add file to db (%s)", sqlite3_errmsg(s_db));
    sqlite3_reset(s_stmt[SHARE_FILE]);
    sqlite3_reset(s_stmt[SHARE_SRC]);
    sqlite3_exec(s_db, "ROLLBACK", NULL, NULL, NULL);
    mtx_unlock(&s_db_mutex);
    return false;
}

bool db_remove_source(const struct client *clnt)
{
    sqlite3_stmt *stmt = s_stmt[REMOVE_SRC];

    mtx_lock(&s_db_mutex);
    sqlite3_reset(stmt);
    DB_CHECK(SQLITE_OK == sqlite3_bind_int64(stmt, 1, MAKE_SID(clnt)));
    DB_CHECK(SQLITE_DONE == sqlite3_step(stmt));
    mtx_unlock(&s_db_mutex);
    return true;

    failed:
    ED2KD_LOGERR("failed to remove sources from db (%s)", sqlite3_errmsg(s_db));
    sqlite3_reset(stmt);
    mtx_unlock(&s_db_mutex);
    return false;
}

/* returns true if UTF-8 character starting at given position may be a part of a word */
static bool is_word_char(const char *str, const char *end)
{
    unsigned char c = (unsigned char) *str;

    if (c < 0x80)
        return isalnum(c);

    /* U+2000..U+207F: dashes, quotes, spaces */
    if (0xE2 == c && end - str > 1 && (0x80 == (unsigned char) str[1] || 0x81 == (unsigned char) str[1]))
        return false;

    /* everything else is left to the tokenizer, continuation bytes do not start a character */
    return c >= 0xC0;
}

/* returns true if there is something to search for */
static bool has_words(const struct search_node *node)
{
    size_t i;

    if (ST_STRING != node->type)
        return has_words(node->left) || has_words(node->right);

    for (i = 0; i < node->str_len; ++i) {
        if (is_word_char(node->str_val + i, node->str_val + node->str_len))
            return true;
    }

    return false;
}

/* Appends words of user's string as quoted phrases, so none of them is taken for FTS syntax.
 * Text in double quotes makes a single phrase. */
static void append_words(sqlite3_str *match, const char *str, size_t len)
{
    const char *end = str + len, *sep = "";

    while (str < end) {
        const char *start, *p;
        bool words = false, quoted = '"' == *str;

        if (quoted)
            str++;

        for (start = str; str < end && '"' != *str && (quoted || (*str && !isspace((unsigned char) *str))); ++str)
            words = words || is_word_char(str, end);

        if (words) {
            sqlite3_str_appendall(match, sep);
            sqlite3_str_appendchar(match, 1, '"');
            for (p = start; p < str; ++p)
                sqlite3_str_appendchar(match, 1, *p ? *p : ' ');
            sqlite3_str_appendchar(match, 1, '"');
            /* prefix search */
            if ('*' == str[-1])
                sqlite3_str_appendchar(match, 1, '*');
            sep = " AND ";
        }

        /* skip separator, but not the quote opening next phrase */
        if (str < end && (quoted || '"' != *str))
            str++;
    }
}

/* appends FTS query for the subtree of strings, which has at least one word */
static void append_match(sqlite3_str *match, const struct search_node *node)
{
    if (ST_STRING == node->type) {
        sqlite3_str_appendchar(match, 1, '(');
        append_words(match, node->str_val, node->str_len);
        sqlite3_str_appendchar(match, 1, ')');
    } else if (!has_words(node->right)) {
        append_match(match, node->left);
    } else if (!has_words(node->left)) {
        append_match(match, node->right);
    } else {
        sqlite3_str_appendchar(match, 1, '(');
        append_match(match, node->left);
        sqlite3_str_appendall(match, ST_AND == node->type ? " AND " : ST_OR == node->type ? " OR " : " NOT ");
        append_match(match, node->right);
        sqlite3_str_appendchar(match, 1, ')');
    }
}

static bool append_int_condition(sqlite3_str *query, const char *condition, uint64_t val)
{
    /* zero means no limit */
    if (val)
        sqlite3_str_appendf(query, "%s%lld", condition, (sqlite3_int64) (val > INT64_MAX ? INT64_MAX : val));
    else
        sqlite3_str_appendchar(query, 1, '1');
    return true;
}

/**
@brief appends FTS query for strings which every result has to match
*/
static void append_required_match(sqlite3_str *match, const struct search_node *node)
{
    if (node->string_term) {
        if (has_words(node)) {
            if (sqlite3_str_length(match))
                sqlite3_str_appendall(match, " AND ");
            append_match(match, node);
        }
    } else if (ST_AND == node->type) {
        append_required_match(match, node->left);
        append_required_match(match, node->right);
    } else if (ST_NOT == node->type) {
        append_required_match(match, node->left);
    }
}

/**
@brief appends SQL condition for the search subtree, all strings are escaped by %Q
@param required   true if strings of this subtree are handled by append_required_match()
@return true on success
*/
static bool append_condition(sqlite3_str *query, const struct search_node *node, bool required)
{
    if (node->string_term) {
        sqlite3_str *match;
        char *match_str;
        int len;

        if (!has_words(node)) {
            sqlite3_str_appendchar(query, 1, '0');
            return true;
        }

        if (required) {
            sqlite3_str_appendchar(query, 1, '1');
            return true;
        }

        match = sqlite3_str_new(s_db);
        append_match(match, node);
        len = sqlite3_str_length(match);
        match_str = sqlite3_str_finish(match);
        if (match_str && len <= MAX_NAME_TERM_LEN)
            sqlite3_str_appendf(query, "f.fid IN (SELECT rowid FROM fnames WHERE fnames MATCH %Q)", match_str);
        else
            len = -1;
        sqlite3_free(match_str);
        return len >= 0;
    }

    switch (node->type) {
        case ST_AND:
        case ST_OR:
        case ST_NOT:
            sqlite3_str_appendchar(query, 1, '(');
            if (!append_condition(query, node->left, required && ST_OR != node->type))
                return false;
            sqlite3_str_appendall(query, ST_AND == node->type ? " AND " : ST_OR == node->type ? " OR " : " AND NOT ");
            if (!append_condition(query, node->right, required && ST_AND == node->type))
                return false;
            sqlite3_str_appendchar(query, 1, ')');
            return true;
        case ST_EXTENSION:
            sqlite3_str_appendf(query, "f.ext=%.*Q", (int) node->str_len, node->str_val);
            return true;
        case ST_CODEC:
            sqlite3_str_appendf(query, "f.mcodec=%.*Q", (int) node->str_len, node->str_val);
            return true;
        case ST_TYPE:
            sqlite3_str_appendf(query, "f.type=%d", (int) get_ed2k_file_type(node->str_val, node->str_len));
            return true;
        case ST_MINSIZE:
            return append_int_condition(query, "f.size>", node->int_val);
        case ST_MAXSIZE:
            return append_int_condition(query, "f.size<", node->int_val);
        case ST_SRCAVAIL:
            return append_int_condition(query, "f.srcavail>", node->int_val);
        case ST_SRCCOMLETE:
            return append_int_condition(query, "f.srccomplete>", node->int_val);
        case ST_MINBITRATE:
            return append_int_condition(query, "f.mbitrate>", node->int_val);
        case ST_MINLENGTH:
            return append_int_condition(query, "f.mlength>", node->int_val);
        default:
            return false;
    }
}

/* returns true if every result has to match some string */
static bool requires_string(const struct search_node *node)
{
    if (node->string_term)
        return true;

    switch (node->type) {
        case ST_AND:
            return requires_string(node->left) || requires_string(node->right);
        case ST_OR:
            return requires_string(node->left) && requires_string(node->right);
        case ST_NOT:
            return requires_string(node->left);
        default:
            return false;
    }
}

bool db_search_files(struct search_node *root, struct evbuffer *buf, size_t *count)
{
    int err;
    sqlite3_stmt *stmt = 0;
    sqlite3_str *query;
    sqlite3_str *match;
    char *query_str, *match_str;
    size_t i;

    /* do not scan the whole database */
    if (!requires_string(root)) {
        *count = 0;
        return true;
    }

    mtx_lock(&s_db_mutex);

    match = sqlite3_str_new(s_db);
    append_required_match(match, root);
    err = SQLITE_OK == sqlite3_str_errcode(match) && sqlite3_str_length(match) <= MAX_NAME_TERM_LEN;
    match_str = sqlite3_str_finish(match);

    query = sqlite3_str_new(s_db);
    sqlite3_str_appendall(query,
            "SELECT f.hash,f.name,f.size,f.type,f.ext,f.srcavail,f.srccomplete,f.rating,f.rated_count,"
                    "  (SELECT sid FROM sources WHERE fid=f.fid LIMIT 1) AS sid,"
                    "  f.mlength,f.mbitrate,f.mcodec "
                    " FROM ");
    /* join reads matches one by one until the limit is reached, IN (SELECT ...) would read all of them */
    if (match_str)
        sqlite3_str_appendf(query, "fnames n JOIN files f ON f.fid=n.rowid WHERE fnames MATCH %Q AND ", match_str);
    else
        sqlite3_str_appendall(query, "files f WHERE ");
    sqlite3_free(match_str);
    err = err && append_condition(query, root, true);
    sqlite3_str_appendf(query, " LIMIT %lld", (sqlite3_int64) *count);
    query_str = sqlite3_str_finish(query);
    if (!err || !query_str) {
        ED2KD_LOGERR("failed to build search query");
        sqlite3_free(query_str);
        mtx_unlock(&s_db_mutex);
        return false;
    }

    err = sqlite3_prepare_v2(s_db, query_str, -1, &stmt, NULL);
    sqlite3_free(query_str);
    DB_CHECK(SQLITE_OK == err);

    i = 0;
    while (((err = sqlite3_step(stmt)) == SQLITE_ROW) && (i < *count)) {
        struct search_file sfile;
        uint64_t sid;
        int col = 0;

        memset(&sfile, 0, sizeof sfile);

        sfile.hash = (const unsigned char *) sqlite3_column_blob(stmt, col++);

        sfile.name_len = sqlite3_column_bytes(stmt, col);
        sfile.name_len = sfile.name_len > MAX_FILENAME_LEN ? MAX_FILENAME_LEN : sfile.name_len;
        sfile.name = (const char *) sqlite3_column_text(stmt, col++);

        sfile.size = sqlite3_column_int64(stmt, col++);
        sfile.type = sqlite3_column_int(stmt, col++);

        sfile.ext_len = sqlite3_column_bytes(stmt, col);
        sfile.ext_len = sfile.ext_len > MAX_FILEEXT_LEN ? MAX_FILEEXT_LEN : sfile.ext_len;
        sfile.ext = (const char *) sqlite3_column_text(stmt, col++);

        sfile.srcavail = sqlite3_column_int(stmt, col++);
        sfile.srccomplete = sqlite3_column_int(stmt, col++);
        sfile.rating = sqlite3_column_int(stmt, col++);
        sfile.rated_count = sqlite3_column_int(stmt, col++);

        sid = sqlite3_column_int64(stmt, col++);
        sfile.client_id = GET_SID_ID(sid);
        sfile.client_port = GET_SID_PORT(sid);

        sfile.media_length = sqlite3_column_int(stmt, col++);
        sfile.media_bitrate = sqlite3_column_int(stmt, col++);

        sfile.media_codec_len = sqlite3_column_bytes(stmt, col);
        sfile.media_codec_len = sfile.media_codec_len > MAX_MCODEC_LEN ? MAX_MCODEC_LEN : sfile.media_codec_len;
        sfile.media_codec = (const char *) sqlite3_column_text(stmt, col++);

        write_search_file(buf, &sfile);

        ++i;
    }

    DB_CHECK((i == *count) || (SQLITE_DONE == err));

    sqlite3_finalize(stmt);
    mtx_unlock(&s_db_mutex);

    *count = i;
    return true;

    failed:
    ED2KD_LOGERR("failed perform search query (%s)", sqlite3_errmsg(s_db));
    sqlite3_finalize(stmt);
    mtx_unlock(&s_db_mutex);

    return false;
}

bool db_get_sources(const unsigned char *hash, struct file_source *sources, uint8_t *count)
{
    sqlite3_stmt *stmt = s_stmt[GET_SRC];
    uint8_t i;
    int err;

    mtx_lock(&s_db_mutex);
    sqlite3_reset(stmt);
    DB_CHECK(SQLITE_OK == sqlite3_bind_int64(stmt, 1, MAKE_FID(hash)));
    DB_CHECK(SQLITE_OK == sqlite3_bind_int(stmt, 2, *count));

    i = 0;
    while (((err = sqlite3_step(stmt)) == SQLITE_ROW) && (i < *count)) {
        uint64_t sid = sqlite3_column_int64(stmt, 0);
        sources[i].ip = GET_SID_ID(sid);
        sources[i].port = GET_SID_PORT(sid);
        ++i;
    }

    DB_CHECK((i == *count) || (SQLITE_DONE == err));

    // release read lock held by unfinished query
    sqlite3_reset(stmt);
    mtx_unlock(&s_db_mutex);

    *count = i;
    return true;

    failed:
    ED2KD_LOGERR("failed to get sources from db (%s)", sqlite3_errmsg(s_db));
    sqlite3_reset(stmt);
    mtx_unlock(&s_db_mutex);
    return false;
}
