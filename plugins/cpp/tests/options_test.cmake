function(expect_error option message)
    execute_process(
        COMMAND "${compiler}" build "${schema}"
                -I "${standard_schemas}"
                "--plugin=cpp=${plugin}"
                "--cpp_out=${output_dir}/invalid"
                -D "${option}" --quiet
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error
    )
    if(result EQUAL 0)
        message(FATAL_ERROR "Option '${option}' unexpectedly succeeded")
    endif()
    string(FIND "${output}${error}" "${message}" position)
    if(position EQUAL -1)
        message(FATAL_ERROR "Option '${option}' gave an unexpected error: ${output}${error}")
    endif()
endfunction()

expect_error("cpp_standard=20" "requires C++23")
expect_error("emit_ref=invalid" "requires true or false")
expect_error("emit_view=invalid" "requires true or false")
expect_error("emit_reflection=invalid" "requires true or false")
expect_error("services=client" "services must be none")
expect_error("not_a_cpp_option=true" "Unknown C++ generator option")
expect_error("namespace=invalid..namespace" "identifier is reserved")
expect_error("prefix=1invalid" "Invalid C++ identifier")

function(expect_schema_error name source message)
    set(path "${output_dir}/${name}.bop")
    file(WRITE "${path}" "${source}")
    execute_process(
        COMMAND "${compiler}" build "${path}"
                -I "${standard_schemas}"
                "--plugin=cpp=${plugin}"
                "--cpp_out=${output_dir}/invalid"
                --quiet
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error
    )
    if(result EQUAL 0 OR NOT "${output}${error}" MATCHES "${message}")
        message(FATAL_ERROR "${name} gave an unexpected result: ${output}${error}")
    endif()
endfunction()

expect_schema_error(private_storage "struct Example { fields_: uint32; }"
    "C.. field name conflicts with a generated member")
expect_schema_error(member_case_collision
    "struct Example { healthPoints: uint32; health_points: uint32; }"
    "C.. field name collision")
expect_schema_error(branch_factory
    "struct Payload { value: uint32; } union Choice { Event(1): Payload; FromEvent(2): Payload; }"
    "C.. union branch name collision")
expect_schema_error(constant_collision
    "import \"bebop/cpp.bop\"; const int32 VALUE = 1; @cpp.name(\"kValue\") struct Payload { value: uint32; }"
    "C.. definition name collision")
expect_schema_error(internal_collision
    "import \"bebop/cpp.bop\"; @cpp.name(\"internal\") struct Payload { struct Nested { value: uint32; } nested: Nested; }"
    "C.. definition name collision")
expect_schema_error(view_branch_collision
    "struct A { v: uint32; } struct B { v: uint32; } union Choice { Parse(1): A; ParseType(2): B; }"
    "C.. view union branch collision")
expect_schema_error(view_nested_collision
    "struct Outer { struct Parse { v: uint32; } struct ParseType { v: uint32; } a: Parse; b: ParseType; }"
    "C.. view nested type collision")

file(WRITE "${output_dir}/view_guard.bop"
    "package view_guard;\nstruct P { v: uint32; }\nunion Op { Parse(1): P; Index(2): P; }\nstruct Host { struct Parse { v: uint32; } struct Index { v: uint32; } a: Parse; b: Index; }\n")
execute_process(
    COMMAND "${compiler}" build "${output_dir}/view_guard.bop"
            "--plugin=cpp=${plugin}" "--cpp_out=${output_dir}/view_guard" --quiet
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "View guard generation failed: ${output}${error}")
endif()
file(READ "${output_dir}/view_guard/view_guard.bb.hpp" view_guard_code)
if(NOT view_guard_code MATCHES "using ParseType = ::view_guard::PView;" OR
   NOT view_guard_code MATCHES "using IndexType = ::view_guard::PView;" OR
   NOT view_guard_code MATCHES "using ParseType = ::view_guard::internal::HostParseView;" OR
   NOT view_guard_code MATCHES "using IndexType = ::view_guard::internal::HostIndexView;")
    message(FATAL_ERROR "View type alias collision guard did not rename colliding aliases")
endif()

file(WRITE "${output_dir}/namespace_case.bop"
    "package SchemaScope.GameData; struct Record { requestID: uint32; }")
execute_process(
    COMMAND "${compiler}" build "${output_dir}/namespace_case.bop"
            "--plugin=cpp=${plugin}" "--cpp_out=${output_dir}/namespace_case" --quiet
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Namespace generation failed: ${output}${error}")
endif()
file(READ "${output_dir}/namespace_case/namespace_case.bb.hpp" namespace_code)
if(NOT namespace_code MATCHES "namespace schema_scope::game_data")
    message(FATAL_ERROR "Schema namespaces did not use snake_case")
endif()

file(WRITE "${output_dir}/first.bop" "package first; struct Record { value: uint32; }")
file(WRITE "${output_dir}/second.bop" "package second; struct Record { value: string; }")
execute_process(
    COMMAND "${compiler}" build "${output_dir}/first.bop" "${output_dir}/second.bop"
            "--plugin=cpp=${plugin}" "--cpp_out=${output_dir}/invalid"
            -D namespace=combined --quiet
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)
if(result EQUAL 0 OR NOT "${output}${error}" MATCHES "C.. definition name collision")
    message(FATAL_ERROR "Cross-schema collision gave an unexpected result: ${output}${error}")
endif()

file(READ "${output_dir}/cpp.bb.hpp" generated)
string(FIND "${generated}" "struct OptionEntityStateRef" ref_position)
if(NOT ref_position EQUAL -1)
    message(FATAL_ERROR "emit_ref=false still generated a borrowed type")
endif()

string(FIND "${generated}" "class OptionEntityStateView" view_position)
if(NOT view_position EQUAL -1)
    message(FATAL_ERROR "emit_view=false still generated a view type")
endif()

file(WRITE "${output_dir}/mixed_empty.bop"
    "package mixed_empty;\nstruct Marker {}\nmut struct Tagged { marker: Marker; id: uint32; }\nmut struct TaggedBatch { items: Tagged[]; }\n")
execute_process(
    COMMAND "${compiler}" build "${output_dir}/mixed_empty.bop"
            "--plugin=cpp=${plugin}" "--cpp_out=${output_dir}/mixed_empty" --quiet
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE error
)
if(NOT result EQUAL 0)
    message(FATAL_ERROR "Mixed empty struct generation failed: ${output}${error}")
endif()
file(READ "${output_dir}/mixed_empty/mixed_empty.bb.hpp" mixed_empty_code)
if(NOT mixed_empty_code MATCHES
       "struct ViewTraits<::mixed_empty::Tagged> \\{[^}]*kFixed = false;[^}]*kFixedSize = 0;[^}]*kTrivial = false;")
    message(FATAL_ERROR "Tagged with Marker + uint32 must not have kTrivial = true")
endif()
if(NOT mixed_empty_code MATCHES
       "struct IndexTraits<::mixed_empty::Tagged> \\{[^}]*kEnabled = true;")
    message(FATAL_ERROR "Tagged with Marker + uint32 must enable IndexTraits")
endif()
if(NOT mixed_empty_code MATCHES
       "struct ViewTraits<::mixed_empty::Marker> \\{[^}]*kFixed = true;[^}]*kFixedSize = 0;[^}]*kTrivial = true;")
    message(FATAL_ERROR "Empty Marker struct must remain fixed and trivial")
endif()
