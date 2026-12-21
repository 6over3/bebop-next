#include <array>
#include <cstdio>
#include <cstdlib>
#include <new>
#include <source_location>
#include <span>
#include <type_traits>
#include <vector>

#include "arena_fixture.h"
#include "recursive.bb.hpp"

namespace {

std::size_t allocations = 0;

void Check(bool condition,
    std::source_location location = std::source_location::current()) {
  if (!condition) {
    std::fprintf(
        stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
  }
}

using recursion::Node;
using recursion::NodeRef;

static_assert(std::is_same_v<decltype(Node::next), const Node*>);
static_assert(std::is_same_v<decltype(Node::pair), const std::array<Node, 2>*>);
static_assert(std::is_same_v<decltype(NodeRef::next), const NodeRef*>);
static_assert(std::is_aggregate_v<NodeRef>);

Node Leaf(std::uint32_t value) {
  Node node;
  node.value = value;
  return node;
}

void CheckCollections() {
  ArenaFixture decoded_storage;
  Node root = Leaf(1);
  root.next = decoded_storage.Make(Leaf(2));
  root.children = decoded_storage.MakeArray<Node>({Leaf(3), Leaf(4)});
  decoded_storage.SetMap(root.branches, {{"branch", Leaf(5)}});
  decoded_storage.SetMap(root.sorted, {{9, Leaf(6)}, {2, Leaf(7)}});
  decoded_storage.SetMap(root.lookup, {{8, Leaf(8)}});
  root.layers = decoded_storage.MakeArray<bebop::Array<Node>>(
      {decoded_storage.MakeArray<Node>({Leaf(9)})});
  root.pair = decoded_storage.Make(std::array{Leaf(10), Leaf(11)});

  std::array<std::byte, 2048> buffer;
  const auto before = allocations;
  auto size = bebop::EncodedSize(root);
  Check(size.has_value());
  auto written = bebop::EncodeTo(root, buffer);
  Check(written && *written == *size);
  Check(allocations == before);
  auto bytes = std::span(buffer).first(*written);
  auto decoded = bebop::Decode<Node>(bytes, decoded_storage.arena);
  Check(decoded.has_value());
  Check(allocations == before);
  Check(decoded->value == 1u && decoded->next->value == 2u);
  Check(decoded->children->size() == 2 && (*decoded->children)[1].value == 4u);
  Check(Lookup(*decoded->branches, "branch").value == 5u);
  Check(Lookup(*decoded->sorted, 9u).value == 6u &&
        Lookup(*decoded->sorted, 2u).value == 7u);
  Check(Lookup(*decoded->lookup, 8u).value == 8u);
  Check((*decoded->layers)[0][0].value == 9u);
  Check((*decoded->pair)[0].value == 10u && (*decoded->pair)[1].value == 11u);
  const auto view_allocations = allocations;
  auto view = recursion::NodeView::Parse(bytes);
  Check(view && view->value() == 1u);
  Check(view->next()->value() == 2u);
  Check(view->children()->At(1)->value() == 4u);
  std::array<std::size_t, 512> child_offsets;
  bebop::IndexBuffer child_offsets_buffer(child_offsets);
  auto indexed_children = view->children()->Index(child_offsets_buffer);
  Check(indexed_children && indexed_children->At(1)->value() == 4u);
  Check(view->branches()->Find("branch")->value() == 5u);
  Check(view->sorted()->Find(9)->value() == 6u);
  Check(view->lookup()->Find(8)->value() == 8u);
  Check(view->layers()->At(0)->At(0)->value() == 9u);
  Check(view->pair()->At(1)->value() == 11u);
  std::array<std::size_t, 1024> words;
  bebop::IndexBuffer index(words);
  auto cached = view->Index(index);
  static_assert(std::same_as<decltype(view), decltype(cached)>);
  Check(cached && cached->next()->value() == 2u);
  Check(cached->children()->At(1)->value() == 4u);
  Check(cached->branches()->Find("branch")->value() == 5u);
  Check(cached->sorted()->Find(9)->value() == 6u);
  Check(cached->lookup()->Find(8)->value() == 8u);
  Check(cached->layers()->At(0)->At(0)->value() == 9u);
  Check(cached->pair()->At(1)->value() == 11u);
  Check(allocations == view_allocations);

  std::array<std::byte, 8192> lookup_memory;
  bebop::MapLookupStorage lookup(lookup_memory);
  auto prepared = recursion::NodeView::Parse(bytes, bebop::IndexInput(lookup));
  Check(prepared && prepared->branches()->Find("branch")->value() == 5u);
  Check(prepared->lookup()->Find(8)->value() == 8u);
  Check(prepared->pair()->At(1)->value() == 11u);
  Check(allocations == view_allocations);

  const std::array<Node, 2> pair{Leaf(12), Leaf(13)};
  const NodeRef tail{.value = 15};
  const NodeRef reference{.value = 14,
      .next = &tail,
      .children = std::span<const Node>(*root.children),
      .pair = std::span<const Node, 2>(pair)};
  auto reference_size = bebop::EncodedSize(reference);
  auto reference_written = bebop::EncodeTo(reference, buffer);
  Check(reference_written && reference_size &&
        *reference_written == *reference_size);
  auto reference_decoded = bebop::Decode<Node>(
      std::span(buffer).first(*reference_written), decoded_storage.arena);
  Check(reference_decoded && reference_decoded->value == 14u);
  Check(reference_decoded->next->value == 15u);
  Check((*reference_decoded->children)[0].value == 3u);
  Check((*reference_decoded->pair)[1].value == 13u);
}

void CheckDeepChain() {
  constexpr std::size_t count = 10000;
  ArenaFixture decoded_storage(count * sizeof(Node));
  ArenaFixture source_storage(count * sizeof(Node));
  Node root = Leaf(0);
  Node* tail = &root;
  for (std::uint32_t index = 1; index < count; ++index) {
    auto* next = source_storage.Make(Leaf(index));
    tail->next = next;
    tail = next;
  }
  std::vector<std::byte> scratch(count * 512);
  const bebop::DecodeOptions options{
      .max_depth = count, .traversal_scratch = scratch};
  std::vector<std::byte> bytes(count * 32);
  const auto before = allocations;
  auto size = bebop::EncodedSize(root, options);
  auto written = bebop::EncodeTo(root, bytes, options);
  Check(size && written && *size == *written);
  Check(allocations == before);
  auto decoded = bebop::Decode<Node>(
      std::span(bytes).first(*written), decoded_storage.arena, options);
  Check(decoded.has_value());
  const Node* node = &*decoded;
  std::size_t index = 0;
  while (node != nullptr) {
    Check(node->value == index++);
    node = node->next;
  }
  Check(index == count);
  const auto view_allocations = allocations;
  auto view =
      recursion::NodeView::Parse(std::span(bytes).first(*written), options);
  Check(view.has_value());
  std::size_t viewed = 0;
  for (std::optional<recursion::NodeView> current = *view; current;
      current = current->next()) {
    Check(current->value() == viewed++);
  }
  Check(viewed == count);
  Check(allocations == view_allocations);
  std::vector<std::size_t> words(count * 12);
  bebop::IndexBuffer index_buffer(words);
  const auto before_index = allocations;
  auto cached = view->Index(index_buffer, options);
  Check(cached.has_value());
  viewed = 0;
  for (std::optional<recursion::NodeView> current = *cached; current;
      current = current->next()) {
    Check(current->value() == viewed++);
  }
  Check(viewed == count && allocations == before_index);
  decoded = std::unexpected(bebop::Error{});
  Check(allocations == before_index);
  auto leaf = *view;
  while (auto next = leaf.next()) {
    leaf = *next;
  }
  const auto footer =
      static_cast<std::size_t>(leaf.encoded().data() - bytes.data()) +
      leaf.encoded().size() - 1;
  bytes[footer] = std::byte{255};
  decoded_storage.arena.Reset();
  const auto before_failure = allocations;
  auto failed = bebop::Decode<Node>(
      std::span(bytes).first(*written), decoded_storage.arena, options);
  Check(!failed && allocations == before_failure);
  Check(decoded_storage.arena.used() == 0);
}

void CheckDefaultDepth() {
  ArenaFixture source_storage;
  Node root = Leaf(0);
  Node* tail = &root;
  for (std::uint32_t index = 1; index < 64; ++index) {
    auto* next = source_storage.Make(Leaf(index));
    tail->next = next;
    tail = next;
  }
  auto size = bebop::EncodedSize(root);
  Check(size.has_value());
  tail->next = source_storage.Make(Leaf(64));
  auto limited = bebop::EncodedSize(root);
  Check(!limited && limited.error().code == bebop::ErrorCode::kDepthLimit);

  std::array<std::byte, 2048> bytes;
  std::array<std::byte, 8192> index;
  std::array<std::byte, 65536> workspace;
  const auto written = bebop::EncodeTo(root, bytes, bebop::IndexOutput(index),
      {.max_depth = 65, .traversal_scratch = workspace});
  Check(written.has_value());
  const auto packet = std::span(bytes).first(written->payload);
  const auto input = bebop::IndexInput(std::span(index).first(written->index),
      bebop::ViewIndexValidation::kTrusted);
  Check(recursion::NodeView::Parse(packet, input).has_value());
  const auto checked = recursion::NodeView::Parse(
      packet, input, {.traversal_scratch = workspace});
  Check(!checked && checked.error().code == bebop::ErrorCode::kDepthLimit);
}

void CheckFailures() {
  ArenaFixture decoded_storage;
  Node root = Leaf(1);
  auto child = Leaf(2);
  const auto grandchild = Leaf(3);
  child.next = &grandchild;
  root.next = &child;
  auto bytes = bebop::Encode(root);
  Check(bytes.has_value());
  for (std::size_t length = 0; length < bytes->size(); ++length) {
    Check(!bebop::Decode<Node>(
        std::span(*bytes).first(length), decoded_storage.arena));
    Check(!recursion::NodeView::Parse(std::span(*bytes).first(length)));
  }
  auto limited =
      bebop::Decode<Node>(*bytes, decoded_storage.arena, {.max_depth = 2});
  Check(!limited && limited.error().code == bebop::ErrorCode::kDepthLimit);
  auto small = bebop::EncodedSize(root, {.max_depth = 2});
  Check(!small && small.error().code == bebop::ErrorCode::kDepthLimit);
  std::array<std::byte, 4> scratch;
  auto exhausted = bebop::Decode<Node>(
      *bytes, decoded_storage.arena, {.traversal_scratch = scratch});
  Check(!exhausted &&
        exhausted.error().code == bebop::ErrorCode::kScratchTooSmall);
  const auto view_allocations = allocations;
  auto limited_view = recursion::NodeView::Parse(*bytes, {.max_depth = 2});
  Check(!limited_view &&
        limited_view.error().code == bebop::ErrorCode::kDepthLimit);
  auto exhausted_view =
      recursion::NodeView::Parse(*bytes, {.traversal_scratch = scratch});
  Check(!exhausted_view &&
        exhausted_view.error().code == bebop::ErrorCode::kScratchTooSmall);
  Check(allocations == view_allocations);
  std::array<NodeRef, 2> cycle;
  cycle[0].next = &cycle[1];
  cycle[1].next = &cycle[0];
  auto cyclic = bebop::EncodedSize(cycle[0], {.max_depth = 4});
  Check(!cyclic && cyclic.error().code == bebop::ErrorCode::kDepthLimit);
}

Node MakeChain(std::uint32_t count, ArenaFixture& source_storage) {
  Node root = Leaf(0);
  Node* tail = &root;
  for (std::uint32_t index = 1; index < count; ++index) {
    auto* next = source_storage.Make(Leaf(index));
    tail->next = next;
    tail = next;
  }
  return root;
}

void CheckNestedFailureCleanup() {
  ArenaFixture decoded_storage;
  Node root;
  decoded_storage.SetMap(root.sorted,
      {{1, MakeChain(24, decoded_storage)},
          {2, MakeChain(24, decoded_storage)}});
  auto bytes = bebop::Encode(root);
  Check(bytes.has_value());
  auto view = recursion::NodeView::Parse(*bytes);
  Check(view.has_value());
  auto leaf = view->sorted()->Find(2);
  while (leaf->next()) {
    leaf = leaf->next();
  }
  const std::size_t footer =
      static_cast<std::size_t>(leaf->encoded().data() - bytes->data()) +
      leaf->encoded().size() - 1;
  (*bytes)[footer] = std::byte{255};
  const auto before = decoded_storage.arena.used();
  auto failed = bebop::Decode<Node>(*bytes, decoded_storage.arena);
  Check(!failed);
  Check(decoded_storage.arena.used() == before);
}

void CheckNestedTraversal() {
  ArenaFixture decoded_storage;
  recursion::Link link;
  link.value = 19;
  recursion::Link tail;
  tail.value = 23;
  link.next = &tail;
  recursion::Envelope envelope;
  envelope.container = recursion::Container({.link = std::move(link)});
  std::array<std::byte, 4096> scratch;
  std::array<std::byte, 4096> storage;
  const bebop::DecodeOptions options{.traversal_scratch = scratch};
  const auto before = allocations;
  auto size = bebop::EncodedSize(envelope, options);
  auto written = bebop::EncodeTo(envelope, storage, options);
  Check(size && written && *size == *written);
  Check(allocations == before);
  auto decoded = bebop::Decode<recursion::Envelope>(
      std::span(storage).first(*written), decoded_storage.arena, options);
  Check(decoded && decoded->container);
  Check(decoded->container->link().value == 19u);
  Check(decoded->container->link().next->value == 23u);
  const auto view_allocations = allocations;
  auto view = recursion::EnvelopeView::Parse(
      std::span(storage).first(*written), options);
  Check(view && view->container()->link().next()->value() == 23u);
  Check(allocations == view_allocations);
}

std::span<const std::byte> WriteMapNode(bebop::Writer& writer,
    std::span<const std::byte> child,
    std::uint32_t count) {
  const std::size_t start = writer.position();
  Check(writer.Write(std::uint32_t{0}).has_value());
  Check(writer.Write(count).has_value());
  for (std::uint32_t key = count; key != 0; --key) {
    Check(writer.Write(key).has_value());
    Check(writer.WriteBytes(child).has_value());
  }
  const std::array<std::uint8_t, 1> tags{6};
  const std::array<std::uint32_t, 1> offsets{0};
  Check(bebop::FinishMessage(writer, start, tags, offsets).has_value());
  return writer.written().subspan(start);
}

void CheckUnsortedRecursiveMap() {
  auto leaf = bebop::Encode(Leaf(7));
  Check(leaf.has_value());
  constexpr std::uint32_t count = 300;
  std::array<std::byte, 8192> inner_storage;
  bebop::Writer inner_writer(inner_storage);
  const auto inner = WriteMapNode(inner_writer, *leaf, count);
  std::array<std::byte, 16384> outer_storage;
  bebop::Writer outer_writer(outer_storage);
  const auto outer = WriteMapNode(outer_writer, inner, 2);
  const auto before = allocations;
  auto view = recursion::NodeView::Parse(outer);
  Check(view.has_value());
  auto child = view->lookup()->Find(2);
  Check(child && child->lookup()->size() == count);
  Check(child->lookup()->Find(1)->value() == 7u);
  Check(child->lookup()->Find(count)->value() == 7u);
  Check(allocations == before);

}

recursion::Expression Number(std::int32_t value) {
  return recursion::Expression::FromNumber(
      recursion::Expression::Number({.value = value}));
}

void CheckRecursiveUnion() {
  ArenaFixture decoded_storage;
  using Expression = recursion::Expression;
  Expression::Wrapped wrapped;
  const recursion::ExpressionWrapper entry({.expression = Number(19)});
  wrapped.entry = &entry;
  Expression::List list;
  const std::array items{Number(7), Expression::FromWrapped(wrapped)};
  list.items = bebop::Array<Expression>(items);
  const auto next = Number(11);
  list.next = &next;
  auto value = Expression::FromList(std::move(list));
  std::array<std::byte, 4096> storage;
  const auto before = allocations;
  auto size = bebop::EncodedSize(value);
  auto written = bebop::EncodeTo(value, storage);
  Check(size && written && *size == *written);
  auto bytes = std::span(storage).first(*written);
  auto view = recursion::ExpressionView::Parse(bytes);
  Check(view && view->kind() == recursion::ExpressionView::Kind::kList);
  auto list_view = std::get<1>(view->value());
  Check(std::get<0>(list_view.items()->At(0)->value()).value() == 7);
  auto wrapper_view = std::get<2>(list_view.items()->At(1)->value()).entry();
  Check(wrapper_view.has_value());
  Check(std::get<0>(wrapper_view->expression().value()).value() == 19);
  Check(std::get<0>(list_view.next()->value()).value() == 11);
  Check(allocations == before);
  auto decoded = bebop::Decode<Expression>(bytes, decoded_storage.arena);
  Check(decoded.has_value());
  const auto& decoded_list = std::get<1>(decoded->value);
  Check(std::get<0>((*decoded_list.items)[0].value).value() == 7);
  const auto& decoded_wrapped = std::get<2>((*decoded_list.items)[1].value);
  Check(std::get<0>(decoded_wrapped.entry->expression().value).value() == 19);
  Check(std::get<0>(decoded_list.next->value).value() == 11);
  for (std::size_t length = 0; length < bytes.size(); ++length) {
    Check(
        !bebop::Decode<Expression>(bytes.first(length), decoded_storage.arena));
    Check(!recursion::ExpressionView::Parse(bytes.first(length)));
  }

  const auto reference_tail =
      recursion::ExpressionRef::FromNumber({.value = 31});
  const auto reference = recursion::ExpressionRef::FromList(
      {.items = std::span<const Expression>(*std::get<1>(value.value).items),
          .next = &reference_tail});
  auto reference_written = bebop::EncodeTo(reference, storage);
  Check(reference_written.has_value());
  auto reference_decoded = bebop::Decode<Expression>(
      std::span(storage).first(*reference_written), decoded_storage.arena);
  Check(reference_decoded.has_value());
  Check(
      std::get<0>(std::get<1>(reference_decoded->value).next->value).value() ==
      31);
}

void CheckDeepUnion() {
  using Expression = recursion::Expression;
  constexpr std::size_t count = 1000;
  ArenaFixture decoded_storage(count * sizeof(Expression));
  ArenaFixture source_storage(count * sizeof(Expression));
  auto value = Number(97);
  for (std::size_t index = 0; index < count; ++index) {
    Expression::List list;
    list.next = source_storage.Make(value);
    value = Expression::FromList(std::move(list));
  }
  std::vector<std::byte> scratch(count * 1024);
  std::vector<std::byte> storage(count * 32);
  std::vector<std::size_t> words(count * 16);
  bebop::IndexBuffer index_buffer(words);
  const bebop::DecodeOptions options{
      .max_depth = count * 3, .traversal_scratch = scratch};
  const auto before = allocations;
  auto size = bebop::EncodedSize(value, options);
  auto written = bebop::EncodeTo(value, storage, options);
  Check(size && written && *size == *written);
  auto bytes = std::span(storage).first(*written);
  auto view = recursion::ExpressionView::Parse(bytes, options);
  Check(view.has_value());
  auto cached = view->Index(index_buffer, options);
  Check(cached.has_value());
  std::size_t cached_depth = 0;
  while (cached->kind() == recursion::ExpressionView::Kind::kList) {
    cached = std::get<1>(cached->value()).next().value();
    ++cached_depth;
  }
  Check(cached_depth == count);
  Check(std::get<0>(cached->value()).value() == 97);
  std::size_t depth = 0;
  while (view->kind() == recursion::ExpressionView::Kind::kList) {
    view = std::get<1>(view->value()).next().value();
    ++depth;
  }
  Check(depth == count);
  Check(std::get<0>(view->value()).value() == 97);
  Check(allocations == before);
  auto decoded =
      bebop::Decode<Expression>(bytes, decoded_storage.arena, options);
  Check(decoded.has_value());
  const Expression* current = &*decoded;
  depth = 0;
  while (const auto* list = std::get_if<1>(&current->value)) {
    current = list->next;
    ++depth;
  }
  Check(depth == count && std::get<0>(current->value).value() == 97);
  Check(allocations == before);
  decoded_storage.arena.Reset();
  auto limited = recursion::ExpressionView::Parse(bytes, {.max_depth = 20});
  Check(!limited && limited.error().code == bebop::ErrorCode::kDepthLimit);
  auto limited_decode = bebop::Decode<Expression>(
      bytes, decoded_storage.arena, {.max_depth = 20});
  Check(!limited_decode &&
        limited_decode.error().code == bebop::ErrorCode::kDepthLimit);
  Check(decoded_storage.arena.used() == 0);
  Check(allocations == before);
}

void CheckRecursiveUnionUnknown() {
  ArenaFixture decoded_storage;
  using Expression = recursion::Expression;
  const std::array raw{std::byte{4}, std::byte{255}};
  Expression unknown(Expression::Variant(
      std::in_place_index<3>, bebop::UnknownUnion{250, raw}));
  auto bytes = bebop::Encode(unknown);
  Check(bytes.has_value());
  auto decoded = bebop::Decode<Expression>(*bytes, decoded_storage.arena);
  Check(decoded && !decoded->kind());
  const auto& preserved = std::get<3>(decoded->value);
  Check(preserved == std::get<3>(unknown.value));
  Check(preserved.payload.data() == bytes->data() + 5);
  auto view = recursion::ExpressionView::Parse(*bytes);
  Check(view && !view->kind());
  Check(std::get<3>(view->value()).payload.size() == 2);
  std::array<std::size_t, 8> words;
  bebop::IndexBuffer buffer(words);
  auto cached = view->Index(buffer);
  Check(cached && !cached->kind());
  Check(std::get<3>(cached->value()).payload.size() == 2);
  for (std::uint8_t tag : {std::uint8_t{0}, std::uint8_t{1}}) {
    std::get<3>(unknown.value).discriminator = tag;
    auto rejected = bebop::EncodedSize(unknown);
    Check(
        !rejected && rejected.error().code == bebop::ErrorCode::kInvalidUnion);
  }
  (*bytes)[4] = std::byte{0};
  auto rejected_view = recursion::ExpressionView::Parse(*bytes);
  auto rejected = bebop::Decode<Expression>(*bytes, decoded_storage.arena);
  Check(!rejected_view &&
        rejected_view.error().code == bebop::ErrorCode::kInvalidUnion);
  Check(!rejected && rejected.error().code == bebop::ErrorCode::kInvalidUnion);
  const std::array<std::byte, 10> trailing{std::byte{6},
      std::byte{0},
      std::byte{0},
      std::byte{0},
      std::byte{1},
      std::byte{7},
      std::byte{0},
      std::byte{0},
      std::byte{0},
      std::byte{255}};
  auto trailing_view = recursion::ExpressionView::Parse(trailing);
  auto trailing_decode =
      bebop::Decode<Expression>(trailing, decoded_storage.arena);
  Check(!trailing_view &&
        trailing_view.error().code == bebop::ErrorCode::kTrailingData);
  Check(!trailing_decode &&
        trailing_decode.error().code == bebop::ErrorCode::kTrailingData);
}

void CheckStlRecursiveMaps() {
  ArenaFixture fixture;
  std::map<std::uint32_t, Node> ordered;
  Node first = Leaf(10);
  first.next = fixture.Make(Leaf(11));
  Node second = Leaf(20);
  second.next = fixture.Make(Leaf(21));
  ordered.emplace(2u, second);
  ordered.emplace(1u, first);

  bebop::internal::Traversal size_ctx;
  auto ordered_size = bebop::internal::TraverseSize(ordered, size_ctx);
  Check(ordered_size.has_value());
  std::array<std::byte, 512> storage;
  bebop::Writer writer(storage);
  bebop::internal::Traversal encode_ctx;
  Check(bebop::internal::TraverseEncode(writer, ordered, encode_ctx).has_value());
  Check(writer.position() == *ordered_size);

  bebop::Reader reader(writer.written());
  bebop::internal::Traversal decode_ctx({}, &fixture.arena);
  bebop::Map<std::uint32_t, Node, bebop::MapOrder::kSorted> decoded;
  Check(bebop::internal::TraverseDecode(reader, decoded, decode_ctx).has_value());
  Check(reader.remaining() == 0 && decoded.size() == 2);
  Check(Lookup(decoded, 1u).value == 10u &&
        Lookup(decoded, 1u).next->value == 11u);
  Check(Lookup(decoded, 2u).value == 20u &&
        Lookup(decoded, 2u).next->value == 21u);

  std::unordered_map<std::string_view, Node> hashed;
  hashed.emplace("first", first);
  hashed.emplace("second", second);
  bebop::internal::Traversal hash_size_ctx;
  auto hashed_size = bebop::internal::TraverseSize(hashed, hash_size_ctx);
  Check(hashed_size.has_value());
  bebop::Writer hash_writer(storage);
  bebop::internal::Traversal hash_encode_ctx;
  Check(bebop::internal::TraverseEncode(hash_writer, hashed, hash_encode_ctx)
            .has_value());
  Check(hash_writer.position() == *hashed_size);

  bebop::Reader hash_reader(hash_writer.written());
  bebop::internal::Traversal hash_decode_ctx({}, &fixture.arena);
  bebop::Map<std::string_view, Node> decoded_hash;
  Check(bebop::internal::TraverseDecode(
            hash_reader, decoded_hash, hash_decode_ctx)
            .has_value());
  Check(hash_reader.remaining() == 0 && decoded_hash.size() == 2);
  Check(Lookup(decoded_hash, "first").next->value == 11u);
  Check(Lookup(decoded_hash, "second").next->value == 21u);
}

}  // namespace

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif

void* operator new(std::size_t size) {
  ++allocations;
  if (size == 0) {
    size = 1;
  }
  void* pointer = std::malloc(size);
  if (pointer == nullptr) {
    std::abort();
  }
  return pointer;
}

void* operator new[](std::size_t size) {
  return ::operator new(size);
}

void operator delete(void* pointer) noexcept {
  std::free(pointer);
}

void operator delete[](void* pointer) noexcept {
  std::free(pointer);
}

void operator delete(void* pointer, std::size_t) noexcept {
  ::operator delete(pointer);
}

void operator delete[](void* pointer, std::size_t) noexcept {
  ::operator delete[](pointer);
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif

int main() {
  CheckCollections();
  CheckDeepChain();
  CheckDefaultDepth();
  CheckFailures();
  CheckNestedFailureCleanup();
  CheckNestedTraversal();
  CheckUnsortedRecursiveMap();
  CheckRecursiveUnion();
  CheckDeepUnion();
  CheckRecursiveUnionUnknown();
  CheckStlRecursiveMaps();
}
