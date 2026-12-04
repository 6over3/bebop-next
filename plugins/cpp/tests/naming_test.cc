#include <cstdio>
#include <cstdlib>
#include <source_location>

#include "arena_fixture.h"
#include "naming.bb.hpp"

struct ExpectedLayout {
  naming::WideChoice choice;
  std::array<std::uint64_t, 7> block;
  std::uint64_t tail;
};

static_assert(sizeof(naming::AlignedLayout) == sizeof(ExpectedLayout));

namespace {

void Check(bool condition,
    std::source_location location = std::source_location::current()) {
  if (!condition) {
    std::fprintf(
        stderr, "%s:%u: check failed\n", location.file_name(), location.line());
    std::abort();
  }
}

void CheckNames() {
  ArenaFixture decoded_storage;
  static_assert(naming::kFields == 17);
  const naming::Fields fields(naming::Fields::FieldsType{.value = 42});
  Check(fields.value() == 42);
  auto kind = naming::Kind::FromData(fields);
  Check(kind.kind() == naming::Kind::KindType::kData);
  auto bytes = bebop::Encode(kind);
  Check(bytes.has_value());
  auto decoded = bebop::Decode<naming::Kind>(*bytes, decoded_storage.arena);
  Check(decoded && *decoded == kind);
  auto view = naming::KindView::Parse(*bytes);
  Check(view && view->kind() == naming::KindView::Kind::kData);
  Check(std::get<naming::KindView::Data>(view->value()).value() == 42);
  const naming::FieldsRef borrowed{.value = 42};
  const auto reference = naming::KindRef::FromData(borrowed);
  auto encoded_reference = bebop::Encode(reference);
  Check(encoded_reference && *encoded_reference == *bytes);
  auto variant = naming::Variant::FromData(fields);
  static_assert(
      std::same_as<decltype(variant.value), naming::Variant::VariantType>);
  Check(std::get<naming::Variant::Data>(variant.value).value() == 42);
}

void CheckMemberNames() {
  ArenaFixture decoded_storage;
  const naming::MemberNamesRef source{
      .http_server_id = 42,
      .health_points = 100,
      .url = "arena",
      .is_active = true,
      .class_ = 7,
      .ExactName = 9,
  };
  auto bytes = bebop::Encode(source);
  Check(bytes.has_value());
  auto decoded =
      bebop::Decode<naming::MemberNames>(*bytes, decoded_storage.arena);
  Check(decoded.has_value());
  Check(decoded->http_server_id == 42);
  Check(decoded->health_points == 100);
  Check(decoded->url == "arena");
  Check(decoded->is_active);
  Check(decoded->class_ == 7);
  Check(decoded->ExactName == 9);
  auto view = naming::MemberNamesView::Parse(*bytes);
  Check(view && view->http_server_id() == 42 && view->health_points() == 100);
  constexpr const auto& metadata = bebop::Describe<naming::MemberNames>();
  static_assert(metadata.fields[0].name == "HTTPServerID");
  static_assert(metadata.fields[0].cpp_name == "http_server_id");
}

void CheckViewNames() {
  naming::ViewNames source;
  source.encoded = "packet";
  const std::array<std::string_view, 2> names{"first", "last"};
  source.view_index_ = names;
  source.Index = 19;
  auto bytes = bebop::Encode(source);
  Check(bytes.has_value());
  auto view = naming::ViewNamesView::Parse(*bytes);
  Check(view && view->encoded_field() == "packet");
  Check(view->view_index_field().At(1) == "last" && view->Index_field() == 19);
  std::array<std::size_t, 64> words;
  bebop::IndexBuffer buffer(words);
  auto cached = view->Index(buffer);
  Check(cached && cached->encoded_field() == "packet");
  Check(cached->view_index_field().At(1) == "last");
  Check(cached->Index_field() == 19);
}

}  // namespace

int main() {
  CheckNames();
  CheckMemberNames();
  CheckViewNames();
}
