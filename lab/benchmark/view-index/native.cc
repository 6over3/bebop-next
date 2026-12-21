#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <memory>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "workloads.bb.h"
#include "workloads.bb.hpp"

namespace {

using Bytes = std::span<const std::byte>;
using Queries = std::vector<std::uint32_t>;
using Clock = std::chrono::steady_clock;

void Check(bool success, std::string_view operation) {
  if (!success) {
    std::fprintf(stderr,
        "%.*s failed\n",
        static_cast<int>(operation.size()),
        operation.data());
    std::abort();
  }
}

void Check(Bebop_Result result, std::string_view operation) {
  if (result != BEBOP_RESULT_OK) {
    std::fprintf(stderr,
        "%.*s failed (%d)\n",
        static_cast<int>(operation.size()),
        operation.data(),
        static_cast<int>(result));
    std::abort();
  }
}

template <class T>
T Get(bebop::Result<T> result, std::string_view operation) {
  if (!result) {
    std::fprintf(stderr,
        "%.*s failed (%d at byte %zu)\n",
        static_cast<int>(operation.size()),
        operation.data(),
        static_cast<int>(result.error().code),
        result.error().offset);
    std::abort();
  }
  return std::move(*result);
}

template <class T>
void Keep(const T& value) {
  asm volatile("" : : "r"(&value) : "memory");
}

struct Results {
  const char* language;
  std::string_view fixture;
  const char* layout;

  template <class F>
  void Measure(const char* operation,
      std::size_t work,
      const F& run,
      std::int64_t checksum = 0) const {
    constexpr std::size_t kMaxLoops = 65'536;
    std::size_t loops = 1;
    auto measure = [&] {
      const auto start = Clock::now();
      for (std::size_t i = 0; i < loops; ++i) {
        run();
      }
      return std::chrono::duration<double, std::nano>(Clock::now() - start)
          .count();
    };
    while (measure() < 2'000'000 && loops < kMaxLoops) {
      loops *= 2;
    }
    std::array<double, 5> samples{};
    for (auto& time : samples) {
      time = measure() / static_cast<double>(loops * work);
    }
    std::ranges::sort(samples);
    std::printf("%s,%.*s,%s,%s,%.6f,%zu,%lld\n",
        language,
        static_cast<int>(fixture.size()),
        fixture.data(),
        layout,
        operation,
        samples[2],
        work,
        static_cast<long long>(checksum));
  }

