configure_file(config.h.in config.h @ONLY)

add_library(ed2kd_core STATIC
        client.c
        config.c
        db_sqlite.c
        job.c
        listener.c
        log.c
        packet.c
        portcheck.c
        server.c
        util.c
        )

target_include_directories(ed2kd_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_CURRENT_BINARY_DIR})
target_link_libraries(ed2kd_core PUBLIC
        ed2kd_common
        inih::libinih
        SQLite::SQLite3
        uthash::uthash
        )
if (NOT WIN32)
    target_link_libraries(ed2kd_core PUBLIC libevent::pthreads)
endif ()

add_executable(ed2kd main.c)
target_link_libraries(ed2kd PRIVATE ed2kd_core)

install(TARGETS ed2kd RUNTIME DESTINATION bin)
if (MSVC)
    install(FILES $<TARGET_PDB_FILE:ed2kd> DESTINATION bin OPTIONAL)
endif ()
