file(MAKE_DIRECTORY "${output_dir}")

foreach(count 63 64 65 255)
    set(schema "package width;\nunion Operation {\n")
    foreach(branch RANGE 1 ${count})
        string(APPEND schema "    Branch${branch}(${branch}): { handle: uint64; };\n")
    endforeach()
    string(APPEND schema "}\n")
    set(source "${output_dir}/inline-${count}.bop")
    file(WRITE "${source}" "${schema}")

    foreach(mode split unity single_header)
        set(destination "${output_dir}/${count}-${mode}")
        execute_process(
            COMMAND "${compiler}" build "${source}" "--plugin=c=${plugin}"
                    "--c_out=${destination}" -D "output_mode=${mode}" --quiet
            RESULT_VARIABLE result
            OUTPUT_VARIABLE output
            ERROR_VARIABLE error
            TIMEOUT 15
        )
        if(NOT result STREQUAL "0")
            message(FATAL_ERROR "${count} inline branches (${mode}): ${output}${error}")
        endif()
        set(extension h)
        if(mode STREQUAL "unity")
            set(extension c)
        endif()
        file(READ "${destination}/inline-${count}.bb.${extension}" generated)
        string(REGEX MATCHALL "struct Width_Operation_Branch[0-9]+ \\{" payloads "${generated}")
        list(LENGTH payloads emitted)
        if(NOT emitted EQUAL count)
            message(FATAL_ERROR "Expected ${count} payload definitions, found ${emitted} (${mode})")
        endif()
    endforeach()
endforeach()