  template <class F>
  void Access(const char* operation, std::size_t work, const F& run) const {
    const auto checksum = run();
    Measure(
        operation,
        work,
        [&] {
          Keep(run());
        },
        checksum);
  }
};

std::string Load(std::string_view file) {
  std::ifstream input{std::string(file), std::ios::binary};
  Check(input.is_open(), file);
  return {std::istreambuf_iterator<char>(input), {}};
}

void Save(std::string_view file, Bytes bytes) {
  std::ofstream stream{std::string(file), std::ios::binary};
  stream.write(reinterpret_cast<const char*>(bytes.data()),
      static_cast<std::streamsize>(bytes.size()));
  Check(bool(stream), file);
}

Bytes ToBytes(Bebop_View view) {
  return std::as_bytes(std::span(view.data, view.length));
}

Bebop_View ToC(Bytes bytes) {
  return bebop_view(bytes.data(), bytes.size());
}

auto CContext() {
  auto options = bebop_context_options();
  options.arena_options.max_block_size = 32 * 1024 * 1024;
  std::unique_ptr<Bebop_Context, decltype(&bebop_context_free)> context(
      bebop_context_new(&options), bebop_context_free);
  Check(context != nullptr, "create context");
  return context;
}

Bebop_Writer* Writer(Bebop_Context* context, std::size_t capacity) {
  auto* writer = bebop_context_writer(context, capacity);
  Check(writer != nullptr, "create writer");
  return writer;
}

template <class Record, class Work>
void RunCpp(std::string_view fixture,
    const std::string& artifact,
    Bytes wire,
    const Work& work) {
  std::vector<std::byte> decoded_memory(wire.size() * 16 + 4096);
  bebop::Arena decoded_arena(decoded_memory);
  const auto value = Get(bebop::Decode<Record>(wire, decoded_arena),
      "decode fixture");
  std::vector<std::byte> decode_memory(decoded_memory.size());
  bebop::Arena decode_arena(decode_memory);
  std::vector<std::byte> index_memory(wire.size() * 8 + 4096);
  bebop::Arena index_arena(index_memory);
  std::vector<std::byte> plain(wire.size());
  std::vector<std::byte> payload(wire.size());
  std::vector<std::byte> index(wire.size() * 4 + 128);
  const auto plain_size = Get(bebop::EncodeTo(value, plain), "plain encode");
  const auto size =
      Get(bebop::EncodeTo(value, payload, bebop::IndexOutput(index, &index_arena)),
          "indexed encode");
  Check(plain_size == wire.size() && size.payload == wire.size(),
      "payload length");
  index.resize(size.index);
  Save(artifact + ".payload", payload);
  Save(artifact + ".index", index);

  for (bool indexed : {false, true}) {
    auto* bytes = &plain;
    const char* layout = "plain";
    if (indexed) {
      bytes = &payload;
      layout = "indexed";
    }
    const Results emit{"C++", fixture, layout};
    auto encode = [&](std::span<std::byte> out, std::span<std::byte> metadata) {
      if (indexed) {
        Keep(Get(bebop::EncodeTo(value, out, bebop::IndexOutput(metadata, &index_arena)),
            "encode"));
      } else {
        Keep(Get(bebop::EncodeTo(value, out), "encode"));
      }
      Keep(out);
      Keep(metadata);
    };
    emit.Measure("encode reuse", 1, [&] {
      encode(*bytes, index);
    });
    emit.Measure("encode fresh", 1, [&] {
      std::vector<std::byte> out(bytes->size()), metadata;
      if (indexed) {
        metadata.resize(index.size());
      }
      encode(out, metadata);
    });
    emit.Measure("decode owning", 1, [&] {
      decode_arena.Reset();
      Keep(Get(bebop::Decode<Record>(*bytes, decode_arena), "decode"));
    });
    auto open = [&] {
      if (indexed) {
        return Get(
            bebop::ParseView<Record>(*bytes, bebop::IndexInput(index)),
            "checked open");
      }
      return Get(bebop::ParseView<Record>(*bytes), "plain open");
    };
    emit.Measure("open checked", 1, [&] {
      Keep(open());
    });
    if (indexed) {
      emit.Measure("open trusted", 1, [&] {
        const auto input =
            bebop::IndexInput(index, bebop::ViewIndexValidation::kTrusted);
        Keep(Get(bebop::ParseView<Record>(*bytes, input), "trusted open"));
      });
    }
    work(open(), emit);
  }
  const Results hash{"C++", fixture, "hash"};
  auto open_hash = [&](bebop::MapLookupStorage& storage, bebop::ViewIndexValidation validation) {
    auto input = bebop::IndexInput(index, validation);
    input.map_lookup = &storage;
    return Get(bebop::ParseView<Record>(payload, input), "hash open");
  };
  hash.Measure("open checked", 1, [&] {
    bebop::MapLookupStorage storage;
    Keep(open_hash(storage, bebop::ViewIndexValidation::kChecked));
  });
  hash.Measure("open trusted", 1, [&] {
    bebop::MapLookupStorage storage;
    Keep(open_hash(storage, bebop::ViewIndexValidation::kTrusted));
  });
  bebop::MapLookupStorage storage;
  work(open_hash(storage, bebop::ViewIndexValidation::kChecked), hash);
  const Results local{"C++", fixture, "hash-plain"};
  auto open_local = [&](bebop::MapLookupStorage& lookup) {
    return Get(bebop::ParseView<Record>(plain, bebop::IndexInput(lookup)),
        "local hash open");
  };
  local.Measure("open checked", 1, [&] {
    bebop::MapLookupStorage lookup;
    Keep(open_local(lookup));
  });
  bebop::MapLookupStorage local_storage;
  work(open_local(local_storage), local);
}

template <class Record, class View>
struct CCodec {
  Bebop_Result (*decode)(Bebop_Context*, Bebop_View, Record*);
  Bebop_Result (*encode)(Bebop_Writer*, const Record*, Bebop_Writer*);
  Bebop_Result (*view)(Bebop_View, View*);
  Bebop_Result (*indexed)(
      Bebop_View, Bebop_ViewIndexInput, Bebop_ViewIndexReader*, View*);
};

template <class Record, class View, class Work>
void RunC(std::string_view fixture,
    const std::string& artifact,
    Bytes wire,
    CCodec<Record, View> codec,
    const Work& work) {
  const auto owner = CContext();
  const auto temporary = CContext();
  Record value{};
  Check(codec.decode(owner.get(), ToC(wire), &value), "decode fixture");
  auto* plain = Writer(owner.get(), wire.size());
  auto* payload = Writer(owner.get(), wire.size());
  auto* index = Writer(owner.get(), wire.size());
  Check(codec.encode(plain, &value, nullptr), "plain encode");
  Check(codec.encode(payload, &value, index), "indexed encode");
  const auto index_size = bebop_writer_length(index);
  Check(bebop_writer_length(plain) == wire.size() &&
            bebop_writer_length(payload) == wire.size(),
      "payload length");
  Save(artifact + ".payload", ToBytes(bebop_writer_view(payload)));
  Save(artifact + ".index", ToBytes(bebop_writer_view(index)));

  for (bool indexed : {false, true}) {
    auto* out = plain;
    Bebop_Writer* out_index = nullptr;
    const char* layout = "plain";
    if (indexed) {
      out = payload;
      out_index = index;
      layout = "indexed";
    }
    const Results emit{"C", fixture, layout};
    emit.Measure("encode reuse", 1, [&] {
      bebop_writer_reset(out);
      if (indexed) {
        bebop_writer_reset(index);
      }
      Check(codec.encode(out, &value, out_index), "encode");
      Keep(bebop_writer_view(out));
    });
    emit.Measure("encode fresh", 1, [&] {
      auto* output = Writer(temporary.get(), wire.size());
      Bebop_Writer* metadata = nullptr;
      if (indexed) {
        metadata = Writer(temporary.get(), index_size);
      }
      Check(codec.encode(output, &value, metadata), "fresh encode");
      Keep(bebop_writer_view(output));
      bebop_context_reset(temporary.get());
    });
    const Bebop_View bytes = bebop_writer_view(out);
    emit.Measure("decode owning", 1, [&] {
      Record decoded{};
      Check(codec.decode(temporary.get(), bytes, &decoded), "decode");
      Keep(decoded);
      bebop_context_reset(temporary.get());
    });
    const auto metadata = bebop_writer_view(index);
    auto open = [&](Bebop_ViewIndexReader& reader, bool trusted) {
      View view{};
      if (indexed) {
        Check(codec.indexed(bytes, {metadata, trusted, nullptr}, &reader, &view),
            "indexed open");
      } else {
        Check(codec.view(bytes, &view), "plain open");
      }
      return view;
    };
    emit.Measure("open checked", 1, [&] {
      Bebop_ViewIndexReader storage{};
      Keep(open(storage, false));
    });
    if (indexed) {
      emit.Measure("open trusted", 1, [&] {
        Bebop_ViewIndexReader storage{};
        Keep(open(storage, true));
      });
    }
    Bebop_ViewIndexReader storage{};
    work(open(storage, false), emit);
  }
  const Results hash{"C", fixture, "hash"};
  const auto bytes = bebop_writer_view(payload);
  const auto metadata = bebop_writer_view(index);
  auto open_hash = [&](Bebop_ViewIndexReader& reader, bool trusted) {
    View view{};
    Check(codec.indexed(bytes, {metadata, trusted, temporary.get()}, &reader, &view),
        "hash open");
    return view;
  };
  hash.Measure("open checked", 1, [&] {
    Bebop_ViewIndexReader storage{};
    Keep(open_hash(storage, false));
    bebop_context_reset(temporary.get());
  });
  hash.Measure("open trusted", 1, [&] {
    Bebop_ViewIndexReader storage{};
    Keep(open_hash(storage, true));
    bebop_context_reset(temporary.get());
  });
  Bebop_ViewIndexReader storage{};
  work(open_hash(storage, false), hash);
  bebop_context_reset(temporary.get());
  const Results local{"C", fixture, "hash-plain"};
  auto open_local = [&](Bebop_ViewIndexReader& reader) {
    View view{};
    Check(codec.indexed(bebop_writer_view(plain), {{}, false, temporary.get()}, &reader, &view),
        "local hash open");
    return view;
  };
  local.Measure("open checked", 1, [&] {
    Bebop_ViewIndexReader reader{};
    Keep(open_local(reader));
    bebop_context_reset(temporary.get());
  });
  Bebop_ViewIndexReader local_storage{};
  work(open_local(local_storage), local);
}

std::int64_t StringValue(std::string_view str) {
  return static_cast<std::int64_t>(str.size()) +
         static_cast<unsigned char>(str.front());
}

std::int64_t StringValue(Bebop_String str) {
  Check(str.data != nullptr && str.length > 0, "read string");
  return StringValue(std::string_view(str.data, str.length));
}

bool IsMissing(std::uint32_t row) {
  return row % 8 == 7;
}

std::uint32_t ScoreKey(std::uint32_t row) {
  if (IsMissing(row)) {
    return 0;
  }
  return 1000 + row * 37;
}

void Game(
    bench::GameFrameView view, const Queries& queries, const Results& out) {
  const auto actors = view.actors().value();
  const auto scores = view.scores().value();
  const auto events = view.events().value();
  auto actor = [](const auto& item) {
    return item.id() + StringValue(item.name());
  };
  out.Access("random actor and name", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += actor(*actors.At(row));
    }
    return sum;
  });
  out.Access("actor from root", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += actor(*view.actors()->At(row));
    }
    return sum;
  });
  out.Access("scan actors and names", actors.size(), [&] {
    std::int64_t sum = 0;
    for (auto item : actors) {
      sum += actor(item);
    }
    return sum;
  });
  out.Access("score lookup", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += scores.Find(ScoreKey(row)).value_or(0);
    }
    return sum;
  });
  out.Access("random event header", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      const auto bytes = events.At(row % events.size())->encoded();
      sum += std::to_integer<std::uint8_t>(bytes[4]) + bytes.size();
    }
    return sum;
  });
}

