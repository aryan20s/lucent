cmake_minimum_required(VERSION 3.22.1)
project(lucent_jni LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# Reuse the exact portable C++20 core + SQLite3 WAL engine shared with Windows!
set(LUCENT_CORE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../../../../../core")

add_library(lucent_sqlite_android STATIC
    "${LUCENT_CORE_DIR}/third_party/sqlite/sqlite3.c"
)
target_include_directories(lucent_sqlite_android PUBLIC
    "${LUCENT_CORE_DIR}/third_party/sqlite"
)
target_compile_definitions(lucent_sqlite_android PRIVATE
    SQLITE_THREADSAFE=1
    SQLITE_ENABLE_FTS5=1
    SQLITE_TEMP_STORE=2
)
target_compile_options(lucent_sqlite_android PRIVATE -O2 -w)

add_library(lucent_jni SHARED
    lucent_jni.cpp
    "${LUCENT_CORE_DIR}/src/activity.cpp"
    "${LUCENT_CORE_DIR}/src/guard_engine.cpp"
    "${LUCENT_CORE_DIR}/src/rule_match.cpp"
    "${LUCENT_CORE_DIR}/src/terminals.cpp"
    "${LUCENT_CORE_DIR}/src/categories.cpp"
    "${LUCENT_CORE_DIR}/src/pad_synth.cpp"
    "${LUCENT_CORE_DIR}/src/decision_cache.cpp"
    "${LUCENT_CORE_DIR}/src/gemini_client.cpp"
    "${LUCENT_CORE_DIR}/src/state_store.cpp"
    "${LUCENT_CORE_DIR}/src/sqlite_store.cpp"
    "${LUCENT_CORE_DIR}/src/activity_files.cpp"
    "${LUCENT_CORE_DIR}/src/scheduler.cpp"
    "${LUCENT_CORE_DIR}/src/checklist.cpp"
    "${LUCENT_CORE_DIR}/src/planner.cpp"
    "${LUCENT_CORE_DIR}/src/recurrence.cpp"
    "${LUCENT_CORE_DIR}/src/text_util.cpp"
)

target_include_directories(lucent_jni PRIVATE
    "${LUCENT_CORE_DIR}/include"
)

target_compile_options(lucent_jni PRIVATE -O2 -Wall -Wextra)

find_library(log-lib log)
target_link_libraries(lucent_jni PRIVATE lucent_sqlite_android ${log-lib})
