file(WRITE "${output_dir}/include_only.c" [=[
#include "c_deprecation.bb.h"
#include "c_deprecation.bb.h"

int main(void)
{
    ActiveRecord value = {0};
    return (int)value.value;
}
]=])
file(WRITE "${output_dir}/use.c" [=[
#include "c_deprecation.bb.h"

[[deprecated("restore reason")]] void old_function(void);

int use(void)
{
    OldRecord record = {0};
    OldRecord_View view = {0};
    OldMessage message = {0};
    OldUnion old_union = {0};
    OldState state = OLD_STATE_ZERO;
    Packet packet = {0};
    Choice choice = {0};
    choice.discriminator = CHOICE_OLD;
    old_function();
    return (int)(record.value + view.length + message.value.value + old_union.discriminator
        + state + packet.old_value.value + choice.old.value + STATE_OLD);
}
]=])
separate_arguments(driver_flags NATIVE_COMMAND "${compiler_flags}")
if(msvc)
    if(compiler_id STREQUAL "Clang")
        set(flags /clang:-std=c23 /Zs /clang:-Werror=deprecated-declarations)
    else()
        set(flags /std:clatest /Zs /we4996)
    endif()
    list(APPEND flags "/I${output_dir}" "/I${runtime_dir}")
    if(compiler_id STREQUAL "Clang")
        list(APPEND flags --)
    endif()
else()
    set(flags -std=c23 -fsyntax-only -Werror=deprecated-declarations
        "-I${output_dir}" "-I${runtime_dir}")
endif()
foreach(name include_only use)
    execute_process(
        COMMAND "${compiler}" ${driver_flags} ${flags} "${output_dir}/${name}.c"
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error
    )
    if(name STREQUAL "include_only")
        if(NOT result EQUAL 0)
            message(FATAL_ERROR "Including generated declarations failed: ${output}${error}")
        endif()
    else()
        if(result EQUAL 0)
            message(FATAL_ERROR "Deprecated declarations did not produce diagnostics")
        endif()
        foreach(reason record message union enum member field branch restore)
            if(NOT "${output}${error}" MATCHES "${reason} reason")
                message(FATAL_ERROR "Missing ${reason} diagnostic: ${output}${error}")
            endif()
        endforeach()
    endif()
endforeach()