void Game(
    Bench_GameFrame_View view, const Queries& queries, const Results& out) {
  const auto actors = Bench_GameFrame_actors(view);
  const auto scores = Bench_GameFrame_scores(view);
  const auto events = Bench_GameFrame_events(view);
  const auto actor = [](Bench_Actor_View item) {
    return Bench_Actor_id(item) + StringValue(Bench_Actor_name(item));
  };
  out.Access("random actor and name", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += actor(Bench_GameFrame_actors_at(actors, row));
    }
    return sum;
  });
  out.Access("actor from root", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum +=
          actor(Bench_GameFrame_actors_at(Bench_GameFrame_actors(view), row));
    }
    return sum;
  });
  out.Access("scan actors and names", actors.count, [&] {
    std::int64_t sum = 0;
    auto iter = Bench_GameFrame_actors_iter(actors);
    Bench_Actor_View item{};
    while (Bench_GameFrame_actors_next(&iter, &item)) {
      sum += actor(item);
    }
    return sum;
  });
  out.Access("score lookup", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      std::int32_t value{};
      bool found{};
      Check(Bench_GameFrame_scores_find(scores, ScoreKey(row), &value, &found),
          "score lookup");
      if (found) {
        sum += value;
      }
    }
    return sum;
  });
  out.Access("random event header", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      const auto item = Bench_GameFrame_events_at(events, row % events.count);
      sum += item.data[4] + item.length;
    }
    return sum;
  });
}

