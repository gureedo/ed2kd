#include "util.h"
#include <event2/util.h>
#include <stdio.h>
#include <string.h>
#include "ed2k_proto.h"

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

static int hex_digit(char c)
{
    if (c >= '0' && c <= '9')
        return c - '0';
    if (c >= 'a' && c <= 'f')
        return c - 'a' + 10;
    if (c >= 'A' && c <= 'F')
        return c - 'A' + 10;
    return -1;
}

int hex2bin(const char *src, unsigned char *dst, size_t dst_len)
{
    size_t i;
    for (i = 0; i < dst_len; ++i) {
        int hi, lo;

        hi = hex_digit(src[i * 2]);
        if (hi < 0)
            return -1;
        lo = hex_digit(src[i * 2 + 1]);
        if (lo < 0)
            return -1;

        dst[i] = (unsigned char)(hi * 16 + lo);
    }

    return 0;
}

int bin2hex(const unsigned char *src, char *dst, size_t dst_len)
{
    size_t i, j;
    static const char hex[] = "0123456789abcdef";

    if (dst_len % 2 == 0)
        return -1;

    for (i = 0, j = 0; i < dst_len - 1; i += 2, j++) {
        dst[i] = hex[(src[j] >> 4) & 0xf];
        dst[i + 1] = hex[src[j] & 0xf];
    }
    dst[dst_len - 1] = '\0';

    return 0;
}

void get_random_user_hash(unsigned char *hash)
{
    evutil_secure_rng_get_bytes((char *)hash, ED2K_HASH_SIZE);
    hash[6] = 14;
    hash[15] = 111;
}

uint8_t get_ed2k_file_type(const char *type, size_t len)
{
    static const struct {
        const char *name;
        uint8_t type;
    } types[] = {
        {FTS_AUDIO,           FT_AUDIO          },
        {FTS_VIDEO,           FT_VIDEO          },
        {FTS_IMAGE,           FT_IMAGE          },
        {FTS_DOCUMENT,        FT_DOCUMENT       },
        {FTS_PROGRAM,         FT_PROGRAM        },
        {FTS_ARCHIVE,         FT_ARCHIVE        },
        {FTS_CDIMAGE,         FT_CDIMAGE        },
        {FTS_EMULECOLLECTION, FT_EMULECOLLECTION},
    };
    size_t i;

    for (i = 0; i < ARRAY_SIZE(types); ++i) {
        if (strlen(types[i].name) == len && 0 == memcmp(types[i].name, type, len))
            return types[i].type;
    }

    return FT_ANY;
}

const char *file_extension(const char *name, size_t len)
{
    const char *ext;

    if (!len)
        len = strlen(name);

    ext = name + len - 1;
    while ((name <= ext) && ('.' != *ext)) {
        ext--;
    }

    /* no dot at all or only a leading one */
    if (ext <= name)
        ext = NULL;
    else
        ext++;

    return ext;
}

size_t copy_str(char *dst, size_t dst_size, const char *src)
{
    evutil_snprintf(dst, dst_size, "%s", src);
    return strlen(dst);
}

void msec_to_timeval(int msec, struct timeval *tv)
{
    tv->tv_sec = msec / 1000;
    tv->tv_usec = (msec % 1000) * 1000L;
}

size_t get_cpu_count(void)
{
#ifdef _WIN32
    SYSTEM_INFO info;
    GetSystemInfo(&info);
    return info.dwNumberOfProcessors;
#else
    long count = sysconf(_SC_NPROCESSORS_ONLN);
    return count > 0 ? (size_t)count : 1;
#endif
}

bool token_bucket_update(struct token_bucket *bucket, double max_tokens)
{
    time_t now = time(NULL);
    time_t passed = now - bucket->last_update;

    // system clock may be set back
    if (passed < 0)
        passed = 0;

    bucket->last_update = now;
    bucket->tokens += (double)passed * max_tokens;
    if (bucket->tokens > max_tokens)
        bucket->tokens = max_tokens;
    if (bucket->tokens < 1.0) {
        return false;
    } else {
        bucket->tokens -= 1.0;
        return true;
    }
}
