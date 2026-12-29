add_executable(eb src/main.c)
target_link_libraries(eb PRIVATE ed2kd_common)

install(TARGETS eb RUNTIME DESTINATION bin)
if (MSVC)
    install(FILES $<TARGET_PDB_FILE:eb> DESTINATION bin OPTIONAL)
endif ()