void Telemetry(bench::TelemetryBatchView view,
    const Queries& queries,
    const Results& out) {
  const auto samples = view.samples();
  const auto channels = view.channels();
  auto reading = [](const auto& sample) {
    return sample.channel() + sample.milliamps();
  };
  out.Access("random sample fields", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += reading(*samples.At(row));
    }
    return sum;
  });
  out.Access("sample from root", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += reading(*view.samples().At(row));
    }
    return sum;
  });
  out.Access("scan sample fields", samples.size(), [&] {
    std::int64_t sum = 0;
    for (auto item : samples) {
      sum += reading(item);
    }
    return sum;
  });
  out.Access("channel unit lookup", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      auto channel =
          channels.Find(static_cast<std::uint16_t>(row % 24 * 3 + 2));
      sum += StringValue(channel->unit());
    }
    return sum;
  });
}

void Telemetry(Bench_TelemetryBatch_View view,
    const Queries& queries,
    const Results& out) {
  const auto samples = Bench_TelemetryBatch_samples(view);
  const auto channels = Bench_TelemetryBatch_channels(view);
  auto reading = [](Bench_Sample_View sample) {
    return Bench_Sample_channel(sample) + Bench_Sample_milliamps(sample);
  };
  out.Access("random sample fields", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += reading(Bench_TelemetryBatch_samples_at(samples, row));
    }
    return sum;
  });
  out.Access("sample from root", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += reading(Bench_TelemetryBatch_samples_at(
          Bench_TelemetryBatch_samples(view), row));
    }
    return sum;
  });
  out.Access("scan sample fields", samples.count, [&] {
    std::int64_t sum = 0;
    auto iter = Bench_TelemetryBatch_samples_iter(samples);
    Bench_Sample_View item{};
    while (Bench_TelemetryBatch_samples_next(&iter, &item)) {
      sum += reading(item);
    }
    return sum;
  });
  out.Access("channel unit lookup", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      Bench_Channel_View channel{};
      bool found = false;
      Check(Bench_TelemetryBatch_channels_find(channels,
                static_cast<std::uint16_t>(row % 24 * 3 + 2),
                &channel,
                &found),
          "channel lookup");
      Check(found, "expected channel");
      sum += StringValue(Bench_Channel_unit(channel));
    }
    return sum;
  });
}

