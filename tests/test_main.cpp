#include <gmock/gmock.h>

#include <event2/thread.h>

#include "ed2kd.hpp"

// defined by main.c in the server
extern "C" {
struct server_instance g_srv;
}

int main(int argc, char *argv[])
{
#ifdef _WIN32
    WSADATA wsa_data;
    if (0 != WSAStartup(MAKEWORD(2, 2), &wsa_data))
        return 1;
    evthread_use_windows_threads();
#else
    evthread_use_pthreads();
#endif
    testing::InitGoogleMock(&argc, argv);
    return RUN_ALL_TESTS();
}
