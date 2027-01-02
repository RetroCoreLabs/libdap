cmake_minimum_required(VERSION 3.15)
project(DAP VERSION 0.1.0 LANGUAGES C)

# Set C standard
set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

# Platform-specific settings
if(WIN32)
    # Windows-specific settings
    add_compile_definitions(_CRT_SECURE_NO_WARNINGS)
else()
    # Linux/Unix specific settings
    add_compile_definitions(_GNU_SOURCE)
endif()

# Check for option from parent project
if(NOT DEFINED BUILD_DAP_TEST_TOOLS)
    # If not defined by parent, use our own option
    option(BUILD_EXECUTABLES "Build the dap_debugger and dap_mock_server executables" OFF)
else()
    # Use the option passed by parent project
    set(BUILD_EXECUTABLES ${BUILD_DAP_TEST_TOOLS})
endif()

# Handle cJSON dependency more carefully
if(TARGET cjson_objects)
    set(CJSON_METHOD "INTERNAL")
    message(STATUS "Using internal cJSON object library")
else()
    # Try pkg-config as an alternative
    find_package(PkgConfig QUIET)
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(CJSON QUIET cjson)
        if(CJSON_FOUND)
            set(CJSON_METHOD "PKG_CONFIG")
            message(STATUS "Found cJSON via pkg-config")
        endif()
    endif()
    
    # If neither worked, fallback to system paths
    if(NOT CJSON_METHOD)
        set(CJSON_METHOD "SYSTEM")
        message(STATUS "Using system cJSON library")
    endif()
endif()

# Define the source files for the DAP object library
file(GLOB DAP_SOURCES "libdap/src/*.c")

# Remove error.c from the build (duplicate of dap_error.c)
list(FILTER DAP_SOURCES EXCLUDE REGEX ".*error\\.c$")
# Include dap_error.c specifically
list(APPEND DAP_SOURCES "libdap/src/dap_error.c")

# Create the OBJECT library
add_library(dap_objects OBJECT ${DAP_SOURCES})

# Set include directories
target_include_directories(dap_objects 
    PUBLIC 
        ${CMAKE_CURRENT_SOURCE_DIR}/libdap/include
)

# Threads. Threads::Threads resolves to -lpthread on Linux, to nothing on macOS
# (pthreads live in libSystem) and to winpthreads under MinGW - so it is asked
# for on every platform rather than only on UNIX.
set(THREADS_PREFER_PTHREAD_FLAG ON)
find_package(Threads REQUIRED)
target_link_libraries(dap_objects PUBLIC Threads::Threads)

# Winsock. The transport and client talk sockets through libdap/include/
# dap_net_compat.h, which maps onto ws2_32 here and onto libc everywhere else.
if(WIN32)
    target_link_libraries(dap_objects PUBLIC ws2_32)
endif()

# Handle cJSON based on detection method
if(CJSON_METHOD STREQUAL "INTERNAL")
    target_link_libraries(dap_objects PUBLIC cjson_objects)
elseif(CJSON_METHOD STREQUAL "PKG_CONFIG")
    target_include_directories(dap_objects PUBLIC ${CJSON_INCLUDE_DIRS})
    target_link_libraries(dap_objects PUBLIC ${CJSON_LIBRARIES})
else() # SYSTEM
    # On most systems, cJSON headers are in /usr/include/cjson
    target_include_directories(dap_objects PUBLIC /usr/include/cjson)
    target_link_libraries(dap_objects PUBLIC cjson)
endif()

# Add debugging flags in Debug mode
target_compile_options(dap_objects PRIVATE 
    $<$<CONFIG:Debug>:-g -O0>
    $<$<CONFIG:Release>:-O2>
)

# Add warning flags depending on compiler
if(CMAKE_C_COMPILER_ID MATCHES "GNU|Clang")
    target_compile_options(dap_objects PRIVATE -Wall -Wextra -pedantic)
elseif(MSVC)
    target_compile_options(dap_objects PRIVATE /W4)
endif()

# Set the output directories for all targets
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)

# Collect cJSON link info for executables (OBJECT libs don't propagate transitively)
if(CJSON_METHOD STREQUAL "INTERNAL")
    set(CJSON_LINK_LIBS cjson_objects)
elseif(CJSON_METHOD STREQUAL "PKG_CONFIG")
    set(CJSON_LINK_LIBS ${CJSON_LIBRARIES})
else()
    set(CJSON_LINK_LIBS cjson)
endif()

