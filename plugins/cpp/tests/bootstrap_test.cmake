function(run)
    execute_process(
        COMMAND ${ARGV}
        RESULT_VARIABLE result
        OUTPUT_VARIABLE output
        ERROR_VARIABLE error
    )
    if(NOT result EQUAL 0)
        message(FATAL_ERROR "${ARGV0} failed: ${output}${error}")
    endif()
endfunction()

function(generate generator destination)
    file(MAKE_DIRECTORY "${destination}")
    run("${compiler}" build
        "${source_dir}/bebop/schemas/bebop/descriptor.bop"
        "${source_dir}/bebop/schemas/bebop/plugin.bop"
        -I "${source_dir}/bebop/schemas"
        "--plugin=cpp=${generator}" "--cpp_out=${destination}"
        -D emit_ref=false -D emit_view=false -D emit_reflection=false --quiet
    )
endfunction()

file(REMOVE_RECURSE "${output_dir}")
file(MAKE_DIRECTORY "${output_dir}/source")
foreach(source generator.cc options.cc options.h descriptor.h code_writer.h)
    file(COPY "${source_dir}/plugins/cpp/src/${source}"
        DESTINATION "${output_dir}/source")
endforeach()

generate("${plugin}" "${output_dir}/source/generated")

file(WRITE "${output_dir}/source/mixed_empty.bop" [=[
package mixed_empty;

struct Marker {}

mut struct Tagged {
    marker: Marker;
    id: uint32;
}

mut struct TaggedBatch {
    items: Tagged[];
}
]=])
file(MAKE_DIRECTORY "${output_dir}/source/mixed_empty")
run("${compiler}" build "${output_dir}/source/mixed_empty.bop"
    "--plugin=cpp=${plugin}" "--cpp_out=${output_dir}/source/mixed_empty" --quiet)

file(WRITE "${output_dir}/source/mixed_empty_test.cc" [=[
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <span>

#include "mixed_empty/mixed_empty.bb.hpp"

static void Check(bool condition, const char* name) {
  if (!condition) {
    std::fprintf(stderr, "mixed_empty_test failed: %s\n", name);
    std::abort();
  }
}

static_assert(!bebop::Codec<mixed_empty::Tagged>::kFixed);
static_assert(bebop::Codec<mixed_empty::Tagged>::kMinSize == 4);
static_assert(!bebop::internal::ViewTraits<mixed_empty::Tagged>::kFixed);
static_assert(bebop::internal::ViewTraits<mixed_empty::Tagged>::kFixedSize == 0);
static_assert(!bebop::internal::ViewTraits<mixed_empty::Tagged>::kTrivial);
static_assert(bebop::internal::IndexTraits<mixed_empty::Tagged>::kEnabled);
static_assert(bebop::internal::ViewTraits<mixed_empty::Marker>::kFixed);
static_assert(bebop::internal::ViewTraits<mixed_empty::Marker>::kFixedSize == 0);
static_assert(bebop::internal::ViewTraits<mixed_empty::Marker>::kTrivial);

int main() {
  std::array<std::byte, 4096> arena_bytes{};
  bebop::Arena arena(arena_bytes);

  const mixed_empty::Tagged single{.id = 0x12345678u, .marker = {}};
  auto encoded_single = bebop::Encode(single);
  Check(encoded_single && encoded_single->size() == 4, "encode Tagged");
  auto decoded_single = bebop::Decode<mixed_empty::Tagged>(*encoded_single, arena);
  Check(decoded_single && *decoded_single == single, "decode Tagged");
  auto view_single = mixed_empty::TaggedView::Parse(*encoded_single);
  Check(view_single && view_single->encoded().size() == 4 &&
            view_single->marker().encoded().empty() &&
            view_single->id() == 0x12345678u,
      "parse Tagged view");
  std::array<std::size_t, 64> words{};
  bebop::IndexBuffer buffer(words);
  auto indexed_single = view_single->Index(buffer);
  Check(indexed_single && indexed_single->marker().encoded().empty() &&
            indexed_single->id() == 0x12345678u,
      "index Tagged view");
  std::array<std::byte, 64> payload_buf{};
  std::array<std::byte, 512> index_buf{};
  auto portable_single =
      bebop::EncodeTo(single, payload_buf, bebop::IndexOutput(index_buf));
  Check(portable_single && portable_single->payload == 4,
      "portable encode Tagged");
  auto opened_single = mixed_empty::TaggedView::Parse(
      std::span(payload_buf).first(portable_single->payload),
      bebop::IndexInput(std::span(index_buf).first(portable_single->index)));
  Check(opened_single && opened_single->marker().encoded().empty() &&
            opened_single->id() == 0x12345678u,
      "portable parse Tagged");
  for (std::size_t len = 0; len < encoded_single->size(); ++len) {
    auto trunc_dec = bebop::Decode<mixed_empty::Tagged>(
        std::span(*encoded_single).first(len), arena);
    Check(!trunc_dec && trunc_dec.error().code == bebop::ErrorCode::kTruncated,
        "truncated Tagged decode");
    auto trunc_view =
        mixed_empty::TaggedView::Parse(std::span(*encoded_single).first(len));
    Check(!trunc_view &&
              trunc_view.error().code == bebop::ErrorCode::kTruncated,
        "truncated Tagged view");
  }

  const std::array<mixed_empty::Tagged, 3> items{
      mixed_empty::Tagged{.id = 11u, .marker = {}},
      mixed_empty::Tagged{.id = 22u, .marker = {}},
      mixed_empty::Tagged{.id = 33u, .marker = {}},
  };
  const mixed_empty::TaggedBatch batch{.items = items};
  auto encoded_batch = bebop::Encode(batch);
  Check(encoded_batch && encoded_batch->size() == 16, "encode TaggedBatch");
  auto decoded_batch =
      bebop::Decode<mixed_empty::TaggedBatch>(*encoded_batch, arena);
  Check(decoded_batch && decoded_batch->items.size() == 3 &&
            decoded_batch->items[0].id == 11u &&
            decoded_batch->items[1].id == 22u &&
            decoded_batch->items[2].id == 33u,
      "decode TaggedBatch");
  auto view_batch = mixed_empty::TaggedBatchView::Parse(*encoded_batch);
  Check(view_batch && view_batch->items().size() == 3 &&
            view_batch->items().At(0)->id() == 11u &&
            view_batch->items().At(1)->id() == 22u &&
            view_batch->items().At(2)->id() == 33u &&
            view_batch->items().At(2)->marker().encoded().empty(),
      "parse TaggedBatch view");
  buffer.Reset();
  auto indexed_batch = view_batch->Index(buffer);
  Check(indexed_batch && indexed_batch->items().At(0)->id() == 11u &&
            indexed_batch->items().At(2)->id() == 33u,
      "local index TaggedBatch");
  auto portable_batch =
      bebop::EncodeTo(batch, payload_buf, bebop::IndexOutput(index_buf));
  Check(portable_batch && portable_batch->payload == 16,
      "portable encode TaggedBatch");
  const auto batch_bytes = std::span(payload_buf).first(portable_batch->payload);
  const auto batch_index = std::span(index_buf).first(portable_batch->index);
  auto opened_batch = mixed_empty::TaggedBatchView::Parse(
      batch_bytes, bebop::IndexInput(batch_index));
  Check(opened_batch && opened_batch->items().size() == 3 &&
            opened_batch->items().At(0)->id() == 11u &&
            opened_batch->items().At(1)->id() == 22u &&
            opened_batch->items().At(2)->id() == 33u,
      "portable parse TaggedBatch");
  bebop::MapLookupStorage lookup;
  auto prepared_batch =
      mixed_empty::TaggedBatchView::Parse(batch_bytes, bebop::IndexInput(lookup));
  Check(prepared_batch && prepared_batch->items().At(1)->id() == 22u,
      "prepared parse TaggedBatch");
  return 0;
}
]=])

