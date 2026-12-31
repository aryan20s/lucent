add_library(lucent_sqlite STATIC
    third_party/sqlite/sqlite3.c
)
target_include_directories(lucent_sqlite PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/third_party/sqlite
)
target_compile_definitions(lucent_sqlite PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_ENABLE_FTS5=1
    SQLITE_TEMP_STORE=2
)
if(MSVC)
    target_compile_options(lucent_sqlite PRIVATE /W0)
else()
    target_compile_options(lucent_sqlite PRIVATE -w)
endif()

add_library(lucent_core STATIC
    src/pad_synth.cpp
    src/decision_cache.cpp
    src/gemini_client.cpp
    src/state_store.cpp
    src/sqlite_store.cpp
    src/activity_files.cpp
    src/scheduler.cpp
    src/checklist.cpp
    src/planner.cpp
    src/recurrence.cpp
    src/activity.cpp
    src/guard_engine.cpp
    src/rule_match.cpp
    src/terminals.cpp
    src/categories.cpp
    src/text_util.cpp
    src/loopback_http.cpp
)

target_include_directories(lucent_core PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)
target_link_libraries(lucent_core PRIVATE lucent_sqlite)

target_compile_features(lucent_core PUBLIC cxx_std_20)

if(MSVC)
    target_compile_options(lucent_core PRIVATE /W4 /permissive- /utf-8)
else()
    target_compile_options(lucent_core PRIVATE -Wall -Wextra)
endif()
