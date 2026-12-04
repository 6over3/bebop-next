find_program(BUN_EXECUTABLE bun)
if(NOT BUN_EXECUTABLE)
    message(STATUS "Bun not found, skipping bebopc-gen-typescript")
    return()
endif()

set(TYPESCRIPT_BUILD_DIR "${CMAKE_CURRENT_BINARY_DIR}")
set(TYPESCRIPT_GENERATOR_DIR "${TYPESCRIPT_BUILD_DIR}/packages/generator")
set(TYPESCRIPT_GENERATOR "${TYPESCRIPT_GENERATOR_DIR}/dist/bebopc-gen-typescript${CMAKE_EXECUTABLE_SUFFIX}")

set(TYPESCRIPT_WORKSPACE_FILES package.json bun.lock tsconfig.base.json)
foreach(file IN LISTS TYPESCRIPT_WORKSPACE_FILES)
    configure_file("${file}" "${TYPESCRIPT_BUILD_DIR}/${file}" COPYONLY)
endforeach()
set(TYPESCRIPT_COPY_COMMANDS)
set(TYPESCRIPT_SOURCES)
foreach(package runtime plugin generator)
    set(source "${CMAKE_CURRENT_SOURCE_DIR}/packages/${package}")
    set(destination "${TYPESCRIPT_BUILD_DIR}/packages/${package}")
    file(GLOB_RECURSE sources CONFIGURE_DEPENDS "${source}/src/*.ts")
    configure_file("${source}/package.json" "${destination}/package.json" COPYONLY)
    configure_file("${source}/tsconfig.json" "${destination}/tsconfig.json" COPYONLY)
    list(APPEND TYPESCRIPT_SOURCES ${sources}
        "${destination}/package.json" "${destination}/tsconfig.json")
    list(APPEND TYPESCRIPT_COPY_COMMANDS
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${destination}/src" "${destination}/dist"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory "${source}/src" "${destination}/src")
endforeach()

add_custom_command(
    OUTPUT "${TYPESCRIPT_GENERATOR}"
    ${TYPESCRIPT_COPY_COMMANDS}
    COMMAND "${BUN_EXECUTABLE}" install --frozen-lockfile
    COMMAND "${BUN_EXECUTABLE}" run --cwd packages/runtime build
    COMMAND "${BUN_EXECUTABLE}" run --cwd packages/plugin build
    COMMAND "${BUN_EXECUTABLE}" run --cwd packages/generator build:binary
    WORKING_DIRECTORY "${TYPESCRIPT_BUILD_DIR}"
    DEPENDS ${TYPESCRIPT_WORKSPACE_FILES} ${TYPESCRIPT_SOURCES}
    COMMENT "Building bebopc-gen-typescript"
    VERBATIM
)

add_custom_target(bebopc-gen-typescript ALL
    DEPENDS "${TYPESCRIPT_GENERATOR}"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${TYPESCRIPT_GENERATOR}"
        "${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/bebopc-gen-typescript${CMAKE_EXECUTABLE_SUFFIX}"
    VERBATIM
)

install(PROGRAMS "${TYPESCRIPT_GENERATOR}" DESTINATION ${CMAKE_INSTALL_BINDIR})