file(WRITE "${output_dir}/source/CMakeLists.txt" [=[
cmake_minimum_required(VERSION 3.25)
project(bebop_cpp_bootstrap LANGUAGES CXX)
include("${bebop_source_dir}/cmake/BebopClangBuiltins.cmake")
add_library(bebop_cpp INTERFACE)
add_library(bebop::cpp ALIAS bebop_cpp)
include("${bebop_source_dir}/plugins/cpp/cmake/bebop-cpp-config.cmake")
add_executable(bebopc-gen-cpp generator.cc options.cc)
target_compile_features(bebopc-gen-cpp PRIVATE cxx_std_23)
target_link_libraries(bebopc-gen-cpp PRIVATE bebop::cpp)
target_include_directories(bebopc-gen-cpp PRIVATE "${runtime_dir}")
add_executable(mixed_empty_test mixed_empty_test.cc)
target_compile_features(mixed_empty_test PRIVATE cxx_std_23)
target_link_libraries(mixed_empty_test PRIVATE bebop::cpp)
target_include_directories(mixed_empty_test PRIVATE "${runtime_dir}" "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(bebopc-gen-cpp mixed_empty_test PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin")
foreach(config DEBUG RELEASE RELWITHDEBINFO MINSIZEREL)
    set_target_properties(bebopc-gen-cpp mixed_empty_test PROPERTIES
        RUNTIME_OUTPUT_DIRECTORY_${config} "${CMAKE_BINARY_DIR}/bin")
endforeach()
]=])

set(configure "${CMAKE_COMMAND}"
    -S "${output_dir}/source" -B "${output_dir}/build"
    -G "${generator}" "-DCMAKE_CXX_COMPILER=${cxx}"
    -DCMAKE_BUILD_TYPE=Release
    "-Dbebop_source_dir=${source_dir}"
    "-Druntime_dir=${source_dir}/plugins/cpp/include"
)
if(platform)
    list(APPEND configure -A "${platform}")
endif()
if(toolset)
    list(APPEND configure -T "${toolset}")
endif()
foreach(setting sysroot architectures deployment_target)
    if(NOT "${${setting}}" STREQUAL "")
        string(TOUPPER "${setting}" name)
        list(APPEND configure "-DCMAKE_OSX_${name}=${${setting}}")
    endif()
endforeach()
run(${configure})
run("${CMAKE_COMMAND}" --build "${output_dir}/build" --config Release --parallel 2)

set(stage_two "${output_dir}/build/bin/bebopc-gen-cpp")
if(WIN32)
    string(APPEND stage_two ".exe")
endif()
generate("${stage_two}" "${output_dir}/stage_two")

set(mixed_empty_exe "${output_dir}/build/bin/mixed_empty_test")
if(WIN32)
    string(APPEND mixed_empty_exe ".exe")
endif()
run("${mixed_empty_exe}")

foreach(header descriptor.bb.hpp plugin.bb.hpp)
    run("${CMAKE_COMMAND}" -E compare_files
        "${output_dir}/source/generated/${header}"
        "${output_dir}/stage_two/${header}"
    )
endforeach()