# Build the DAP test tools if requested
if(BUILD_EXECUTABLES)
    message(STATUS "Building DAP test tools: dap_debugger and dap_mock_server")

    # DAP Debugger executable (original)
    file(GLOB DAP_DEBUGGER_SOURCES "src/dap_debugger/*.c")
    # Exclude the threaded sources from the original debugger
    list(FILTER DAP_DEBUGGER_SOURCES EXCLUDE REGEX ".*_thread.*")
    list(FILTER DAP_DEBUGGER_SOURCES EXCLUDE REGEX ".*main_threaded.*")
    add_executable(dap_debugger ${DAP_DEBUGGER_SOURCES})
    target_link_libraries(dap_debugger PRIVATE dap_objects ${CJSON_LINK_LIBS})
    # Include both libdap/include for headers and src/dap_debugger for local headers
    target_include_directories(dap_debugger PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/dap_debugger
        ${CMAKE_CURRENT_SOURCE_DIR}/libdap/include
    )

    # DAP Debugger Threaded executable (new)
    set(DAP_DEBUGGER_THREADED_SOURCES
        src/dap_debugger/dap_debugger_main_threaded.c
        src/dap_debugger/dap_debugger_threads.c
        src/dap_debugger/dap_client_thread.c
        src/dap_debugger/dap_ui_thread.c
        src/dap_debugger/dap_debugger_commands.c
        src/dap_debugger/dap_debugger_help.c
        src/dap_debugger/dap_debugger_ui.c
        src/dap_debugger/dap_debugger_files.c
        src/dap_debugger/dap_debugger.c
        src/dap_debugger/dap_response_formatter.c
    )
    add_executable(dap_debugger_threaded ${DAP_DEBUGGER_THREADED_SOURCES})
    target_link_libraries(dap_debugger_threaded PRIVATE dap_objects ${CJSON_LINK_LIBS} Threads::Threads readline)
    target_include_directories(dap_debugger_threaded PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/dap_debugger
        ${CMAKE_CURRENT_SOURCE_DIR}/libdap/include
    )

    # DAP Mock Server executable
    file(GLOB DAP_MOCK_SERVER_SOURCES "src/dap_mock_server/*.c")
    add_executable(dap_mock_server ${DAP_MOCK_SERVER_SOURCES})
    target_link_libraries(dap_mock_server PRIVATE dap_objects ${CJSON_LINK_LIBS})
    # Include both libdap/include for headers and src/dap_mock_server for local headers
    target_include_directories(dap_mock_server PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}/src/dap_mock_server
        ${CMAKE_CURRENT_SOURCE_DIR}/libdap/include
    )
else()
    message(STATUS "Skipping DAP test tools build (use --with-dap-tools to enable)")
endif()

# Unit tests (ctest), only when libdap is the top-level project: a parent that adds
# libdap with add_subdirectory (nd100x) keeps its own test list.
if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    enable_testing()
    add_executable(test_server_context tests/test_server_context.c)
    target_link_libraries(test_server_context PRIVATE dap_objects ${CJSON_LINK_LIBS} Threads::Threads)
    target_include_directories(test_server_context PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libdap/include)
    add_test(NAME server_context_tests COMMAND test_server_context)
    add_executable(test_address_text tests/test_address_text.c)
    target_link_libraries(test_address_text PRIVATE dap_objects ${CJSON_LINK_LIBS} Threads::Threads)
    target_include_directories(test_address_text PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libdap/include)
    add_test(NAME address_text_tests COMMAND test_address_text)
    if(NOT WIN32)
        add_executable(test_transport_reconnect tests/test_transport_reconnect.c)
        target_link_libraries(test_transport_reconnect PRIVATE dap_objects ${CJSON_LINK_LIBS} Threads::Threads)
        target_include_directories(test_transport_reconnect PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libdap/include)
        add_test(NAME transport_reconnect_tests COMMAND test_transport_reconnect)
        add_executable(test_client_queue tests/test_client_queue.c)
        target_link_libraries(test_client_queue PRIVATE dap_objects ${CJSON_LINK_LIBS} Threads::Threads)
        target_include_directories(test_client_queue PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/libdap/include)
        add_test(NAME client_queue_tests COMMAND test_client_queue)
    endif()
endif()

# Install rules
install(TARGETS dap_objects
        EXPORT dap_objects-export
        OBJECTS DESTINATION lib
        PUBLIC_HEADER DESTINATION include/libdap
)

if(BUILD_EXECUTABLES)
    install(TARGETS dap_debugger dap_debugger_threaded dap_mock_server
            RUNTIME DESTINATION bin
    )
endif()

# Optionally print source files for debugging
# message(STATUS "DAP sources: ${DAP_SOURCES}") 