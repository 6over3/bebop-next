#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <source_location>
#include <type_traits>

#include "arena_fixture.h"
#include "recursive_wire.bb.h"
#include "recursive_wire.bb.hpp"

namespace {

using CGrid = std::remove_pointer_t<decltype(Recursive_wire_Node::grid.value)>;
static_assert(sizeof(CGrid) == sizeof(Recursive_wire_Node[3][2]));
static_assert(alignof(CGrid) == alignof(Recursive_wire_Node));

void Check(bool condition,
    std::source_location location = std::source_location::current()) {
  if (!condition) {
    std::fprintf(
        stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
  }
}

void CheckCppToC() {
  using Node = recursive_wire::Node;
  ArenaFixture source;
  Node root;
  root.value = 42;
  Node next;
  next.value = 99;
  root.next = &next;
  auto children = source.Allocate<Node>(2);
  children[0].value = 11;
  children[1].value = 22;
  root.children = bebop::Array<Node>(children);
  std::array<Node, 2> pair;
  pair[1].value = 31;
  root.pair = &pair;
  std::array<std::array<Node, 2>, 3> grid;
  grid[2][1].value = 32;
  root.grid = &grid;
  auto groups = source.Allocate<std::array<Node, 2>>(2);
  groups[1][0].value = 33;
  root.groups = bebop::Array<std::array<Node, 2>>(groups);
  auto matrices = source.Allocate<decltype(grid)>(1);
  matrices[0][2][1].value = 34;
  root.matrices = bebop::Array<decltype(grid)>(matrices);
  std::array<std::array<Node, 2>, 3> mapped;
  mapped[1][0].value = 35;
  source.SetMap(root.lookup, {{7, mapped}});
  auto bytes = bebop::Encode(root);
  Check(bytes.has_value());

  Bebop_Context* context = bebop_context_new(nullptr);
  Check(context != nullptr);
  Recursive_wire_Node decoded{};
  const Bebop_View view{
      reinterpret_cast<const std::uint8_t*>(bytes->data()), bytes->size()};
  Check(Recursive_wire_Node_decode(context, view, &decoded) == BEBOP_RESULT_OK);
  Check(decoded.value.has_value && decoded.value.value == 42u);
  Check(decoded.next.has_value && decoded.next.value->value.value == 99u);
  Check(decoded.children.has_value && decoded.children.value.length == 2);
  Check(decoded.children.value.data[0].value.value == 11u);
  Check(decoded.children.value.data[1].value.value == 22u);
  Check(decoded.pair.value->data[1].value.value == 31u);
  Check(decoded.grid.value->data[2][1].value.value == 32u);
  Check(decoded.groups.value.data[1].data[0].value.value == 33u);
  Check(decoded.matrices.value.data[0].data[2][1].value.value == 34u);
  Recursive_wire_Node_View node_view{};
  Check(Recursive_wire_Node_view(view, &node_view) == BEBOP_RESULT_OK);
  Check(Recursive_wire_Node_pair(node_view).count == 2);
  auto pair_iterator =
      Recursive_wire_Node_pair_iter(Recursive_wire_Node_pair(node_view));
  Recursive_wire_Node_View child_view{};
  Check(Recursive_wire_Node_pair_next(&pair_iterator, &child_view));
  Check(Recursive_wire_Node_pair_next(&pair_iterator, &child_view));
  Check(Recursive_wire_Node_value(child_view) == 31u);
  Check(!Recursive_wire_Node_pair_next(&pair_iterator, &child_view));
  Check(Recursive_wire_Node_grid_at(Recursive_wire_Node_grid(node_view), 2)
            .count == 2);
  Check(Recursive_wire_Node_groups_at(Recursive_wire_Node_groups(node_view), 1)
            .count == 2);
  Check(Recursive_wire_Node_matrices_at(
            Recursive_wire_Node_matrices(node_view), 0)
            .count == 3);
  Check(Recursive_wire_Node_encoded_size(&decoded) == bytes->size());
  Bebop_Writer* writer = bebop_context_writer(context, bytes->size());
  Check(writer != nullptr);
  Check(Recursive_wire_Node_encode(writer, &decoded) == BEBOP_RESULT_OK);
  const auto encoded = bebop_writer_view(writer);
  Check(encoded.length == bytes->size());
  Check(std::memcmp(encoded.data, bytes->data(), encoded.length) == 0);

  std::array<std::byte, 4096> payload;
  std::array<std::byte, 4096> index;
  const auto written =
      bebop::EncodeTo(root, payload, bebop::IndexOutput(index));
  Check(written.has_value());
  const auto body = std::span(payload).first(written->payload);
  const auto metadata = std::span(index).first(written->index);
  const auto indexed =
      recursive_wire::NodeView::Parse(body, bebop::IndexInput(metadata));
  Check(indexed.has_value());
  Check(indexed->next()->value() == 99u);
  Check(indexed->lookup()->Find(7)->At(1)->At(0)->value() == 35u);

  bebop_writer_reset(writer);
  Bebop_Writer* c_index = bebop_context_writer(context, 16);
  Check(c_index != nullptr);
  Check(Recursive_wire_Node_encode_to(writer, &decoded, c_index) ==
        BEBOP_RESULT_OK);
  const auto c_body = bebop_writer_view(writer);
  const auto c_metadata = bebop_writer_view(c_index);
  Check(c_body.length == body.size());
  Check(c_metadata.length == metadata.size());
  Check(std::memcmp(c_body.data, body.data(), body.size()) == 0);
  Check(std::memcmp(c_metadata.data, metadata.data(), metadata.size()) == 0);
  bebop_context_free(context);
}

void CheckCToCpp() {
  ArenaFixture decoded_storage;
  Recursive_wire_Node tail{};
  tail.value = {true, 17};
  std::array<Recursive_wire_Node, 2> children{};
  children[0].value = {true, 23};
  children[1].next = {true, &tail};
  Recursive_wire_Node root{};
  root.next = {true, &tail};
  root.children.has_value = true;
  root.children.value = {children.data(), children.size(), children.size()};
  std::remove_pointer_t<decltype(root.pair.value)> pair{};
  pair.data[1].value = {true, 41};
  root.pair = {true, &pair};
  std::remove_pointer_t<decltype(root.grid.value)> grid{};
  grid.data[2][0].value = {true, 42};
  root.grid = {true, &grid};
  std::array<std::remove_pointer_t<decltype(root.groups.value.data)>, 2>
      groups{};
  groups[1].data[1].value = {true, 43};
  root.groups = {true, {groups.data(), groups.size(), groups.size()}};
  std::array<std::remove_pointer_t<decltype(root.matrices.value.data)>, 1>
      matrices{};
  matrices[0].data[2][0].value = {true, 44};
  root.matrices = {true, {matrices.data(), matrices.size(), matrices.size()}};
  Bebop_Context* context = bebop_context_new(nullptr);
  Check(context != nullptr);
  Bebop_Writer* writer =
      bebop_context_writer(context, Recursive_wire_Node_encoded_size(&root));
  Check(writer != nullptr);
  Check(Recursive_wire_Node_encode(writer, &root) == BEBOP_RESULT_OK);
  const auto encoded = bebop_writer_view(writer);
  auto decoded = bebop::Decode<recursive_wire::Node>(
      std::span(
          reinterpret_cast<const std::byte*>(encoded.data), encoded.length),
      decoded_storage.arena);
  Check(decoded.has_value());
  Check(!decoded->value);
  Check(decoded->next->value == 17u);
  Check(decoded->children->size() == 2);
  Check((*decoded->children)[0].value == 23u);
  Check((*decoded->children)[1].next->value == 17u);
  Check((*decoded->pair)[1].value == 41u);
  Check((*decoded->grid)[2][0].value == 42u);
  Check((*decoded->groups)[1][1].value == 43u);
  Check((*decoded->matrices)[0][2][0].value == 44u);
  bebop_context_free(context);
}

void CheckPrimitiveMatrices() {
  recursive_wire::Numbers source;
  using Matrix = std::array<std::array<std::uint32_t, 2>, 3>;
  std::array<Matrix, 2> matrices{};
  matrices[1][2][1] = 123;
  source.matrices = bebop::Array<Matrix>(matrices);
  const auto bytes = bebop::Encode(source);
  Check(bytes.has_value());
  Bebop_Context* context = bebop_context_new(nullptr);
  Check(context != nullptr);
  Recursive_wire_Numbers decoded{};
  const Bebop_View view{
      reinterpret_cast<const std::uint8_t*>(bytes->data()), bytes->size()};
  Check(Recursive_wire_Numbers_decode(context, view, &decoded) ==
        BEBOP_RESULT_OK);
  Check(decoded.matrices.value.length == 2);
  Check(decoded.matrices.value.data[1][2][1] == 123);
  Bebop_Writer* writer = bebop_context_writer(context, bytes->size());
  Check(writer != nullptr);
  Check(Recursive_wire_Numbers_encode(writer, &decoded) == BEBOP_RESULT_OK);
  const auto encoded = bebop_writer_view(writer);
  Check(encoded.length == bytes->size());
  Check(std::memcmp(encoded.data, bytes->data(), encoded.length) == 0);
  bebop_context_free(context);
}

void CheckRecursiveUnionArray() {
  ArenaFixture decoded_storage;
  Recursive_wire_Tree root{};
  root.discriminator = RECURSIVE_WIRE_TREE_BRANCH;
  std::remove_pointer_t<decltype(root.branch.children.value)> children{};
  for (auto& child : children.data) {
    child.discriminator = RECURSIVE_WIRE_TREE_LEAF;
    child.leaf.value = 19;
  }
  root.branch.children = {true, &children};
  const auto& field =
      Recursive_wire_Tree_Branch_refl_descriptor.message_def.fields[0];
  Check(field.indirect);
  Check(field.type->kind == BEBOP_REFLECTION_TYPE_FIXED_ARRAY);
  Check(field.type->fixed_size == 2);
  decltype(root.branch.children.value) reflected_children = nullptr;
  std::memcpy(&reflected_children,
      reinterpret_cast<const char*>(&root.branch) + field.value_offset,
      sizeof(reflected_children));
  Check(reflected_children == &children);
  Bebop_Context* context = bebop_context_new(nullptr);
  Check(context != nullptr);
  Bebop_Writer* writer = bebop_context_writer(context, 0);
  Check(writer != nullptr);
  Check(Recursive_wire_Tree_encode(writer, &root) == BEBOP_RESULT_OK);
  const auto encoded = bebop_writer_view(writer);
  auto decoded = bebop::Decode<recursive_wire::Tree>(
      std::span(
          reinterpret_cast<const std::byte*>(encoded.data), encoded.length),
      decoded_storage.arena);
  Check(decoded.has_value());
  const auto& branch = std::get<0>(decoded->value);
  Check(std::get<1>((*branch.children)[1].value).value == 19);
  auto bytes = bebop::Encode(*decoded);
  Check(bytes && bytes->size() == encoded.length);
  Check(std::memcmp(bytes->data(), encoded.data, encoded.length) == 0);
  Recursive_wire_Tree roundtrip{};
  Check(Recursive_wire_Tree_decode(context, encoded, &roundtrip) ==
        BEBOP_RESULT_OK);
  Check(roundtrip.branch.children.value->data[1].leaf.value == 19);
  bebop_context_free(context);
}

}  // namespace

int main() {
  CheckCppToC();
  CheckCToCpp();
  CheckPrimitiveMatrices();
  CheckRecursiveUnionArray();
}