void Assets(
    bench::AssetManifestView view, const Queries& queries, const Results& out) {
  const auto assets = view.assets().value();
  const auto paths = view.by_path().value();
  const auto folders = view.root()->children().value();
  const auto subfolders = folders.At(0)->children().value();
  std::vector<std::string_view> keys;
  for (auto row : queries) {
    if (IsMissing(row)) {
      keys.push_back("missing/asset");
    } else {
      keys.push_back(assets.At(row)->path());
    }
  }
  out.Access("random asset and preview", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      const auto asset = assets.At(row).value();
      const auto preview = asset.preview();
      sum += StringValue(asset.path()) + preview.size() + *preview.At(0);
    }
    return sum;
  });
  out.Access("asset from root", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      const auto asset = view.assets()->At(row).value();
      const auto preview = asset.preview();
      sum += StringValue(asset.path()) + preview.size() + *preview.At(0);
    }
    return sum;
  });
  out.Access("asset path lookup", keys.size(), [&] {
    std::int64_t sum = 0;
    for (auto key : keys) {
      sum += paths.Find(key).value_or(0);
    }
    return sum;
  });
  out.Access("random resource header", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      const auto bytes = assets.At(row)->resource().encoded();
      sum += std::to_integer<std::uint8_t>(bytes[4]) + bytes.size();
    }
    return sum;
  });
  out.Access("nested directory name", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum +=
          StringValue(subfolders.At(row % subfolders.size())->name().value());
    }
    return sum;
  });
}

