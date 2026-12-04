#include <cstdlib>
#include <type_traits>

#include "arena_fixture.h"
#include "cpp.bb.hpp"
#include "numeric.bb.hpp"

static_assert(std::is_same_v<decltype(test::options::OptionEntityState{}.id),
    std::uint64_t>);
static_assert(test::options::kOptionMaxU64 == 0xffffffffffffffffULL);
static_assert(!bebop::reflection::Reflected<test::options::OptionEntityState>);

int main() {
  ArenaFixture decoded_storage;
  test::options::OptionEntityState entity;
  entity.id = 17;
  entity.position = {1, 2, 3};
  auto encoded = bebop::Encode(entity);
  if (!encoded) {
    std::abort();
  }
  auto decoded = bebop::Decode<test::options::OptionEntityState>(
      *encoded, decoded_storage.arena);
  if (!decoded || *decoded != entity) {
    std::abort();
  }
  test::options::OptionOuter nested{
      .inner = test::options::OptionOuter::Inner({.value = 51}),
      .mode = test::options::OptionOuter::Mode::kSecond,
  };
  auto nested_bytes = bebop::Encode(nested);
  if (!nested_bytes) {
    std::abort();
  }
  auto nested_value = bebop::Decode<test::options::OptionOuter>(
      *nested_bytes, decoded_storage.arena);
  if (!nested_value || *nested_value != nested) {
    std::abort();
  }
  test::options::OptionWorldSnapshot snapshot;
  snapshot.tick = 29;
  decoded_storage.SetMap(snapshot.names, {{"name", "value"}});
  auto snapshot_bytes = bebop::Encode(snapshot);
  if (!snapshot_bytes) {
    std::abort();
  }
  auto snapshot_value = bebop::Decode<test::options::OptionWorldSnapshot>(
      *snapshot_bytes, decoded_storage.arena);
  if (!snapshot_value || snapshot_value->tick != 29u ||
      Lookup(*snapshot_value->names, "name") != "value") {
    std::abort();
  }
}