void Assets(
    Bench_AssetManifest_View view, const Queries& queries, const Results& out) {
  const auto assets = Bench_AssetManifest_assets(view);
  const auto paths = Bench_AssetManifest_by_path(view);
  const auto folders = Bench_Directory_children(Bench_AssetManifest_root(view));
  const auto subfolders =
      Bench_Directory_children(Bench_Directory_children_at(folders, 0));
  std::vector<Bebop_String> keys;
  for (auto row : queries) {
    if (IsMissing(row)) {
      keys.push_back(bebop_string("missing/asset"));
    } else {
      keys.push_back(
          Bench_Asset_path(Bench_AssetManifest_assets_at(assets, row)));
    }
  }
  out.Access("random asset and preview", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      const auto asset = Bench_AssetManifest_assets_at(assets, row);
      const auto preview = Bench_Asset_preview(asset);
      sum += StringValue(Bench_Asset_path(asset)) + preview.length +
             preview.data[0];
    }
    return sum;
  });
  out.Access("asset from root", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      const auto asset =
          Bench_AssetManifest_assets_at(Bench_AssetManifest_assets(view), row);
      const auto preview = Bench_Asset_preview(asset);
      sum += StringValue(Bench_Asset_path(asset)) + preview.length +
             preview.data[0];
    }
    return sum;
  });
  out.Access("asset path lookup", keys.size(), [&] {
    std::int64_t sum = 0;
    for (auto key : keys) {
      std::uint32_t value{};
      bool found{};
      Check(Bench_AssetManifest_by_path_find(paths, key, &value, &found),
          "asset lookup");
      if (found) {
        sum += value;
      }
    }
    return sum;
  });
  out.Access("random resource header", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      const auto asset = Bench_AssetManifest_assets_at(assets, row);
      const auto resource = Bench_Asset_resource(asset);
      sum += resource.data[4] + resource.length;
    }
    return sum;
  });
  out.Access("nested directory name", queries.size(), [&] {
    std::int64_t sum = 0;
    for (auto row : queries) {
      sum += StringValue(Bench_Directory_name(
          Bench_Directory_children_at(subfolders, row % subfolders.count)));
    }
    return sum;
  });
}

}  // namespace

int main(int argc, char** argv) {
  Check(argc == 5, "native LANGUAGE FIXTURE FIXTURE_DIR ARTIFACT_DIR");
  const std::string_view language = argv[1];
  const std::string fixture = argv[2];
  const std::string name = std::string(argv[3]) + "/" + fixture;
  const std::string artifact =
      std::string(argv[4]) + "/" + std::string(language) + "-" + fixture;
  const auto data = Load(name + ".bin");
  const auto wire = std::as_bytes(std::span(data));
  std::ifstream query_file(name + ".queries");
  const Queries queries{std::istream_iterator<std::uint32_t>(query_file), {}};
  Check(queries.size() == 128, "load queries");

  if (fixture.starts_with("game-")) {
    auto measure = [&](auto view, const Results& out) {
      Game(view, queries, out);
    };
    if (language == "cpp") {
      RunCpp<bench::GameFrame>(fixture, artifact, wire, measure);
    } else {
      RunC<Bench_GameFrame, Bench_GameFrame_View>(fixture,
          artifact,
          wire,
          {Bench_GameFrame_decode,
              Bench_GameFrame_encode_to,
              Bench_GameFrame_view,
              Bench_GameFrame_view_from_index},
          measure);
    }
  } else if (fixture.starts_with("telemetry-")) {
    auto measure = [&](auto view, const Results& out) {
      Telemetry(view, queries, out);
    };
    if (language == "cpp") {
      RunCpp<bench::TelemetryBatch>(fixture, artifact, wire, measure);
    } else {
      RunC<Bench_TelemetryBatch, Bench_TelemetryBatch_View>(fixture,
          artifact,
          wire,
          {Bench_TelemetryBatch_decode,
              Bench_TelemetryBatch_encode_to,
              Bench_TelemetryBatch_view,
              Bench_TelemetryBatch_view_from_index},
          measure);
    }
  } else {
    Check(fixture.starts_with("assets-"), "select workload");
    auto measure = [&](auto view, const Results& out) {
      Assets(view, queries, out);
    };
    if (language == "cpp") {
      RunCpp<bench::AssetManifest>(fixture, artifact, wire, measure);
    } else {
      RunC<Bench_AssetManifest, Bench_AssetManifest_View>(fixture,
          artifact,
          wire,
          {Bench_AssetManifest_decode,
              Bench_AssetManifest_encode_to,
              Bench_AssetManifest_view,
              Bench_AssetManifest_view_from_index},
          measure);
    }
  }
}
