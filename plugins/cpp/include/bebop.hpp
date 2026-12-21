//! Bebop C++23 serialization runtime

#ifndef BEBOP_HPP_
#define BEBOP_HPP_

#if defined(__clang__) && defined(_MSC_VER)
#include <vadefs.h>
#undef _CRT_PACKING
#define _CRT_PACKING 16
#endif

#include <algorithm>
#include <array>
#include <bit>
#include <climits>
#include <compare>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <expected>
#include <functional>
#include <iterator>
#include <limits>
#include <map>
#include <memory>
#include <memory_resource>
#include <new>
#include <optional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <tuple>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <variant>
#include <vector>

#if __has_include(<stdfloat>)
#include <stdfloat>
#endif

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wdeprecated-declarations"
#elif defined(_MSC_VER)
#pragma warning(push)
#pragma warning(disable : 4996)
#endif

#if defined(_MSC_VER) && !defined(__MINGW32__)
#if defined(__has_cpp_attribute) && __has_cpp_attribute(msvc::no_unique_address)
#define BEBOP_NO_UNIQUE_ADDRESS [[msvc::no_unique_address]]
#else
#define BEBOP_NO_UNIQUE_ADDRESS
#endif
#elif defined(__has_cpp_attribute) && __has_cpp_attribute(no_unique_address)
#define BEBOP_NO_UNIQUE_ADDRESS [[no_unique_address]]
#else
#define BEBOP_NO_UNIQUE_ADDRESS
#endif

static_assert(CHAR_BIT == 8, "Bebop requires 8-bit bytes");
static_assert(sizeof(bool) == 1, "Bebop requires a one-byte bool");
static_assert(std::endian::native == std::endian::little,
    "Bebop requires a little-endian target");
static_assert(sizeof(float) == 4 && std::numeric_limits<float>::is_iec559 &&
              std::numeric_limits<float>::digits == 24);
static_assert(sizeof(double) == 8 && std::numeric_limits<double>::is_iec559 &&
              std::numeric_limits<double>::digits == 53);

namespace bebop {

#if defined(__SIZEOF_INT128__) && !defined(BEBOP_CPP_NO_NATIVE_INT128)
using Int128 = __int128_t;
using UInt128 = __uint128_t;
inline constexpr bool kHasNativeInt128 = true;
#else
struct UInt128 {
  std::uint64_t low = 0;
  std::uint64_t high = 0;

  friend bool operator==(const UInt128&, const UInt128&) = default;

  friend std::strong_ordering operator<=>(
      UInt128 left, UInt128 right) noexcept {
    const auto high_order = left.high <=> right.high;
    if (high_order != 0) {
      return high_order;
    }
    return left.low <=> right.low;
  }
};

struct Int128 {
  std::uint64_t low = 0;
  std::int64_t high = 0;

  friend bool operator==(const Int128&, const Int128&) = default;

  friend std::strong_ordering operator<=>(Int128 left, Int128 right) noexcept {
    const auto high_order = left.high <=> right.high;
    if (high_order != 0) {
      return high_order;
    }
    return left.low <=> right.low;
  }
};

inline constexpr bool kHasNativeInt128 = false;
#endif

#if defined(__STDCPP_FLOAT16_T__) && !defined(BEBOP_CPP_NO_NATIVE_FLOAT16)
using Float16 = std::float16_t;
inline constexpr bool kHasNativeFloat16 = true;
#elif defined(__FLT16_MANT_DIG__) && !defined(BEBOP_CPP_NO_NATIVE_FLOAT16)
using Float16 = _Float16;
inline constexpr bool kHasNativeFloat16 = true;
#else
struct Float16 {
  std::uint16_t bits = 0;

  constexpr Float16() = default;

  constexpr explicit Float16(float value) : bits(FloatToHalf(value)) {
  }

  constexpr explicit operator float() const noexcept {
    return HalfToFloat(bits);
  }

  friend constexpr bool operator==(Float16 left, Float16 right) noexcept {
    return static_cast<float>(left) == static_cast<float>(right);
  }

 private:
  static constexpr float HalfToFloat(std::uint16_t bits) noexcept {
    const std::uint32_t sign = static_cast<std::uint32_t>(bits & 0x8000u) << 16;
    std::uint32_t exponent = (bits >> 10) & 31u;
    std::uint32_t fraction = bits & 1023u;

    if (exponent == 0) {
      if (fraction == 0) {
        return std::bit_cast<float>(sign);
      }

      int shift = 0;
      while ((fraction & 1024u) == 0) {
        fraction <<= 1;
        ++shift;
      }
      exponent = static_cast<std::uint32_t>(113 - shift);
      fraction &= 1023u;
    } else if (exponent == 31) {
      exponent = 255;
    } else {
      exponent += 112;
    }

    return std::bit_cast<float>(sign | (exponent << 23) | (fraction << 13));
  }

  static constexpr std::uint16_t FloatToHalf(float value) noexcept {
    const std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    const std::uint32_t sign = (bits >> 16) & 0x8000u;
    const std::uint32_t fraction = bits & 0x7fffffu;
    const std::uint32_t exponent = (bits >> 23) & 255u;

    if (exponent == 255) {
      std::uint32_t payload = 0;
      if (fraction != 0) {
        payload = (fraction >> 13) | 0x200u;
      }
      return static_cast<std::uint16_t>(sign | 0x7c00u | payload);
    }

    const int half_exponent = static_cast<int>(exponent) - 112;
    if (half_exponent >= 31) {
      return static_cast<std::uint16_t>(sign | 0x7c00u);
    }
    if (half_exponent < -10) {
      return static_cast<std::uint16_t>(sign);
    }

    std::uint32_t significand = fraction;
    unsigned shift = 13;
    if (half_exponent <= 0) {
      significand |= 0x800000u;
      shift = static_cast<unsigned>(14 - half_exponent);
    }

    const std::uint32_t halfway = std::uint32_t{1} << (shift - 1);
    const std::uint32_t retained_bit = (significand >> shift) & 1u;
    const std::uint32_t rounded =
        (significand + halfway - 1 + retained_bit) >> shift;

    std::uint32_t result = rounded;
    if (half_exponent > 0) {
      result += static_cast<std::uint32_t>(half_exponent) << 10;
    }
    return static_cast<std::uint16_t>(sign | result);
  }
};

inline constexpr bool kHasNativeFloat16 = false;
#endif

#if !defined(BEBOP_CPP_NO_NATIVE_BFLOAT16) &&                      \
    !(defined(__apple_build_version__) && __clang_major__ == 21 && \
        (defined(__x86_64__) || defined(__i386__))) &&             \
    (defined(__STDCPP_BFLOAT16_T__) || defined(__BFLT16_MAX__) ||  \
        (defined(__clang__) &&                                     \
            (defined(__aarch64__) ||                               \
                ((defined(__x86_64__) || defined(__i386__)) &&     \
                    defined(__SSE2__)))))
#if defined(__STDCPP_BFLOAT16_T__)
using BFloat16 = std::bfloat16_t;
#else
using BFloat16 = __bf16;
#endif
inline constexpr bool kHasNativeBFloat16 = true;
#else
struct BFloat16 {
  std::uint16_t bits = 0;

  constexpr BFloat16() = default;

  constexpr explicit BFloat16(float value) : bits(FloatToBFloat(value)) {
  }

  constexpr explicit operator float() const noexcept {
    return BFloatToFloat(bits);
  }

  friend constexpr bool operator==(BFloat16 left, BFloat16 right) noexcept {
    return static_cast<float>(left) == static_cast<float>(right);
  }

 private:
  static constexpr float BFloatToFloat(std::uint16_t bits) noexcept {
    return std::bit_cast<float>(static_cast<std::uint32_t>(bits) << 16);
  }

  static constexpr std::uint16_t FloatToBFloat(float value) noexcept {
    std::uint32_t bits = std::bit_cast<std::uint32_t>(value);
    if ((bits & 0x7fffffffu) > 0x7f800000u) {
      return static_cast<std::uint16_t>((bits >> 16) | 0x40u);
    }

    bits += 0x7fffu + ((bits >> 16) & 1u);
    return static_cast<std::uint16_t>(bits >> 16);
  }
};

inline constexpr bool kHasNativeBFloat16 = false;
#endif

static_assert(sizeof(Int128) == 16 && sizeof(UInt128) == 16);
static_assert(alignof(std::array<UInt128, 1>) >= alignof(UInt128) &&
                  alignof(std::optional<UInt128>) >= alignof(UInt128) &&
                  alignof(std::expected<UInt128, std::uint8_t>) >=
                      alignof(UInt128),
    "The standard library must preserve integer alignment. "
    "With clang-cl and MSVC's STL, compile with /Zp16 /FIbebop.hpp.");
static_assert(sizeof(Float16) == 2 && sizeof(BFloat16) == 2);
static_assert(std::is_trivially_copyable_v<Float16>);
static_assert(std::is_trivially_copyable_v<BFloat16>);

//! Construct an unsigned 128-bit integer from low and high words
constexpr UInt128 MakeUInt128(std::uint64_t low, std::uint64_t high) noexcept {
  return std::bit_cast<UInt128>(std::array<std::uint64_t, 2>{low, high});
}

//! Construct a signed 128-bit integer from two's-complement words
constexpr Int128 MakeInt128(std::uint64_t low, std::uint64_t high) noexcept {
  return std::bit_cast<Int128>(MakeUInt128(low, high));
}

//! Get the binary16 representation without numeric conversion
constexpr std::uint16_t Float16Bits(const Float16& value) noexcept {
  return std::bit_cast<std::uint16_t>(value);
}

//! Construct a binary16 value without numeric conversion
constexpr Float16 Float16FromBits(std::uint16_t bits) noexcept {
  return std::bit_cast<Float16>(bits);
}

//! Get the bfloat16 representation without numeric conversion
constexpr std::uint16_t BFloat16Bits(const BFloat16& value) noexcept {
  return std::bit_cast<std::uint16_t>(value);
}

//! Construct a bfloat16 value without numeric conversion
constexpr BFloat16 BFloat16FromBits(std::uint16_t bits) noexcept {
  return std::bit_cast<BFloat16>(bits);
}

//! UUID bytes in RFC order
struct Uuid {
  std::array<std::uint8_t, 16> bytes{};

  friend auto operator<=>(const Uuid&, const Uuid&) = default;
};

//! Unix time with nanosecond precision and an offset in milliseconds
struct Timestamp {
  std::int64_t seconds = 0;
  std::int32_t nanoseconds = 0;
  std::int32_t offset_milliseconds = 0;

  friend bool operator==(const Timestamp&, const Timestamp&) = default;
};

//! Signed seconds and nanoseconds
struct Duration {
  std::int64_t seconds = 0;
  std::int32_t nanoseconds = 0;

  friend bool operator==(const Duration&, const Duration&) = default;
};

//! Serialization failure codes
//!
//! Limit errors refer to the limits supplied for the operation.
enum class ErrorCode {
  kTruncated,
  kBufferTooSmall,
  kOverflow,
  kInvalidString,
  kInvalidMessage,
  kInvalidUnion,
  kDuplicateMapKey,
  kTrailingData,
  kDepthLimit,
  kElementLimit,
  kScratchTooSmall,
  kInvalidAlignment,
};

//! Failure code and byte offset within the operation's input or output
struct Error {
  ErrorCode code;
  std::size_t offset = 0;

  friend bool operator==(const Error&, const Error&) = default;
};

template <typename T>
using Result = std::expected<T, Error>;

namespace internal {

struct BorrowedBytes {
  constexpr BorrowedBytes() noexcept = default;

  constexpr BorrowedBytes(const std::byte* data, std::size_t size) noexcept
      : bytes(data, size) {
  }

  template <std::ranges::borrowed_range Range>
    requires std::convertible_to<Range, std::span<const std::byte>>
  constexpr BorrowedBytes(Range&& range) noexcept
      : bytes(std::forward<Range>(range)) {
  }

  std::span<const std::byte> bytes;
};

class ArenaCheckpoint;
template <typename Map>
struct MapStorage;

}  // namespace internal

//! Aligned storage for records and collections with trivial destructors.
//! The backing buffer must outlive the arena and the objects in it.
class Arena {
 public:
  explicit Arena(std::span<std::byte> storage) noexcept : storage_(storage) {
  }

  Arena(const Arena&) = delete;
  Arena& operator=(const Arena&) = delete;

  //! Invalidate all allocations and reuse the backing buffer.
  void Reset() noexcept {
    used_ = 0;
  }

  [[nodiscard]] std::size_t used() const noexcept {
    return used_;
  }

  [[nodiscard]] std::size_t capacity() const noexcept {
    return storage_.size();
  }

  //! Default-initialize an array in this arena. Its objects must not throw.
  template <typename T>
    requires(std::is_trivially_destructible_v<T> &&
             std::is_nothrow_default_constructible_v<T>)
  [[nodiscard]] Result<std::span<T>> Allocate(std::size_t count) noexcept {
    if (count == 0) {
      return std::span<T>{};
    }
    if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    auto memory = Allocate(count * sizeof(T), alignof(T));
    if (!memory) {
      return std::unexpected(memory.error());
    }
    return std::span<T>(::new (*memory) T[count], count);
  }

  //! Reserve storage with a power-of-two alignment.
  [[nodiscard]] Result<void*> Allocate(
      std::size_t size, std::size_t alignment) noexcept {
    if (!std::has_single_bit(alignment)) {
      return std::unexpected(Error{ErrorCode::kInvalidAlignment});
    }
    if (size == 0) {
      return nullptr;
    }
    auto tail = storage_.subspan(used_);
    auto remaining = tail.size();
    if (size > remaining) {
      return std::unexpected(Error{ErrorCode::kBufferTooSmall});
    }
    void* address = tail.data();
    if (std::align(alignment, size, address, remaining) == nullptr) {
      return std::unexpected(Error{ErrorCode::kBufferTooSmall});
    }
    used_ = storage_.size() - remaining + size;
    return address;
  }

 private:
  friend class internal::ArenaCheckpoint;

  std::span<std::byte> storage_;
  std::size_t used_ = 0;
};

namespace internal {

class ArenaCheckpoint {
 public:
  explicit ArenaCheckpoint(Arena& arena) noexcept
      : arena_(arena), used_(arena.used_) {
  }

  ArenaCheckpoint(const ArenaCheckpoint&) = delete;
  ArenaCheckpoint& operator=(const ArenaCheckpoint&) = delete;

  ~ArenaCheckpoint() {
    arena_.used_ = used_;
  }

  void Commit() noexcept {
    used_ = arena_.used_;
  }

 private:
  Arena& arena_;
  std::size_t used_;
};

}  // namespace internal

//! Limits for decoding, sizing, and encoding
struct DecodeOptions {
  std::size_t max_depth = 64;
  std::size_t max_elements = 16 * 1024 * 1024;
  std::size_t max_bytes = std::numeric_limits<std::size_t>::max();
  //! Optional workspace for iterative traversal; otherwise 16 KiB is used
  //! The workspace must not overlap the input, output, or record storage.
  std::span<std::byte> traversal_scratch{};
};

namespace internal {

template <typename T>
inline constexpr bool kIsStdSpan = false;

template <typename Element, std::size_t Extent>
inline constexpr bool kIsStdSpan<std::span<Element, Extent>> = true;

}  // namespace internal

//! Contiguous decoded elements borrowed from an arena or the input packet.
template <typename T>
class Array {
 public:
  using element_type = const T;
  using value_type = std::remove_cv_t<T>;
  using size_type = std::size_t;
  using difference_type = std::ptrdiff_t;
  using pointer = const T*;
  using const_pointer = const T*;
  using reference = const T&;
  using const_reference = const T&;
  using iterator = const T*;
  using const_iterator = const T*;
  using reverse_iterator = std::reverse_iterator<iterator>;
  using const_reverse_iterator = std::reverse_iterator<const_iterator>;

  static constexpr std::size_t extent = std::dynamic_extent;

  constexpr Array() noexcept = default;
  constexpr Array(const Array&) noexcept = default;
  constexpr Array(Array&&) noexcept = default;
  constexpr Array& operator=(const Array&) noexcept = default;
  constexpr Array& operator=(Array&&) noexcept = default;

  template <typename Span>
    requires(internal::kIsStdSpan<std::remove_cvref_t<Span>> &&
             std::constructible_from<std::span<const T>, Span>)
  constexpr Array(Span elements) noexcept
      : data_(elements.data()), size_(elements.size()) {
  }

  template <typename It>
    requires(!std::same_as<std::remove_cvref_t<It>, Array> &&
             std::constructible_from<std::span<const T>, It, std::size_t>)
  constexpr Array(It first, std::size_t count) noexcept {
    std::span<const T> view(first, count);
    data_ = view.data();
    size_ = view.size();
  }

  template <typename It, typename End>
    requires(!std::same_as<std::remove_cvref_t<It>, Array> &&
             !std::convertible_to<End, std::size_t> &&
             std::constructible_from<std::span<const T>, It, End>)
  constexpr Array(It first, End last) noexcept {
    std::span<const T> view(first, last);
    data_ = view.data();
    size_ = view.size();
  }

  template <std::size_t N>
  constexpr Array(std::type_identity_t<const T> (&elements)[N]) noexcept
      : data_(elements), size_(N) {
  }

  template <std::size_t N>
    requires(!std::is_const_v<T>)
  constexpr Array(std::type_identity_t<T> (&elements)[N]) noexcept
      : data_(elements), size_(N) {
  }

  template <typename Range>
    requires(!std::same_as<std::remove_cvref_t<Range>, Array> &&
             !internal::kIsStdSpan<std::remove_cvref_t<Range>> &&
             !std::is_array_v<std::remove_cvref_t<Range>> &&
             std::ranges::contiguous_range<Range> &&
             std::ranges::borrowed_range<Range> &&
             std::constructible_from<std::span<const T>, Range&&>)
  constexpr Array(Range&& range) {
    std::span<const T> view(std::forward<Range>(range));
    data_ = view.data();
    size_ = view.size();
  }

  template <typename Range>
    requires(!std::same_as<std::remove_cvref_t<Range>, Array> &&
             !internal::kIsStdSpan<std::remove_cvref_t<Range>> &&
             !std::is_array_v<std::remove_cvref_t<Range>> &&
             std::ranges::contiguous_range<Range> &&
             !std::ranges::borrowed_range<Range>)
  Array(Range&&) = delete;

  constexpr operator std::span<const T>() const noexcept {
    return std::span<const T>(data_, size_);
  }

  [[nodiscard]] constexpr pointer data() const noexcept {
    return data_;
  }

  [[nodiscard]] constexpr size_type size() const noexcept {
    return size_;
  }

  [[nodiscard]] constexpr size_type size_bytes() const noexcept {
    return size_ * sizeof(element_type);
  }

  [[nodiscard]] constexpr bool empty() const noexcept {
    return size_ == 0;
  }

  [[nodiscard]] constexpr iterator begin() const noexcept {
    return data_;
  }

  [[nodiscard]] constexpr iterator end() const noexcept {
    return size_ == 0 ? data_ : data_ + size_;
  }

  [[nodiscard]] constexpr const_iterator cbegin() const noexcept {
    return begin();
  }

  [[nodiscard]] constexpr const_iterator cend() const noexcept {
    return end();
  }

  [[nodiscard]] constexpr reverse_iterator rbegin() const noexcept {
    return reverse_iterator(end());
  }

  [[nodiscard]] constexpr reverse_iterator rend() const noexcept {
    return reverse_iterator(begin());
  }

  [[nodiscard]] constexpr const_reverse_iterator crbegin() const noexcept {
    return rbegin();
  }

  [[nodiscard]] constexpr const_reverse_iterator crend() const noexcept {
    return rend();
  }

  [[nodiscard]] constexpr reference front() const noexcept {
    return data_[0];
  }

  [[nodiscard]] constexpr reference back() const noexcept {
    return data_[size_ - 1];
  }

  [[nodiscard]] constexpr reference operator[](size_type index) const noexcept {
    return data_[index];
  }

  template <std::size_t Count>
  [[nodiscard]] constexpr std::span<const T, Count> first() const noexcept {
    return std::span<const T>(data_, size_).template first<Count>();
  }

  [[nodiscard]] constexpr std::span<const T> first(
      size_type count) const noexcept {
    return std::span<const T>(data_, count);
  }

  template <std::size_t Count>
  [[nodiscard]] constexpr std::span<const T, Count> last() const noexcept {
    return std::span<const T>(data_, size_).template last<Count>();
  }

  [[nodiscard]] constexpr std::span<const T> last(
      size_type count) const noexcept {
    return std::span<const T>(data_ + (size_ - count), count);
  }

  template <std::size_t Offset, std::size_t Count = std::dynamic_extent>
  [[nodiscard]] constexpr auto subspan() const noexcept {
    return std::span<const T>(data_, size_).template subspan<Offset, Count>();
  }

  [[nodiscard]] constexpr std::span<const T> subspan(
      size_type offset, size_type count = std::dynamic_extent) const noexcept {
    return std::span<const T>(data_, size_).subspan(offset, count);
  }

  friend constexpr bool operator==(Array left, Array right) {
    return std::ranges::equal(left, right);
  }

 private:
  const T* data_ = nullptr;
  std::size_t size_ = 0;
};

}  // namespace bebop

namespace std::ranges {

template <typename T>
inline constexpr bool enable_borrowed_range<bebop::Array<T>> = true;

template <typename T>
inline constexpr bool enable_view<bebop::Array<T>> = true;

}  // namespace std::ranges

namespace bebop {

using Bytes = Array<std::uint8_t>;

//! Borrowed payload of an unrecognized union branch
struct UnknownUnion {
  std::uint8_t discriminator = 0;
  std::span<const std::byte> payload{};

  friend constexpr bool operator==(
      const UnknownUnion& left, const UnknownUnion& right) noexcept {
    return left.discriminator == right.discriminator &&
           std::ranges::equal(left.payload, right.payload);
  }
};

//! Hash support for standard types and Bebop scalar types
//!
//! Hash values are not part of the wire format and are not persistent IDs.
template <typename T>
struct Hash : std::hash<T> {};

template <>
struct Hash<Uuid> {
  std::size_t operator()(const Uuid& value) const noexcept {
    std::size_t hash = 0;
    for (std::uint8_t byte : value.bytes) {
      hash = hash * 131 + byte;
    }
    return hash;
  }
};

template <>
struct Hash<UInt128> {
  std::size_t operator()(UInt128 value) const noexcept {
    const auto words = std::bit_cast<std::array<std::uint64_t, 2>>(value);
    const std::size_t low_hash = std::hash<std::uint64_t>{}(words[0]);
    const std::size_t high_hash = std::hash<std::uint64_t>{}(words[1]);
    return low_hash ^ std::rotl(high_hash, 1);
  }
};

template <>
struct Hash<Int128> {
  std::size_t operator()(Int128 value) const noexcept {
    return Hash<UInt128>{}(std::bit_cast<UInt128>(value));
  }
};

enum class MapOrder { kHashed, kSorted };

//! Fixed-size map stored in an arena.
//! Keep the arena and the backing storage of borrowed values alive.
template <typename Key, typename Value, MapOrder Order = MapOrder::kHashed>
class Map {
 public:
  using key_type = Key;
  using mapped_type = Value;
  using value_type = std::pair<Key, Value>;
  using const_iterator = const value_type*;

  //! Copy unique entries into the arena and prepare lookups.
  [[nodiscard]] static Result<Map> Build(
      std::span<const value_type> entries, Arena& arena);

  [[nodiscard]] std::size_t size() const noexcept {
    return size_;
  }

  [[nodiscard]] bool empty() const noexcept {
    return size_ == 0;
  }

  [[nodiscard]] const_iterator begin() const noexcept {
    return entries_;
  }

  [[nodiscard]] const_iterator end() const noexcept {
    if (size_ == 0) {
      return entries_;
    }
    return entries_ + size_;
  }

  [[nodiscard]] const_iterator find(const Key& key) const {
    if constexpr (Order == MapOrder::kSorted) {
      auto entry = std::ranges::lower_bound(
          begin(), end(), key, std::less<>(), &value_type::first);
      if (entry != end() && entry->first == key) {
        return entry;
      }
    } else {
      if (slots_.empty()) {
        return end();
      }
      const auto mask = slots_.size() - 1;
      auto slot = Bucket(key, mask);
      while (const auto row = slots_[slot]) {
        if (entries_[row - 1].first == key) {
          return entries_ + (row - 1);
        }
        slot = (slot + 1) & mask;
      }
    }
    return end();
  }

  friend bool operator==(const Map& left, const Map& right) {
    if (left.size() != right.size()) {
      return false;
    }
    for (const auto& [key, value] : left) {
      auto entry = right.find(key);
      if (entry == right.end() || !(entry->second == value)) {
        return false;
      }
    }
    return true;
  }

 private:
  friend struct internal::MapStorage<Map>;

  static std::size_t Bucket(const Key& key, std::size_t mask) {
    std::uint64_t hash = Hash<Key>{}(key);
    hash = (hash ^ (hash >> 32)) * UINT64_C(0x9e3779b97f4a7c15);
    return static_cast<std::size_t>(hash ^ (hash >> 32)) & mask;
  }

  const value_type* entries_ = nullptr;
  std::size_t size_ = 0;
  std::span<const std::uint32_t> slots_;
};

namespace internal {

template <typename Key, typename Value, MapOrder Order>
struct MapStorage<Map<Key, Value, Order>> {
  using Type = Map<Key, Value, Order>;
  using Entry = typename Type::value_type;

  static Result<MapStorage> Allocate(Arena& arena, std::size_t count) {
    if (count == 0) {
      return MapStorage{};
    }
    if (count > std::numeric_limits<std::uint32_t>::max() ||
        count > std::numeric_limits<std::size_t>::max() / sizeof(Entry)) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    static_assert(std::is_trivially_destructible_v<Entry>);
    static_assert(std::is_nothrow_default_constructible_v<Entry>);
    const auto entry_bytes = count * sizeof(Entry);
    if constexpr (Order == MapOrder::kHashed) {
      constexpr auto kMaxSize = std::numeric_limits<std::size_t>::max();
      constexpr auto kSlotBytes = sizeof(std::uint32_t);
      constexpr auto kSlotAlignment = alignof(std::uint32_t);
      if (count > std::bit_floor(kMaxSize / kSlotBytes) / 2 ||
          entry_bytes > kMaxSize - (kSlotAlignment - 1)) {
        return std::unexpected(Error{ErrorCode::kOverflow});
      }
      const auto capacity = std::bit_ceil(count * 2);
      const auto slot_offset =
          (entry_bytes + kSlotAlignment - 1) & ~(kSlotAlignment - 1);
      if (capacity > (kMaxSize - slot_offset) / kSlotBytes) {
        return std::unexpected(Error{ErrorCode::kOverflow});
      }
      auto block = arena.Allocate(slot_offset + capacity * kSlotBytes,
          std::max(alignof(Entry), kSlotAlignment));
      if (!block) {
        return std::unexpected(block.error());
      }
      auto* entries = ::new (*block) Entry[count];
      void* tail = static_cast<std::byte*>(*block) + slot_offset;
      auto* slots = ::new (tail) std::uint32_t[capacity]{};
      return MapStorage{{entries, count}, {slots, capacity}};
    } else {
      auto entries = arena.Allocate<Entry>(count);
      if (!entries) {
        return std::unexpected(entries.error());
      }
      return MapStorage{*entries, {}};
    }
  }

  void Insert(std::uint32_t row) {
    if constexpr (Order == MapOrder::kHashed) {
      const auto mask = slots.size() - 1;
      auto slot = Type::Bucket(entries[row].first, mask);
      while (slots[slot] != 0) {
        slot = (slot + 1) & mask;
      }
      slots[slot] = row + 1;
    }
  }

  Type Finish() {
    if constexpr (Order == MapOrder::kSorted) {
      const std::less<> less;
      if (!std::ranges::is_sorted(entries, less, &Entry::first)) {
        std::ranges::sort(entries, less, &Entry::first);
      }
    }
    Type map;
    map.entries_ = entries.data();
    map.size_ = entries.size();
    map.slots_ = slots;
    return map;
  }

  std::span<Entry> entries;
  std::span<std::uint32_t> slots;
};

}  // namespace internal

template <typename Key, typename Value, MapOrder Order>
Result<Map<Key, Value, Order>> Map<Key, Value, Order>::Build(
    std::span<const value_type> entries, Arena& arena) {
  auto storage = internal::MapStorage<Map>::Allocate(arena, entries.size());
  if (!storage) {
    return std::unexpected(storage.error());
  }
  for (std::uint32_t row = 0; row < entries.size(); ++row) {
    storage->entries[row] = entries[row];
    storage->Insert(row);
  }
  return storage->Finish();
}

//! Combine call operators for variant visitation
template <typename... Visitors>
struct Overload : Visitors... {
  using Visitors::operator()...;
};

//! Types with a directly readable scalar wire representation
template <typename T>
concept WireScalar = std::is_integral_v<T> || std::is_enum_v<T> ||
                     std::is_same_v<T, float> || std::is_same_v<T, double> ||
                     std::is_same_v<T, Int128> || std::is_same_v<T, UInt128> ||
                     std::is_same_v<T, Float16> || std::is_same_v<T, BFloat16>;

//! Serialization traits specialized by generated records
template <typename T>
struct Codec;

namespace internal {

template <typename T>
struct FixedFieldTraits {
  static constexpr bool kSupported = false;
};

template <WireScalar T>
struct FixedFieldTraits<T> {
  static constexpr bool kSupported = true;
  static constexpr bool kDirectCopy = !std::same_as<T, bool>;
  static constexpr std::size_t kSize = sizeof(T);

  static void Store(std::byte*& output, const T& value) noexcept {
    if constexpr (std::same_as<T, bool>) {
      *output = static_cast<std::byte>(value);
    } else {
      std::memcpy(output, &value, sizeof(T));
    }
    output += sizeof(T);
  }

  static void Load(const std::byte*& input, T& value) noexcept {
    if constexpr (std::same_as<T, bool>) {
      value = *input != std::byte{0};
    } else {
      std::memcpy(&value, input, sizeof(T));
    }
    input += sizeof(T);
  }
};

template <>
struct FixedFieldTraits<Uuid> {
  static constexpr bool kSupported = true;
  static constexpr bool kDirectCopy = true;
  static constexpr std::size_t kSize = 16;

  static void Store(std::byte*& output, const Uuid& value) noexcept {
    std::memcpy(output, value.bytes.data(), 16);
    output += 16;
  }

  static void Load(const std::byte*& input, Uuid& value) noexcept {
    std::memcpy(value.bytes.data(), input, 16);
    input += 16;
  }
};

template <>
struct FixedFieldTraits<Timestamp> {
  static constexpr bool kSupported = true;
  static constexpr bool kDirectCopy = false;
  static constexpr std::size_t kSize = 16;

  static void Store(std::byte*& output, const Timestamp& value) noexcept {
    std::memcpy(output, &value.seconds, 8);
    std::memcpy(output + 8, &value.nanoseconds, 4);
    std::memcpy(output + 12, &value.offset_milliseconds, 4);
    output += 16;
  }

  static void Load(const std::byte*& input, Timestamp& value) noexcept {
    std::memcpy(&value.seconds, input, 8);
    std::memcpy(&value.nanoseconds, input + 8, 4);
    std::memcpy(&value.offset_milliseconds, input + 12, 4);
    input += 16;
  }
};

template <>
struct FixedFieldTraits<Duration> {
  static constexpr bool kSupported = true;
  static constexpr bool kDirectCopy = false;
  static constexpr std::size_t kSize = 12;

  static void Store(std::byte*& output, const Duration& value) noexcept {
    std::memcpy(output, &value.seconds, 8);
    std::memcpy(output + 8, &value.nanoseconds, 4);
    output += 12;
  }

  static void Load(const std::byte*& input, Duration& value) noexcept {
    std::memcpy(&value.seconds, input, 8);
    std::memcpy(&value.nanoseconds, input + 8, 4);
    input += 12;
  }
};

template <typename E, std::size_t N>
  requires(FixedFieldTraits<E>::kSupported)
struct FixedFieldTraits<std::array<E, N>> {
  static constexpr bool kSupported = true;
  static constexpr bool kDirectCopy = FixedFieldTraits<E>::kDirectCopy;
  static constexpr std::size_t kSize = N * FixedFieldTraits<E>::kSize;

  static void Store(
      std::byte*& output, const std::array<E, N>& value) noexcept {
    if constexpr (kSize == 0) {
      return;
    } else if constexpr (kDirectCopy &&
                         sizeof(E) == FixedFieldTraits<E>::kSize) {
      std::memcpy(output, value.data(), kSize);
      output += kSize;
    } else {
      for (const auto& element : value) {
        FixedFieldTraits<E>::Store(output, element);
      }
    }
  }

  static void Load(const std::byte*& input, std::array<E, N>& value) noexcept {
    if constexpr (kSize == 0) {
      return;
    } else if constexpr (kDirectCopy &&
                         sizeof(E) == FixedFieldTraits<E>::kSize) {
      std::memcpy(value.data(), input, kSize);
      input += kSize;
    } else {
      for (auto& element : value) {
        FixedFieldTraits<E>::Load(input, element);
      }
    }
  }
};

template <typename E, std::size_t N>
  requires(N != std::dynamic_extent &&
           FixedFieldTraits<std::remove_const_t<E>>::kSupported)
struct FixedFieldTraits<std::span<E, N>> {
  using Element = std::remove_const_t<E>;
  static constexpr bool kSupported = true;
  static constexpr bool kDirectCopy = FixedFieldTraits<Element>::kDirectCopy;
  static constexpr std::size_t kSize = N * FixedFieldTraits<Element>::kSize;

  static void Store(std::byte*& output, std::span<E, N> value) noexcept {
    if constexpr (kSize == 0) {
      return;
    } else if constexpr (kDirectCopy &&
                         sizeof(Element) == FixedFieldTraits<Element>::kSize) {
      std::memcpy(output, value.data(), kSize);
      output += kSize;
    } else {
      for (const auto& element : value) {
        FixedFieldTraits<Element>::Store(output, element);
      }
    }
  }
};

template <typename T>
concept FixedWireField = FixedFieldTraits<std::remove_cvref_t<T>>::kSupported;

}  // namespace internal

//! Read values from caller-owned bytes
//! The source must remain alive and unchanged while borrowed views are used.
class Reader {
 public:
  explicit Reader(
      std::span<const std::byte> source, std::size_t base_offset = 0) noexcept
      : source_(source), base_offset_(base_offset) {
  }

  std::size_t position() const noexcept {
    return position_;
  }

  std::size_t absolute_position() const noexcept {
    return base_offset_ + position_;
  }

  std::size_t remaining() const noexcept {
    return source_.size() - position_;
  }

  std::span<const std::byte> remaining_bytes() const noexcept {
    return source_.subspan(position_);
  }

  //! Read a scalar without requiring aligned input
  template <WireScalar T>
  [[nodiscard]] Result<T> Read() noexcept {
    auto bytes = ReadBytes(sizeof(T));
    if (!bytes) {
      return std::unexpected(bytes.error());
    }

    if constexpr (std::is_same_v<T, bool>) {
      return std::to_integer<unsigned char>((*bytes)[0]) != 0;
    } else {
      T value;
      std::memcpy(&value, bytes->data(), sizeof(T));
      return value;
    }
  }

  //! Borrow the next count bytes
  [[nodiscard]] Result<std::span<const std::byte>> ReadBytes(
      std::size_t count) noexcept {
    if (count > remaining()) {
      return std::unexpected(Error{ErrorCode::kTruncated, absolute_position()});
    }

    const auto bytes = source_.subspan(position_, count);
    position_ += count;
    return bytes;
  }

  //! Read a bounded region with offsets relative to the original source
  [[nodiscard]] Result<Reader> ReadRegion(std::size_t count) noexcept {
    const std::size_t start = absolute_position();
    auto bytes = ReadBytes(count);
    if (!bytes) {
      return std::unexpected(bytes.error());
    }
    return Reader(*bytes, start);
  }

  //! Borrow a string after checking its length and wire terminator
  //! Failure leaves the reader position unchanged.
  [[nodiscard]] Result<std::string_view> ReadString() noexcept {
    constexpr std::size_t kPrefixSize = sizeof(std::uint32_t);
    const std::size_t available = remaining();
    if (available < kPrefixSize) {
      return std::unexpected(Error{ErrorCode::kTruncated, absolute_position()});
    }

    const auto* prefix = source_.data() + position_;
    std::uint32_t length;
    std::memcpy(&length, prefix, kPrefixSize);
    if (length >= available - kPrefixSize) {
      return std::unexpected(
          Error{ErrorCode::kTruncated, absolute_position() + kPrefixSize});
    }

    const auto* text = prefix + kPrefixSize;
    if (text[length] != std::byte{0}) {
      return std::unexpected(Error{
          ErrorCode::kInvalidString, absolute_position() + kPrefixSize + length});
    }

    position_ += kPrefixSize + static_cast<std::size_t>(length) + 1;
    return std::string_view(reinterpret_cast<const char*>(text), length);
  }

  //! Read a UUID in RFC byte order
  [[nodiscard]] Result<Uuid> ReadUuid() noexcept {
    auto bytes = ReadBytes(16);
    if (!bytes) {
      return std::unexpected(bytes.error());
    }

    Uuid value;
    std::memcpy(value.bytes.data(), bytes->data(), value.bytes.size());
    return value;
  }

  //! Read seconds, nanoseconds, and a timezone offset
  //! Failure leaves the reader position unchanged.
  [[nodiscard]] Result<Timestamp> ReadTimestamp() noexcept {
    Reader cursor = *this;
    auto seconds = cursor.Read<std::int64_t>();
    if (!seconds) {
      return std::unexpected(seconds.error());
    }

    auto nanoseconds = cursor.Read<std::int32_t>();
    if (!nanoseconds) {
      return std::unexpected(nanoseconds.error());
    }

    auto offset = cursor.Read<std::int32_t>();
    if (!offset) {
      return std::unexpected(offset.error());
    }

    *this = cursor;
    return Timestamp{*seconds, *nanoseconds, *offset};
  }

  //! Read signed seconds and nanoseconds
  //! Failure leaves the reader position unchanged.
  [[nodiscard]] Result<Duration> ReadDuration() noexcept {
    Reader cursor = *this;
    auto seconds = cursor.Read<std::int64_t>();
    if (!seconds) {
      return std::unexpected(seconds.error());
    }

    auto nanoseconds = cursor.Read<std::int32_t>();
    if (!nanoseconds) {
      return std::unexpected(nanoseconds.error());
    }

    *this = cursor;
    return Duration{*seconds, *nanoseconds};
  }

 private:
  template <typename>
  friend struct Codec;

  template <internal::FixedWireField Field>
  Result<void> ReadFixedField(Field& value) noexcept {
    if constexpr (WireScalar<Field>) {
      auto field = Read<Field>();
      if (!field) {
        return std::unexpected(field.error());
      }
      value = *field;
      return {};
    } else if constexpr (std::same_as<Field, Uuid>) {
      auto field = ReadUuid();
      if (!field) {
        return std::unexpected(field.error());
      }
      value = *field;
      return {};
    } else if constexpr (std::same_as<Field, Timestamp>) {
      auto field = ReadTimestamp();
      if (!field) {
        return std::unexpected(field.error());
      }
      value = *field;
      return {};
    } else if constexpr (std::same_as<Field, Duration>) {
      auto field = ReadDuration();
      if (!field) {
        return std::unexpected(field.error());
      }
      value = *field;
      return {};
    } else {
      for (auto& element : value) {
        auto result = ReadFixedField(element);
        if (!result) {
          return result;
        }
      }
      return {};
    }
  }

  template <internal::FixedWireField... T>
  Result<void> ReadScalars(T&... values) noexcept {
    constexpr std::size_t size = (internal::FixedFieldTraits<T>::kSize + ...);
    if (size > remaining()) {
      Result<void> result;
      auto read = [&](auto& value) {
        result = ReadFixedField(value);
        return result.has_value();
      };
      if (!(read(values) && ...)) {
        return result;
      }
      return {};
    }

    const auto* input = source_.data() + position_;
    (internal::FixedFieldTraits<T>::Load(input, values), ...);
    position_ += size;
    return {};
  }

  template <std::size_t Width, typename T, typename Fields>
  bool TryReadScalarRecords(
      T* records, std::size_t count, Fields fields) noexcept {
    static_assert(Width != 0);
    if (count == 0) {
      return true;
    }
    if (count > remaining() / Width) {
      return false;
    }
    const auto* input = source_.data() + position_;
    for (std::size_t index = 0; index < count; ++index) {
      auto* record = std::construct_at(records + index);
      std::apply(
          [&](auto&... members) {
            static_assert(
                (internal::FixedFieldTraits<
                     std::remove_cvref_t<decltype(members)>>::kSize +
                    ...) == Width);
            (internal::FixedFieldTraits<
                 std::remove_cvref_t<decltype(members)>>::Load(input, members),
                ...);
          },
          fields(*record));
    }
    position_ += count * Width;
    return true;
  }

  std::span<const std::byte> source_;
  std::size_t base_offset_;
  std::size_t position_ = 0;
};

//! Write values into caller-owned storage without allocating
//! The destination must remain alive while the writer is used.
class Writer {
 public:
  explicit Writer(std::span<std::byte> destination) noexcept
      : destination_(destination) {
  }

  std::size_t position() const noexcept {
    return position_;
  }

  std::size_t remaining() const noexcept {
    return destination_.size() - position_;
  }

  std::span<const std::byte> written() const noexcept {
    return destination_.first(position_);
  }

  //! Write a scalar in little-endian byte order
  template <WireScalar T>
  [[nodiscard]] Result<void> Write(const T& value) noexcept {
    if (sizeof(T) > remaining()) {
      return NoSpace();
    }

    StoreScalar(destination_.data() + position_, value);
    position_ += sizeof(T);
    return {};
  }

  //! Copy bytes that do not overlap the destination
  [[nodiscard]] Result<void> WriteBytes(
      std::span<const std::byte> bytes) noexcept {
    if (bytes.size() > remaining()) {
      return NoSpace();
    }

    if (!bytes.empty()) {
      std::memcpy(destination_.data() + position_, bytes.data(), bytes.size());
    }
    position_ += bytes.size();
    return {};
  }

  //! Append count copies of a byte
  [[nodiscard]] Result<void> Fill(std::size_t count, std::byte byte) noexcept {
    if (count > remaining()) {
      return NoSpace();
    }
    std::ranges::fill(destination_.subspan(position_, count), byte);
    position_ += count;
    return {};
  }

  //! Write a length-prefixed string and its terminator
  //! Invalid input or insufficient space leaves the writer position unchanged.
  [[nodiscard]] Result<void> WriteString(std::string_view text) noexcept {
    if (text.size() > std::numeric_limits<std::uint32_t>::max()) {
      return std::unexpected(Error{ErrorCode::kOverflow, position_});
    }
    if (remaining() < 5 || text.size() > remaining() - 5) {
      return NoSpace();
    }

    auto* output = destination_.data() + position_;
    const auto length = static_cast<std::uint32_t>(text.size());
    std::memcpy(output, &length, sizeof(length));
    CopyString(output + sizeof(length), text);
    output[sizeof(length) + length] = std::byte{0};
    position_ += sizeof(length) + text.size() + 1;
    return {};
  }

  //! Write a UUID in RFC byte order
  [[nodiscard]] Result<void> WriteUuid(const Uuid& value) noexcept {
    return WriteBytes(std::as_bytes(std::span(value.bytes)));
  }

  //! Write seconds, nanoseconds, and a timezone offset
  [[nodiscard]] Result<void> WriteTimestamp(Timestamp value) noexcept {
    if (remaining() < 16) {
      return NoSpace();
    }

    auto seconds_result = Write(value.seconds);
    if (!seconds_result) {
      return seconds_result;
    }

    auto nanoseconds_result = Write(value.nanoseconds);
    if (!nanoseconds_result) {
      return nanoseconds_result;
    }

    return Write(value.offset_milliseconds);
  }

  //! Write signed seconds and nanoseconds
  [[nodiscard]] Result<void> WriteDuration(Duration value) noexcept {
    if (remaining() < 12) {
      return NoSpace();
    }

    auto seconds_result = Write(value.seconds);
    if (!seconds_result) {
      return seconds_result;
    }

    return Write(value.nanoseconds);
  }

  //! Replace a scalar within the bytes already written
  template <WireScalar T>
  [[nodiscard]] Result<void> Patch(
      std::size_t offset, const T& value) noexcept {
    if (offset > position_ || sizeof(T) > position_ - offset) {
      return std::unexpected(Error{ErrorCode::kTruncated, offset});
    }

    StoreScalar(destination_.data() + offset, value);
    return {};
  }

 private:
  template <typename>
  friend struct Codec;

  static void CopyString(std::byte* output, std::string_view text) noexcept {
    const auto length = text.size();
    const auto* input = text.data();
    if (length > 32) {
      std::memcpy(output, input, length);
    } else if (length >= 16) {
      std::memcpy(output, input, 16);
      std::memcpy(output + length - 16, input + length - 16, 16);
    } else if (length >= 8) {
      std::memcpy(output, input, 8);
      std::memcpy(output + length - 8, input + length - 8, 8);
    } else if (length >= 4) {
      std::memcpy(output, input, 4);
      std::memcpy(output + length - 4, input + length - 4, 4);
    } else if (length != 0) {
      output[0] = static_cast<std::byte>(input[0]);
      output[length / 2] = static_cast<std::byte>(input[length / 2]);
      output[length - 1] = static_cast<std::byte>(input[length - 1]);
    }
  }

  template <WireScalar T>
  static void StoreScalar(std::byte* destination, const T& value) noexcept {
    if constexpr (std::same_as<T, bool>) {
      *destination = static_cast<std::byte>(value);
    } else {
      std::memcpy(destination, &value, sizeof(T));
    }
  }

  template <internal::FixedWireField Field>
  Result<void> WriteFixedField(const Field& value) noexcept {
    if constexpr (WireScalar<Field>) {
      return Write(value);
    } else if constexpr (std::same_as<Field, Uuid>) {
      return WriteUuid(value);
    } else if constexpr (std::same_as<Field, Timestamp>) {
      return WriteTimestamp(value);
    } else if constexpr (std::same_as<Field, Duration>) {
      return WriteDuration(value);
    } else {
      for (const auto& element : value) {
        auto result = WriteFixedField(element);
        if (!result) {
          return result;
        }
      }
      return {};
    }
  }

  template <internal::FixedWireField... T>
  Result<void> WriteScalars(const T&... values) noexcept {
    constexpr std::size_t size =
        (internal::FixedFieldTraits<std::remove_cvref_t<T>>::kSize + ...);
    if (size > remaining()) {
      Result<void> result;
      auto write = [&](const auto& value) {
        result = WriteFixedField(value);
        return result.has_value();
      };
      if (!(write(values) && ...)) {
        return result;
      }
      return {};
    }

    auto* output = destination_.data() + position_;
    StoreScalars(output, values...);
    position_ += size;
    return {};
  }

  template <internal::FixedWireField... T>
  static void StoreScalars(std::byte*& output, const T&... values) noexcept {
    (internal::FixedFieldTraits<std::remove_cvref_t<T>>::Store(output, values),
        ...);
  }

  template <std::size_t Width, typename T, typename Fields>
  bool TryWriteScalarRecords(std::span<const T> records, Fields fields)
      noexcept {
    static_assert(Width != 0);
    if (records.empty()) {
      return true;
    }
    if (records.size() > remaining() / Width) {
      return false;
    }
    auto* output = destination_.data() + position_;
    for (const auto& record : records) {
      std::apply(
          [&](const auto&... values) {
            static_assert(
                (internal::FixedFieldTraits<
                     std::remove_cvref_t<decltype(values)>>::kSize +
                    ...) == Width);
            StoreScalars(output, values...);
          },
          fields(record));
    }
    position_ += records.size() * Width;
    return true;
  }

  std::unexpected<Error> NoSpace() const noexcept {
    return std::unexpected(Error{ErrorCode::kBufferTooSmall, position_});
  }

  std::span<std::byte> destination_;
  std::size_t position_ = 0;
};

}  // namespace bebop

namespace bebop::internal {

enum class DirectoryKind : std::uint8_t {
  kEmpty = 0,
  kTiny1 = 1,
  kTiny2 = 2,
  kTiny3 = 3,
  kMask8 = 4,
  kMask16 = 5,
  kMask32 = 6,
  kBlocks = 7,
};

inline constexpr std::size_t kMessagePrefixSize = 4;
inline constexpr std::size_t kMaxMessageFields = 255;
inline constexpr std::size_t kBlockEntrySize = 5;

inline std::uint32_t LoadOffset(
    const std::byte* data, std::uint8_t width) noexcept {
  std::uint32_t value = 0;
  std::memcpy(&value, data, width);
  return value;
}

[[nodiscard]] inline Result<void> WriteOffset(
    Writer& writer, std::uint32_t value, std::uint8_t width) noexcept {
  if (width == 1) {
    return writer.Write(static_cast<std::uint8_t>(value));
  }
  if (width == 2) {
    return writer.Write(static_cast<std::uint16_t>(value));
  }
  return writer.Write(value);
}

struct MessageDirectory {
  std::span<const std::byte> bytes;
  std::uint8_t field_count = 0;
};

[[nodiscard]] inline Result<MessageDirectory> ReadMessageDirectory(
    std::span<const std::byte> encoded, DirectoryKind kind) noexcept {
  const std::size_t body_size = encoded.size() - kMessagePrefixSize;
  std::size_t directory_size = 0;
  std::size_t field_count = 0;

  switch (kind) {
    case DirectoryKind::kEmpty:
      break;
    case DirectoryKind::kTiny1:
    case DirectoryKind::kTiny2:
    case DirectoryKind::kTiny3:
      directory_size = static_cast<std::size_t>(kind);
      field_count = directory_size;
      break;
    case DirectoryKind::kMask8:
      directory_size = 1;
      break;
    case DirectoryKind::kMask16:
      directory_size = 2;
      break;
    case DirectoryKind::kMask32:
      directory_size = 4;
      break;
    case DirectoryKind::kBlocks: {
      if (body_size < 2) {
        return std::unexpected(Error{ErrorCode::kInvalidMessage, 4});
      }
      const auto block_mask =
          std::to_integer<std::uint8_t>(encoded[encoded.size() - 2]);
      directory_size = 1 + kBlockEntrySize * static_cast<std::size_t>(
                                                 std::popcount(block_mask));
      break;
    }
  }

  if (directory_size + 1 > body_size) {
    return std::unexpected(Error{ErrorCode::kInvalidMessage, 4});
  }

  const std::size_t directory_offset = encoded.size() - directory_size - 1;
  const auto bytes = encoded.subspan(directory_offset, directory_size);

  switch (kind) {
    case DirectoryKind::kEmpty:
      break;
    case DirectoryKind::kTiny1:
    case DirectoryKind::kTiny2:
    case DirectoryKind::kTiny3: {
      std::uint8_t previous = 0;
      for (std::size_t index = 0; index < field_count; ++index) {
        const auto tag = std::to_integer<std::uint8_t>(bytes[index]);
        if (tag <= previous) {
          return std::unexpected(
              Error{ErrorCode::kInvalidMessage, directory_offset + index});
        }
        previous = tag;
      }
      break;
    }
    case DirectoryKind::kMask8:
    case DirectoryKind::kMask16:
    case DirectoryKind::kMask32: {
      const auto width = static_cast<std::uint8_t>(directory_size);
      const std::uint32_t mask = LoadOffset(bytes.data(), width);
      field_count = static_cast<std::size_t>(std::popcount(mask));
      break;
    }
    case DirectoryKind::kBlocks: {
      const auto block_mask = std::to_integer<std::uint8_t>(bytes.back());
      if (block_mask == 0) {
        return std::unexpected(
            Error{ErrorCode::kInvalidMessage, directory_offset});
      }

      std::size_t entry_offset = 0;
      for (unsigned block = 0; block < 8; ++block) {
        if ((block_mask & (1u << block)) == 0) {
          continue;
        }

        const auto rank = std::to_integer<std::uint8_t>(bytes[entry_offset]);
        const std::uint32_t mask =
            LoadOffset(bytes.data() + entry_offset + 1, 4);
        const bool invalid_last_block = block == 7 && (mask & 0x80000000u) != 0;
        if (rank != field_count || mask == 0 || invalid_last_block) {
          return std::unexpected(Error{
              ErrorCode::kInvalidMessage, directory_offset + entry_offset});
        }

        field_count += static_cast<std::size_t>(std::popcount(mask));
        entry_offset += kBlockEntrySize;
      }
      break;
    }
  }

  if (kind != DirectoryKind::kEmpty && field_count == 0) {
    return std::unexpected(Error{ErrorCode::kInvalidMessage, directory_offset});
  }

  return MessageDirectory{bytes, static_cast<std::uint8_t>(field_count)};
}

struct MessageLayout {
  std::array<std::uint32_t, 8> masks{};
  std::uint32_t body_size = 0;
  DirectoryKind kind = DirectoryKind::kEmpty;
  std::uint8_t block_mask = 0;
  std::uint8_t width = 1;
  std::uint8_t directory_size = 0;
};

[[nodiscard]] inline Result<MessageLayout> PlanMessage(
    std::size_t payload_size, std::span<const std::uint8_t> tags) noexcept {
  if (payload_size > std::numeric_limits<std::uint32_t>::max() ||
      tags.size() > kMaxMessageFields) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }

  MessageLayout layout;
  if (payload_size > 65535) {
    layout.width = 4;
  } else if (payload_size > 255) {
    layout.width = 2;
  }

  std::uint8_t previous = 0;
  for (std::uint8_t tag : tags) {
    if (tag <= previous) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage});
    }
    previous = tag;

    const unsigned block = (static_cast<unsigned>(tag) - 1) / 32;
    const unsigned bit = (static_cast<unsigned>(tag) - 1) % 32;
    layout.masks[block] |= std::uint32_t{1} << bit;
    layout.block_mask |= static_cast<std::uint8_t>(1u << block);
  }

  if (tags.empty()) {
    if (payload_size != 0) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage});
    }
  } else {
    layout.kind = DirectoryKind::kBlocks;
    const auto block_count =
        static_cast<std::size_t>(std::popcount(layout.block_mask));
    layout.directory_size =
        static_cast<std::uint8_t>(1 + kBlockEntrySize * block_count);

    if (tags.back() <= 8) {
      layout.kind = DirectoryKind::kMask8;
      layout.directory_size = 1;
    } else if (tags.back() <= 16) {
      layout.kind = DirectoryKind::kMask16;
      layout.directory_size = 2;
    } else if (tags.back() <= 32) {
      layout.kind = DirectoryKind::kMask32;
      layout.directory_size = 4;
    }

    if (tags.size() <= 3 && tags.size() < layout.directory_size) {
      layout.kind = static_cast<DirectoryKind>(tags.size());
      layout.directory_size = static_cast<std::uint8_t>(tags.size());
    }
  }

  std::size_t boundary_size = 0;
  if (!tags.empty()) {
    boundary_size = (tags.size() - 1) * layout.width;
  }

  const std::size_t suffix_size = boundary_size + layout.directory_size + 1;
  if (suffix_size > std::numeric_limits<std::uint32_t>::max() - payload_size) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }

  layout.body_size = static_cast<std::uint32_t>(payload_size + suffix_size);
  return layout;
}

[[nodiscard]] inline Result<void> WriteMessageDirectory(Writer& writer,
    const MessageLayout& layout,
    std::span<const std::uint8_t> tags) noexcept {
  switch (layout.kind) {
    case DirectoryKind::kEmpty:
      return {};
    case DirectoryKind::kTiny1:
    case DirectoryKind::kTiny2:
    case DirectoryKind::kTiny3:
      return writer.WriteBytes(std::as_bytes(tags));
    case DirectoryKind::kMask8:
    case DirectoryKind::kMask16:
    case DirectoryKind::kMask32:
      return WriteOffset(writer, layout.masks[0], layout.directory_size);
    case DirectoryKind::kBlocks: {
      unsigned rank = 0;
      for (std::uint32_t mask : layout.masks) {
        if (mask == 0) {
          continue;
        }

        auto rank_result = writer.Write(static_cast<std::uint8_t>(rank));
        if (!rank_result) {
          return rank_result;
        }

        auto mask_result = writer.Write(mask);
        if (!mask_result) {
          return mask_result;
        }
        rank += static_cast<unsigned>(std::popcount(mask));
      }
      return writer.Write(layout.block_mask);
    }
  }

  return std::unexpected(Error{ErrorCode::kInvalidMessage, writer.position()});
}

}  // namespace bebop::internal

namespace bebop {

//! Locate fields in a validated message index without allocating
//! The encoded buffer must remain alive and unchanged.
class MessageIndex {
 public:
  //! Validate the index of one complete encoded message
  [[nodiscard]] static Result<MessageIndex> Parse(
      std::span<const std::byte> encoded) noexcept {
    if (encoded.size() < internal::kMessagePrefixSize + 1) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage});
    }

    const std::uint32_t body_size = internal::LoadOffset(encoded.data(), 4);
    if (body_size != encoded.size() - internal::kMessagePrefixSize ||
        body_size == 0) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage});
    }

    const auto control = std::to_integer<std::uint8_t>(encoded.back());
    const auto width_code = control & 3u;
    if ((control & 0xe0u) != 0 || width_code == 3) {
      return std::unexpected(
          Error{ErrorCode::kInvalidMessage, encoded.size() - 1});
    }

    const auto width = static_cast<std::uint8_t>(1u << width_code);
    const auto kind = static_cast<internal::DirectoryKind>((control >> 2) & 7u);
    auto directory = internal::ReadMessageDirectory(encoded, kind);
    if (!directory) {
      return std::unexpected(directory.error());
    }

    std::size_t boundary_size = 0;
    if (directory->field_count != 0) {
      boundary_size =
          (static_cast<std::size_t>(directory->field_count) - 1) * width;
    }

    const std::size_t suffix_size = boundary_size + directory->bytes.size() + 1;
    if (suffix_size > body_size) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage, 4});
    }

    const std::size_t payload_size = body_size - suffix_size;
    if (directory->field_count == 0 && payload_size != 0) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage, 4});
    }

    std::uint32_t previous = 0;
    for (std::size_t index = 0; index + 1 < directory->field_count; ++index) {
      const std::size_t offset = 4 + payload_size + index * width;
      const std::uint32_t boundary =
          internal::LoadOffset(encoded.data() + offset, width);
      if (boundary < previous || boundary > payload_size) {
        return std::unexpected(Error{ErrorCode::kInvalidMessage, offset});
      }
      previous = boundary;
    }

    MessageIndex result;
    result.encoded_ = encoded;
    result.payload_size_ = static_cast<std::uint32_t>(payload_size);
    result.directory_size_ = static_cast<std::uint8_t>(directory->bytes.size());
    result.field_count_ = directory->field_count;
    result.width_ = width;
    result.kind_ = kind;
    return result;
  }

  std::size_t field_count() const noexcept {
    return field_count_;
  }

  std::size_t payload_size() const noexcept {
    return payload_size_;
  }

  std::span<const std::byte> encoded() const noexcept {
    return encoded_;
  }

  //! Borrow a field by tag, returning no value when it is absent
  std::optional<std::span<const std::byte>> Field(
      std::uint8_t tag) const noexcept {
    auto rank = FindRank(tag);
    if (!rank) {
      return std::nullopt;
    }
    return FieldAt(*rank);
  }

  //! Borrow a field by its rank in ascending tag order
  std::optional<std::span<const std::byte>> FieldAt(
      std::size_t rank) const noexcept {
    if (rank >= field_count_) {
      return std::nullopt;
    }

    const auto* boundaries = encoded_.data() + 4 + payload_size_;
    std::size_t start = 0;
    if (rank != 0) {
      start = internal::LoadOffset(boundaries + (rank - 1) * width_, width_);
    }

    std::size_t end = payload_size_;
    if (rank + 1 != field_count_) {
      end = internal::LoadOffset(boundaries + rank * width_, width_);
    }
    return encoded_.subspan(4 + start, end - start);
  }

 private:
  std::optional<std::size_t> FindRank(std::uint8_t tag) const noexcept {
    if (tag == 0 || field_count_ == 0) {
      return std::nullopt;
    }

    const auto* directory =
        encoded_.data() + encoded_.size() - 1 - directory_size_;

    switch (kind_) {
      case internal::DirectoryKind::kEmpty:
        return std::nullopt;
      case internal::DirectoryKind::kTiny1:
      case internal::DirectoryKind::kTiny2:
      case internal::DirectoryKind::kTiny3:
        for (std::size_t rank = 0; rank < field_count_; ++rank) {
          if (std::to_integer<std::uint8_t>(directory[rank]) == tag) {
            return rank;
          }
        }
        return std::nullopt;
      case internal::DirectoryKind::kMask8:
      case internal::DirectoryKind::kMask16:
      case internal::DirectoryKind::kMask32: {
        if (tag > 8u * directory_size_) {
          return std::nullopt;
        }

        const std::uint32_t mask =
            internal::LoadOffset(directory, directory_size_);
        const std::uint32_t bit = std::uint32_t{1} << (tag - 1);
        if ((mask & bit) == 0) {
          return std::nullopt;
        }
        return static_cast<std::size_t>(std::popcount(mask & (bit - 1)));
      }
      case internal::DirectoryKind::kBlocks: {
        const unsigned block = (static_cast<unsigned>(tag) - 1) / 32;
        const unsigned block_bit = 1u << block;
        const auto block_mask =
            std::to_integer<std::uint8_t>(directory[directory_size_ - 1]);
        if ((block_mask & block_bit) == 0) {
          return std::nullopt;
        }

        const auto preceding_blocks = static_cast<std::size_t>(
            std::popcount(block_mask & (block_bit - 1)));
        const auto* entry =
            directory + internal::kBlockEntrySize * preceding_blocks;
        const std::uint32_t mask = internal::LoadOffset(entry + 1, 4);
        const std::uint32_t bit = std::uint32_t{1}
                                  << ((static_cast<unsigned>(tag) - 1) % 32);
        if ((mask & bit) == 0) {
          return std::nullopt;
        }

        const auto preceding_fields = std::to_integer<std::uint8_t>(entry[0]);
        return preceding_fields +
               static_cast<std::size_t>(std::popcount(mask & (bit - 1)));
      }
    }

    return std::nullopt;
  }

  std::span<const std::byte> encoded_;
  std::uint32_t payload_size_ = 0;
  std::uint8_t directory_size_ = 0;
  std::uint8_t field_count_ = 0;
  std::uint8_t width_ = 1;
  internal::DirectoryKind kind_ = internal::DirectoryKind::kEmpty;
};

//! Get the encoded size of a message from its payload size and sorted tags
[[nodiscard]] inline Result<std::size_t> MessageSize(std::size_t payload_size,
    std::span<const std::uint8_t> sorted_tags) noexcept {
  auto layout = internal::PlanMessage(payload_size, sorted_tags);
  if (!layout) {
    return std::unexpected(layout.error());
  }

  const std::size_t body_size = layout->body_size;
  if (internal::kMessagePrefixSize >
      std::numeric_limits<std::size_t>::max() - body_size) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }
  return internal::kMessagePrefixSize + body_size;
}

//! Append an index and patch the message length reserved at start
//! Offsets are relative to the payload; the first field starts at zero.
[[nodiscard]] inline Result<void> FinishMessage(Writer& writer,
    std::size_t start,
    std::span<const std::uint8_t> sorted_tags,
    std::span<const std::uint32_t> offsets) noexcept {
  if (start > writer.position() ||
      writer.position() - start < internal::kMessagePrefixSize ||
      offsets.size() != sorted_tags.size()) {
    return std::unexpected(Error{ErrorCode::kInvalidMessage, start});
  }

  const std::size_t payload_size =
      writer.position() - start - internal::kMessagePrefixSize;
  auto layout = internal::PlanMessage(payload_size, sorted_tags);
  if (!layout) {
    Error error = layout.error();
    error.offset += start;
    return std::unexpected(error);
  }

  std::uint32_t previous = 0;
  for (std::size_t index = 0; index < offsets.size(); ++index) {
    const std::uint32_t offset = offsets[index];
    const bool invalid_start = index == 0 && offset != 0;
    if (invalid_start || offset < previous || offset > payload_size) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage, start});
    }
    previous = offset;
  }

  const std::size_t suffix_size = layout->body_size - payload_size;
  if (suffix_size > writer.remaining()) {
    return std::unexpected(
        Error{ErrorCode::kBufferTooSmall, writer.position()});
  }

  for (std::size_t index = 1; index < offsets.size(); ++index) {
    auto boundary_result =
        internal::WriteOffset(writer, offsets[index], layout->width);
    if (!boundary_result) {
      return boundary_result;
    }
  }

  auto directory_result =
      internal::WriteMessageDirectory(writer, *layout, sorted_tags);
  if (!directory_result) {
    return directory_result;
  }

  std::uint8_t width_code = 0;
  if (layout->width == 2) {
    width_code = 1;
  } else if (layout->width == 4) {
    width_code = 2;
  }

  const auto kind_code = static_cast<std::uint8_t>(layout->kind);
  const auto control = static_cast<std::uint8_t>((kind_code << 2) | width_code);
  auto control_result = writer.Write(control);
  if (!control_result) {
    return control_result;
  }

  return writer.Patch(start, layout->body_size);
}

}  // namespace bebop

namespace bebop::internal {

class Traversal {
 public:
  class Scope {
   public:
    explicit Scope(Traversal* owner) noexcept : owner_(owner) {
    }

    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

    Scope(Scope&& other) noexcept
        : owner_(std::exchange(other.owner_, nullptr)) {
    }

    ~Scope() {
      if (owner_ != nullptr) {
        --owner_->depth_;
      }
    }

   private:
    Traversal* owner_;
  };

  explicit Traversal(DecodeOptions options = {}, Arena* arena = nullptr) noexcept
      : options_(options), arena_(arena) {
  }

  Arena* arena() const noexcept {
    return arena_;
  }

  std::span<std::byte> traversal_scratch() const noexcept {
    if (active_scratch_) {
      return *active_scratch_;
    }
    return options_.traversal_scratch;
  }

  bool has_traversal_scratch() const noexcept {
    return active_scratch_.has_value() || !options_.traversal_scratch.empty();
  }

  std::optional<std::span<std::byte>> active_traversal_scratch()
      const noexcept {
    return active_scratch_;
  }

  void SetTraversalScratch(
      std::optional<std::span<std::byte>> scratch) noexcept {
    active_scratch_ = scratch;
  }

  [[nodiscard]] Result<Scope> Enter() noexcept {
    if (depth_ >= options_.max_depth) {
      return std::unexpected(Error{ErrorCode::kDepthLimit});
    }

    ++depth_;
    return Scope(this);
  }

  [[nodiscard]] Result<void> CheckDepth(
      std::size_t extra_depth) const noexcept {
    if (extra_depth > options_.max_depth - depth_) {
      return std::unexpected(Error{ErrorCode::kDepthLimit});
    }
    return {};
  }

  [[nodiscard]] Result<void> Consume(std::size_t count) noexcept {
    if (count > options_.max_elements - elements_) {
      return std::unexpected(Error{ErrorCode::kElementLimit});
    }

    elements_ += count;
    return {};
  }

  [[nodiscard]] Result<void> ConsumeScaled(
      std::size_t count, std::size_t per_element) noexcept {
    if (count == 0 || per_element == 0) {
      return {};
    }
    const std::size_t remaining = options_.max_elements - elements_;
    if (count > remaining / per_element) {
      return std::unexpected(Error{ErrorCode::kElementLimit});
    }
    elements_ += count * per_element;
    return {};
  }

 private:
  DecodeOptions options_;
  Arena* arena_;
  std::optional<std::span<std::byte>> active_scratch_;
  std::size_t depth_ = 0;
  std::size_t elements_ = 0;
};

template <typename Context>
class TraversalStack {
 public:
  TraversalStack(std::span<std::byte> storage, Traversal& traversal) noexcept
      : storage_(storage),
        traversal_(traversal),
        previous_scratch_(traversal.active_traversal_scratch()) {
    traversal_.SetTraversalScratch(storage_);
  }

  TraversalStack(const TraversalStack&) = delete;
  TraversalStack& operator=(const TraversalStack&) = delete;

  ~TraversalStack() {
    Clear();
    traversal_.SetTraversalScratch(previous_scratch_);
  }

  template <typename Frame, typename... Args>
  [[nodiscard]] Result<void> Push(Args&&... args) {
    auto scope = traversal_.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    if (used_ == storage_.size()) {
      return std::unexpected(Error{ErrorCode::kScratchTooSmall});
    }

    void* address = storage_.data() + used_;
    std::size_t available = storage_.size() - used_;
    void* header_address =
        std::align(alignof(Header), sizeof(Header), address, available);
    if (header_address == nullptr) {
      return std::unexpected(Error{ErrorCode::kScratchTooSmall});
    }

    address = static_cast<std::byte*>(header_address) + sizeof(Header);
    available -= sizeof(Header);
    void* frame_address =
        std::align(alignof(Frame), sizeof(Frame), address, available);
    if (frame_address == nullptr) {
      return std::unexpected(Error{ErrorCode::kScratchTooSmall});
    }

    Frame* frame = std::construct_at(
        static_cast<Frame*>(frame_address), std::forward<Args>(args)...);
    Header* header = std::construct_at(static_cast<Header*>(header_address),
        top_,
        used_,
        frame,
        Resume<Frame>,
        Destroy<Frame>,
        std::move(*scope));
    top_ = header;
    used_ = static_cast<std::size_t>(
                static_cast<std::byte*>(frame_address) - storage_.data()) +
            sizeof(Frame);
    traversal_.SetTraversalScratch(storage_.subspan(used_));
    return {};
  }

  [[nodiscard]] Result<void> Run(Context& context) {
    while (top_ != nullptr) {
      auto result = top_->resume(top_->frame, context, *this);
      if (!result) {
        Clear();
        return result;
      }
    }
    return {};
  }

  void Pop() noexcept {
    Header* header = top_;
    top_ = header->previous;
    used_ = header->previous_used;
    header->destroy(header->frame);
    std::destroy_at(header);
    traversal_.SetTraversalScratch(storage_.subspan(used_));
  }

  bool empty() const noexcept {
    return top_ == nullptr;
  }

  bool IsCurrent(const void* frame) const noexcept {
    return top_ != nullptr && top_->frame == frame;
  }

 private:
  struct Header {
    Header* previous;
    std::size_t previous_used;
    void* frame;
    Result<void> (*resume)(void*, Context&, TraversalStack&);
    void (*destroy)(void*) noexcept;
    Traversal::Scope scope;
  };

  template <typename Frame>
  static Result<void> Resume(
      void* frame, Context& context, TraversalStack& stack) {
    return static_cast<Frame*>(frame)->Step(context, stack);
  }

  template <typename Frame>
  static void Destroy(void* frame) noexcept {
    std::destroy_at(static_cast<Frame*>(frame));
  }

  void Clear() noexcept {
    while (top_ != nullptr) {
      Pop();
    }
  }

  std::span<std::byte> storage_;
  Traversal& traversal_;
  std::optional<std::span<std::byte>> previous_scratch_;
  Header* top_ = nullptr;
  std::size_t used_ = 0;
};

enum class SequenceKind {
  kFixed,
  kDynamic,
};

[[nodiscard]] inline Result<std::size_t> AddSize(
    std::size_t size, std::size_t amount) noexcept {
  if (amount > std::numeric_limits<std::size_t>::max() - size) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }
  return size + amount;
}

constexpr std::size_t AddSaturating(std::size_t a, std::size_t b) noexcept {
  constexpr auto kMax = std::numeric_limits<std::size_t>::max();
  return b > kMax - a ? kMax : a + b;
}

constexpr std::size_t MultiplySaturating(
    std::size_t a, std::size_t b) noexcept {
  constexpr auto kMax = std::numeric_limits<std::size_t>::max();
  if (a == 0 || b == 0) {
    return 0;
  }
  return a > kMax / b ? kMax : a * b;
}

constexpr std::size_t FixedArrayElements(
    std::size_t count, std::size_t per_element) noexcept {
  return AddSaturating(count, MultiplySaturating(count, per_element));
}

template <std::size_t Depth, std::size_t Elements>
[[nodiscard]] inline Result<void> AccountFixed(
    Traversal& context, std::size_t count = 1) noexcept {
  if (count == 0) {
    return {};
  }
  if constexpr (Depth != 0) {
    auto depth = context.CheckDepth(Depth);
    if (!depth) {
      return depth;
    }
  }
  if constexpr (Elements != 0) {
    return context.ConsumeScaled(count, Elements);
  }
  return {};
}

template <typename T>
constexpr std::size_t CodecFixedDepth() noexcept {
  if constexpr (requires { Codec<T>::kFixedDepth; }) {
    return Codec<T>::kFixedDepth;
  } else if constexpr (Codec<T>::kRecord) {
    return 1;
  } else {
    return 0;
  }
}

template <typename T>
constexpr std::size_t CodecFixedElements() noexcept {
  if constexpr (requires { Codec<T>::kFixedElements; }) {
    return Codec<T>::kFixedElements;
  } else {
    return 0;
  }
}

[[nodiscard]] inline Result<MessageIndex> ReadMessageIndex(
    Reader& reader) noexcept {
  const auto bytes = reader.remaining_bytes();
  const std::size_t start = reader.absolute_position();
  auto length = reader.Read<std::uint32_t>();
  if (!length) {
    return std::unexpected(length.error());
  }
  auto body = reader.ReadBytes(*length);
  if (!body) {
    return std::unexpected(body.error());
  }
  auto index = MessageIndex::Parse(
      bytes.first(4 + static_cast<std::size_t>(*length)));
  if (!index) {
    Error error = index.error();
    error.offset += start;
    return std::unexpected(error);
  }
  return index;
}

template <typename T>
[[nodiscard]] Result<void> SizeMessageField(std::uint8_t tag,
    const std::optional<T>& field,
    std::size_t& size,
    std::uint8_t* tags,
    std::size_t& count,
    Traversal& context) {
  if (!field) {
    return {};
  }
  tags[count++] = tag;
  auto field_size = Codec<T>::Size(*field, context);
  if (!field_size) {
    return std::unexpected(field_size.error());
  }
  auto total = AddSize(size, *field_size);
  if (!total) {
    return std::unexpected(total.error());
  }
  size = *total;
  return {};
}

template <typename T>
[[nodiscard]] Result<void> EncodeMessageField(Writer& writer,
    std::size_t start,
    std::uint8_t tag,
    const std::optional<T>& field,
    std::uint8_t* tags,
    std::uint32_t* offsets,
    std::size_t& count,
    Traversal& context) {
  if (!field) {
    return {};
  }
  const std::size_t offset = writer.position() - start - 4;
  if (offset > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected(Error{ErrorCode::kOverflow, writer.position()});
  }
  tags[count] = tag;
  offsets[count++] = static_cast<std::uint32_t>(offset);
  return Codec<T>::Encode(writer, *field, context);
}

template <typename T>
[[nodiscard]] Result<void> DecodeMessageField(const MessageIndex& index,
    std::size_t start,
    std::uint8_t tag,
    std::optional<T>& target,
    Traversal& context) {
  target.reset();
  auto field = index.Field(tag);
  if (!field) {
    return {};
  }
  Reader field_reader(*field,
      start + static_cast<std::size_t>(field->data() - index.encoded().data()));
  auto result = Codec<T>::Decode(field_reader, target.emplace(), context);
  if (!result) {
    return result;
  }
  if (field_reader.remaining() != 0) {
    return std::unexpected(
        Error{ErrorCode::kTrailingData, field_reader.absolute_position()});
  }
  return {};
}

}  // namespace bebop::internal

namespace bebop {

//! Borrowed map entries for encoding
//! The entries and their referenced storage must outlive the encoding
//! operation.
template <typename Key, typename Value>
class MapRef {
 public:
  using key_type = Key;
  using mapped_type = Value;
  using value_type = std::pair<Key, Value>;

  constexpr MapRef() noexcept = default;

  constexpr MapRef(const value_type* entries, std::size_t count) noexcept
      : entries_(entries), count_(count) {
  }

  template <typename Range>
    requires(!std::same_as<std::remove_cvref_t<Range>, MapRef>) &&
                std::ranges::contiguous_range<Range> &&
                std::ranges::sized_range<Range> &&
                std::ranges::borrowed_range<Range> &&
                std::convertible_to<decltype(std::ranges::data(
                                        std::declval<Range&>())),
                    const value_type*>
  constexpr MapRef(Range&& entries) noexcept(
      noexcept(std::ranges::data(entries)) &&
      noexcept(std::ranges::size(entries)))
      : entries_(std::ranges::data(entries)),
        count_(std::ranges::size(entries)) {
  }

  std::size_t size() const noexcept {
    return count_;
  }

  const value_type* begin() const noexcept {
    return entries_;
  }

  const value_type* end() const noexcept {
    if (count_ == 0) {
      return entries_;
    }
    return entries_ + count_;
  }

 private:
  const value_type* entries_ = nullptr;
  std::size_t count_ = 0;
};

template <WireScalar T>
  requires(!std::is_enum_v<T>)
struct Codec<T> {
  static constexpr bool kRecord = false;
  static constexpr bool kFixed = true;
  static constexpr std::size_t kMinSize = sizeof(T);
  static constexpr std::size_t kFixedDepth = 0;
  static constexpr std::size_t kFixedElements = 0;
  static constexpr bool kDirectCopy = !std::same_as<T, bool>;

  [[nodiscard]] static Result<std::size_t> Size(
      const T&, internal::Traversal&) noexcept {
    return sizeof(T);
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, const T& value, internal::Traversal&) noexcept {
    return writer.Write(value);
  }

  [[nodiscard]] static Result<void> Decode(
      Reader& reader, T& value, internal::Traversal&) noexcept {
    auto result = reader.Read<T>();
    if (!result) {
      return std::unexpected(result.error());
    }

    value = *result;
    return {};
  }
};

template <typename T>
  requires std::is_enum_v<T>
struct Codec<T> {
  using Underlying = std::underlying_type_t<T>;

  static constexpr bool kRecord = false;
  static constexpr bool kFixed = true;
  static constexpr std::size_t kMinSize = sizeof(Underlying);
  static constexpr std::size_t kFixedDepth = 0;
  static constexpr std::size_t kFixedElements = 0;
  static constexpr bool kDirectCopy = true;

  [[nodiscard]] static Result<std::size_t> Size(
      T, internal::Traversal&) noexcept {
    return kMinSize;
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, T value, internal::Traversal&) noexcept {
    return writer.Write(std::to_underlying(value));
  }

  [[nodiscard]] static Result<void> Decode(
      Reader& reader, T& value, internal::Traversal&) noexcept {
    auto result = reader.Read<Underlying>();
    if (!result) {
      return std::unexpected(result.error());
    }
    value = static_cast<T>(*result);
    return {};
  }
};

template <>
struct Codec<Uuid> {
  static constexpr bool kRecord = false;
  static constexpr bool kFixed = true;
  static constexpr std::size_t kMinSize = 16;
  static constexpr std::size_t kFixedDepth = 0;
  static constexpr std::size_t kFixedElements = 0;

  [[nodiscard]] static Result<std::size_t> Size(
      const Uuid&, internal::Traversal&) noexcept {
    return kMinSize;
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, const Uuid& value, internal::Traversal&) noexcept {
    return writer.WriteUuid(value);
  }

  [[nodiscard]] static Result<void> Decode(
      Reader& reader, Uuid& value, internal::Traversal&) noexcept {
    auto result = reader.ReadUuid();
    if (!result) {
      return std::unexpected(result.error());
    }

    value = *result;
    return {};
  }
};

template <>
struct Codec<Timestamp> {
  static constexpr bool kRecord = false;
  static constexpr bool kFixed = true;
  static constexpr std::size_t kMinSize = 16;
  static constexpr std::size_t kFixedDepth = 0;
  static constexpr std::size_t kFixedElements = 0;

  [[nodiscard]] static Result<std::size_t> Size(
      const Timestamp&, internal::Traversal&) noexcept {
    return kMinSize;
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, Timestamp value, internal::Traversal&) noexcept {
    return writer.WriteTimestamp(value);
  }

  [[nodiscard]] static Result<void> Decode(
      Reader& reader, Timestamp& value, internal::Traversal&) noexcept {
    auto result = reader.ReadTimestamp();
    if (!result) {
      return std::unexpected(result.error());
    }

    value = *result;
    return {};
  }
};

template <>
struct Codec<Duration> {
  static constexpr bool kRecord = false;
  static constexpr bool kFixed = true;
  static constexpr std::size_t kMinSize = 12;
  static constexpr std::size_t kFixedDepth = 0;
  static constexpr std::size_t kFixedElements = 0;

  [[nodiscard]] static Result<std::size_t> Size(
      const Duration&, internal::Traversal&) noexcept {
    return kMinSize;
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, Duration value, internal::Traversal&) noexcept {
    return writer.WriteDuration(value);
  }

  [[nodiscard]] static Result<void> Decode(
      Reader& reader, Duration& value, internal::Traversal&) noexcept {
    auto result = reader.ReadDuration();
    if (!result) {
      return std::unexpected(result.error());
    }

    value = *result;
    return {};
  }
};

template <>
struct Codec<std::string_view> {
  static constexpr bool kRecord = false;
  static constexpr std::size_t kMinSize = 5;

  [[nodiscard]] static Result<std::size_t> Size(
      std::string_view value, internal::Traversal&) noexcept {
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }

    return internal::AddSize(value.size(), kMinSize);
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, std::string_view value, internal::Traversal&) noexcept {
    return writer.WriteString(value);
  }

  [[nodiscard]] static Result<void> Decode(
      Reader& reader, std::string_view& value, internal::Traversal&) noexcept {
    auto result = reader.ReadString();
    if (!result) {
      return std::unexpected(result.error());
    }

    value = *result;
    return {};
  }
};

template <typename Traits, typename Allocator>
struct Codec<std::basic_string<char, Traits, Allocator>> {
  using String = std::basic_string<char, Traits, Allocator>;

  static constexpr bool kRecord = false;
  static constexpr std::size_t kMinSize = 5;

  [[nodiscard]] static Result<std::size_t> Size(
      const String& value, internal::Traversal& context) noexcept {
    return Codec<std::string_view>::Size(
        std::string_view(value.data(), value.size()), context);
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, const String& value, internal::Traversal&) noexcept {
    return writer.WriteString(std::string_view(value.data(), value.size()));
  }
};

}  // namespace bebop

namespace bebop::internal {

template <typename T>
concept BulkScalar =
    WireScalar<T> && requires { requires Codec<T>::kDirectCopy; };

template <typename T>
concept FixedCodec = requires { requires Codec<T>::kFixed; };

template <typename T, typename Range>
[[nodiscard]] Result<std::size_t> SequenceSize(
    const Range& value, Traversal& context, SequenceKind kind) {
  auto scope = context.Enter();
  if (!scope) {
    return std::unexpected(scope.error());
  }

  std::size_t size = 0;
  if (kind == SequenceKind::kDynamic) {
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    size = 4;
  }

  auto count_result = context.Consume(value.size());
  if (!count_result) {
    return std::unexpected(count_result.error());
  }

  if constexpr (FixedCodec<T>) {
    auto fixed = AccountFixed<CodecFixedDepth<T>(), CodecFixedElements<T>()>(
        context, value.size());
    if (!fixed) {
      return std::unexpected(fixed.error());
    }
    constexpr std::size_t element_size = Codec<T>::kMinSize;
    if constexpr (element_size == 0) {
      return size;
    } else {
      if (value.size() >
          (std::numeric_limits<std::size_t>::max() - size) / element_size) {
        return std::unexpected(Error{ErrorCode::kOverflow});
      }
      return size + value.size() * element_size;
    }
  }

  for (std::size_t index = 0; index < value.size(); ++index) {
    auto element_size = Codec<T>::Size(value[index], context);
    if (!element_size) {
      return std::unexpected(element_size.error());
    }

    auto total_size = AddSize(size, *element_size);
    if (!total_size) {
      return total_size;
    }
    size = *total_size;
  }

  return size;
}

template <typename T, typename Range>
[[nodiscard]] Result<void> EncodeSequence(
    Writer& writer, const Range& value, Traversal& context, SequenceKind kind) {
  auto scope = context.Enter();
  if (!scope) {
    return std::unexpected(scope.error());
  }

  if (kind == SequenceKind::kDynamic &&
      value.size() > std::numeric_limits<std::uint32_t>::max()) {
    return std::unexpected(Error{ErrorCode::kOverflow, writer.position()});
  }

  auto count_result = context.Consume(value.size());
  if (!count_result) {
    return count_result;
  }

  if (kind == SequenceKind::kDynamic) {
    auto length_result = writer.Write(static_cast<std::uint32_t>(value.size()));
    if (!length_result) {
      return length_result;
    }
  }

  if constexpr (BulkScalar<T> && std::ranges::contiguous_range<const Range>) {
    return writer.WriteBytes(
        std::as_bytes(std::span(value.data(), value.size())));
  }

  if constexpr (requires {
                  Codec<T>::TryEncodeRange(
                      writer, std::span<const T>(value));
                }) {
    if (value.empty()) {
      return {};
    }
    if (value.size() <= writer.remaining() / Codec<T>::kMinSize) {
      auto fixed = AccountFixed<CodecFixedDepth<T>(), CodecFixedElements<T>()>(
          context, value.size());
      if (!fixed) {
        return fixed;
      }
      if (Codec<T>::TryEncodeRange(writer, std::span<const T>(value))) {
        return {};
      }
    }
  }

  for (const auto& element : value) {
    auto element_result = Codec<T>::Encode(writer, element, context);
    if (!element_result) {
      return element_result;
    }
  }

  return {};
}

}  // namespace bebop::internal

namespace bebop {

template <typename T, typename Allocator>
struct Codec<std::vector<T, Allocator>> {
  using Vector = std::vector<T, Allocator>;

  static constexpr bool kRecord = false;
  static constexpr std::size_t kMinSize = 4;

  [[nodiscard]] static Result<std::size_t> Size(
      const Vector& value, internal::Traversal& context) {
    return internal::SequenceSize<T>(
        value, context, internal::SequenceKind::kDynamic);
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, const Vector& value, internal::Traversal& context) {
    return internal::EncodeSequence<T>(
        writer, value, context, internal::SequenceKind::kDynamic);
  }
};

template <typename T, std::size_t N>
struct Codec<std::array<T, N>> {
  static constexpr bool kRecord = false;
  static constexpr bool kFixed = N == 0 || internal::FixedCodec<T>;
  static constexpr std::size_t kMinSize = Codec<T>::kMinSize * N;
  static constexpr std::size_t kFixedDepth = [] {
    if constexpr (N == 0) {
      return std::size_t{1};
    } else if constexpr (internal::FixedCodec<T>) {
      return std::size_t{1} + internal::CodecFixedDepth<T>();
    } else {
      return std::size_t{0};
    }
  }();
  static constexpr std::size_t kFixedElements = [] {
    if constexpr (N == 0) {
      return std::size_t{0};
    } else if constexpr (internal::FixedCodec<T>) {
      return internal::FixedArrayElements(N, internal::CodecFixedElements<T>());
    } else {
      return std::size_t{0};
    }
  }();

  [[nodiscard]] static Result<std::size_t> Size(
      const std::array<T, N>& value, internal::Traversal& context) {
    return internal::SequenceSize<T>(
        value, context, internal::SequenceKind::kFixed);
  }

  [[nodiscard]] static Result<void> Encode(Writer& writer,
      const std::array<T, N>& value,
      internal::Traversal& context) {
    return internal::EncodeSequence<T>(
        writer, value, context, internal::SequenceKind::kFixed);
  }

  [[nodiscard]] static Result<void> Decode(
      Reader& reader, std::array<T, N>& value, internal::Traversal& context) {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }

    auto count_result = context.Consume(N);
    if (!count_result) {
      return count_result;
    }

    if constexpr (internal::BulkScalar<T>) {
      auto bytes = reader.ReadBytes(N * sizeof(T));
      if (!bytes) {
        return std::unexpected(bytes.error());
      }
      if (!bytes->empty()) {
        std::memcpy(value.data(), bytes->data(), bytes->size());
      }
      return {};
    }

    if constexpr (requires {
                    Codec<T>::TryDecodeRange(reader, value.data(), N);
                  }) {
      if constexpr (N == 0) {
        return {};
      } else if (N <= reader.remaining() / Codec<T>::kMinSize) {
        auto fixed = internal::AccountFixed<internal::CodecFixedDepth<T>(),
            internal::CodecFixedElements<T>()>(context, N);
        if (!fixed) {
          return fixed;
        }
        if (Codec<T>::TryDecodeRange(reader, value.data(), N)) {
          return {};
        }
      }
    }

    for (T& element : value) {
      auto element_result = Codec<T>::Decode(reader, element, context);
      if (!element_result) {
        return element_result;
      }
    }

    return {};
  }
};

template <typename T, std::size_t N>
struct Codec<std::span<T, N>> {
  static constexpr bool kRecord = false;
  static constexpr bool kFixed =
      N != std::dynamic_extent &&
      (N == 0 || internal::FixedCodec<std::remove_const_t<T>>);
  static constexpr internal::SequenceKind kKind = [] {
    if constexpr (N == std::dynamic_extent) {
      return internal::SequenceKind::kDynamic;
    }
    return internal::SequenceKind::kFixed;
  }();

  static constexpr std::size_t kMinSize = [] {
    if constexpr (N == std::dynamic_extent) {
      return std::size_t{4};
    }
    return Codec<std::remove_const_t<T>>::kMinSize * N;
  }();
  static constexpr std::size_t kFixedDepth = [] {
    if constexpr (N == std::dynamic_extent) {
      return std::size_t{0};
    } else if constexpr (N == 0) {
      return std::size_t{1};
    } else if constexpr (internal::FixedCodec<std::remove_const_t<T>>) {
      return std::size_t{1} +
             internal::CodecFixedDepth<std::remove_const_t<T>>();
    } else {
      return std::size_t{0};
    }
  }();
  static constexpr std::size_t kFixedElements = [] {
    if constexpr (N == std::dynamic_extent || N == 0) {
      return std::size_t{0};
    } else if constexpr (internal::FixedCodec<std::remove_const_t<T>>) {
      return internal::FixedArrayElements(
          N, internal::CodecFixedElements<std::remove_const_t<T>>());
    } else {
      return std::size_t{0};
    }
  }();

  [[nodiscard]] static Result<std::size_t> Size(
      std::span<T, N> value, internal::Traversal& context) {
    return internal::SequenceSize<std::remove_const_t<T>>(
        value, context, kKind);
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, std::span<T, N> value, internal::Traversal& context) {
    return internal::EncodeSequence<std::remove_const_t<T>>(
        writer, value, context, kKind);
  }
};

}  // namespace bebop

namespace bebop::internal {

template <typename T>
[[nodiscard]] Result<std::uint32_t> ReadArrayCount(
    Reader& reader, Traversal& context) noexcept {
  auto count = reader.Read<std::uint32_t>();
  if (!count) {
    return std::unexpected(count.error());
  }
  auto consumed = context.Consume(*count);
  if (!consumed) {
    return std::unexpected(consumed.error());
  }
  if constexpr (Codec<T>::kMinSize != 0) {
    if (*count > reader.remaining() / Codec<T>::kMinSize) {
      return std::unexpected(
          Error{ErrorCode::kTruncated, reader.absolute_position()});
    }
  }
  return count;
}

template <typename T>
[[nodiscard]] Result<std::span<T>> AllocateArray(
    Traversal& context, std::size_t count, std::size_t offset) noexcept {
  auto* arena = context.arena();
  if (arena == nullptr) {
    return std::unexpected(Error{ErrorCode::kBufferTooSmall, offset});
  }
  auto result = arena->Allocate<T>(count);
  if (!result) {
    return std::unexpected(Error{result.error().code, offset});
  }
  return result;
}

template <typename T>
  requires(std::is_trivially_destructible_v<T> &&
           std::is_nothrow_default_constructible_v<T>)
[[nodiscard]] Result<T*> AllocateRaw(
    Traversal& context, std::size_t count, std::size_t offset) noexcept {
  if (count == 0) {
    return nullptr;
  }
  if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
    return std::unexpected(Error{ErrorCode::kOverflow, offset});
  }
  auto* arena = context.arena();
  if (arena == nullptr) {
    return std::unexpected(Error{ErrorCode::kBufferTooSmall, offset});
  }
  auto memory = arena->Allocate(count * sizeof(T), alignof(T));
  if (!memory) {
    return std::unexpected(Error{memory.error().code, offset});
  }
  return static_cast<T*>(*memory);
}

}  // namespace bebop::internal

namespace bebop {

template <typename T>
struct Codec<Array<T>> : Codec<std::span<const T>> {
  [[nodiscard]] static Result<void> Decode(
      Reader& reader, Array<T>& value, internal::Traversal& context) {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    auto count = internal::ReadArrayCount<T>(reader, context);
    if (!count) {
      return std::unexpected(count.error());
    }
    if constexpr (std::same_as<T, std::uint8_t>) {
      static_assert(std::same_as<T, unsigned char>);
      auto bytes = reader.ReadBytes(*count);
      if (!bytes) {
        return std::unexpected(bytes.error());
      }
      value = Bytes(reinterpret_cast<const std::uint8_t*>(bytes->data()),
          bytes->size());
    } else {
      auto raw = internal::AllocateRaw<T>(
          context, *count, reader.absolute_position());
      if (!raw) {
        return std::unexpected(raw.error());
      }
      T* data = *raw;
      if constexpr (internal::BulkScalar<T>) {
        auto bytes =
            reader.ReadBytes(static_cast<std::size_t>(*count) * sizeof(T));
        if (!bytes) {
          return std::unexpected(bytes.error());
        }
        if (!bytes->empty()) {
          data = static_cast<T*>(
              std::memcpy(data, bytes->data(), bytes->size()));
        }
      } else {
        bool decoded_range = false;
        if constexpr (requires {
                        Codec<T>::TryDecodeRange(reader, data, *count);
                      }) {
          if (*count == 0) {
            decoded_range = true;
          } else if (*count <= reader.remaining() / Codec<T>::kMinSize) {
            auto fixed = internal::AccountFixed<internal::CodecFixedDepth<T>(),
                internal::CodecFixedElements<T>()>(context, *count);
            if (!fixed) {
              return fixed;
            }
            decoded_range = Codec<T>::TryDecodeRange(reader, data, *count);
          }
        }
        if (!decoded_range) {
          for (std::size_t index = 0; index < *count; ++index) {
            auto* element = std::construct_at(data + index);
            auto result = Codec<T>::Decode(reader, *element, context);
            if (!result) {
              return result;
            }
          }
        }
      }
      value = Array<T>(data, *count);
    }
    return {};
  }
};

}  // namespace bebop

namespace bebop::internal {

template <typename Key, typename Value>
[[nodiscard]] Result<std::uint32_t> ReadMapCount(
    Reader& reader, Traversal& context) {
  auto count = reader.Read<std::uint32_t>();
  if (!count) {
    return std::unexpected(count.error());
  }
  auto consumed = context.Consume(*count);
  if (!consumed) {
    return std::unexpected(consumed.error());
  }
  constexpr auto entry_min_size = Codec<Key>::kMinSize + Codec<Value>::kMinSize;
  if constexpr (entry_min_size != 0) {
    if (*count > reader.remaining() / entry_min_size) {
      return std::unexpected(
          Error{ErrorCode::kTruncated, reader.absolute_position()});
    }
  }
  return count;
}

template <typename Map>
struct MapCodec {
  using Key = typename Map::key_type;
  using Value = typename Map::mapped_type;

  static constexpr bool kRecord = false;
  static constexpr std::size_t kMinSize = 4;

  [[nodiscard]] static Result<std::size_t> Size(
      const Map& value, Traversal& context) {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    auto count = context.Consume(value.size());
    if (!count) {
      return std::unexpected(count.error());
    }
    std::size_t size = kMinSize;
    for (const auto& [key, element] : value) {
      auto key_size = Codec<Key>::Size(key, context);
      if (!key_size) {
        return std::unexpected(key_size.error());
      }
      auto element_size = Codec<Value>::Size(element, context);
      if (!element_size) {
        return std::unexpected(element_size.error());
      }
      auto with_key = AddSize(size, *key_size);
      if (!with_key) {
        return with_key;
      }
      auto with_value = AddSize(*with_key, *element_size);
      if (!with_value) {
        return with_value;
      }
      size = *with_value;
    }
    return size;
  }

  [[nodiscard]] static Result<void> Encode(
      Writer& writer, const Map& value, Traversal& context) {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    if (value.size() > std::numeric_limits<std::uint32_t>::max()) {
      return std::unexpected(Error{ErrorCode::kOverflow, writer.position()});
    }
    auto count = context.Consume(value.size());
    if (!count) {
      return count;
    }
    auto prefix = writer.Write(static_cast<std::uint32_t>(value.size()));
    if (!prefix) {
      return prefix;
    }
    for (const auto& [key, element] : value) {
      auto key_result = Codec<Key>::Encode(writer, key, context);
      if (!key_result) {
        return key_result;
      }
      auto element_result = Codec<Value>::Encode(writer, element, context);
      if (!element_result) {
        return element_result;
      }
    }
    return {};
  }
};

}  // namespace bebop::internal

namespace bebop {

template <typename Key, typename Value>
struct Codec<MapRef<Key, Value>> : internal::MapCodec<MapRef<Key, Value>> {
  static Result<void> Decode(
      Reader&, MapRef<Key, Value>&, internal::Traversal&) = delete;
};

template <typename Key, typename Value, MapOrder Order>
struct Codec<Map<Key, Value, Order>>
    : internal::MapCodec<Map<Key, Value, Order>> {
  using Type = Map<Key, Value, Order>;

  [[nodiscard]] static Result<void> Decode(
      Reader& reader, Type& value, internal::Traversal& context) {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    auto count = internal::ReadMapCount<Key, Value>(reader, context);
    if (!count) {
      return std::unexpected(count.error());
    }
    auto* arena = context.arena();
    if (arena == nullptr) {
      return std::unexpected(
          Error{ErrorCode::kBufferTooSmall, reader.absolute_position()});
    }
    auto storage = internal::MapStorage<Type>::Allocate(*arena, *count);
    if (!storage) {
      return std::unexpected(
          Error{storage.error().code, reader.absolute_position()});
    }
    for (std::uint32_t row = 0; row < *count; ++row) {
      auto& [key, element] = storage->entries[row];
      auto key_result = Codec<Key>::Decode(reader, key, context);
      if (!key_result) {
        return key_result;
      }
      auto value_result = Codec<Value>::Decode(reader, element, context);
      if (!value_result) {
        return value_result;
      }
      storage->Insert(row);
    }
    value = storage->Finish();
    return {};
  }
};

template <typename Key, typename Value, typename Compare, typename Allocator>
struct Codec<std::map<Key, Value, Compare, Allocator>>
    : internal::MapCodec<std::map<Key, Value, Compare, Allocator>> {};

template <typename Key,
    typename Value,
    typename Hasher,
    typename Equal,
    typename Allocator>
struct Codec<std::unordered_map<Key, Value, Hasher, Equal, Allocator>>
    : internal::MapCodec<
          std::unordered_map<Key, Value, Hasher, Equal, Allocator>> {};

}  // namespace bebop

namespace bebop::internal {

enum class TraversalMode {
  kSize,
  kEncode,
  kDecode,
};

template <typename T>
struct MessageTraversal;

template <typename T>
struct StructTraversal;

template <typename T>
struct UnionTraversal;

template <std::uint8_t Tag, auto Member>
struct TraversalField {
  static constexpr std::uint8_t kTag = Tag;

  template <typename T>
  static decltype(auto) Get(T& value) {
    return std::invoke(Member, value);
  }
};

template <typename T>
concept RecursiveMessage = requires { MessageTraversal<T>::kFields; };

template <typename T>
concept RecursiveStruct = requires { StructTraversal<T>::kFields; };

template <typename T>
concept RecursiveUnion = requires { UnionTraversal<T>::kTags; };

template <typename T>
struct RecursiveValue
    : std::bool_constant<RecursiveMessage<T> || RecursiveStruct<T> ||
                         RecursiveUnion<T>> {};

template <typename T, typename Allocator>
struct RecursiveValue<std::vector<T, Allocator>> : RecursiveValue<T> {};

template <typename T, std::size_t N>
struct RecursiveValue<std::array<T, N>> : RecursiveValue<T> {};

template <typename T, std::size_t N>
struct RecursiveValue<std::span<T, N>>
    : RecursiveValue<std::remove_const_t<T>> {};

template <typename T>
struct RecursiveValue<Array<T>> : RecursiveValue<T> {};

template <typename Key, typename Value, MapOrder Order>
struct RecursiveValue<Map<Key, Value, Order>> : RecursiveValue<Value> {};

template <typename Key, typename Value, typename Compare, typename Allocator>
struct RecursiveValue<std::map<Key, Value, Compare, Allocator>>
    : RecursiveValue<Value> {};

template <typename Key,
    typename Value,
    typename Hasher,
    typename Equal,
    typename Allocator>
struct RecursiveValue<std::unordered_map<Key, Value, Hasher, Equal, Allocator>>
    : RecursiveValue<Value> {};

template <typename Key, typename Value>
struct RecursiveValue<MapRef<Key, Value>> : RecursiveValue<Value> {};

template <typename T, TraversalMode Mode>
using TraversalValue =
    std::conditional_t<Mode == TraversalMode::kDecode, T, const T>;

template <typename T, TraversalMode Mode>
struct TraversalFrame;

template <TraversalMode Mode>
class CodecTraversal {
 public:
  CodecTraversal(Traversal& context,
      std::span<std::byte> scratch,
      Writer* writer = nullptr)
      : context(context), stack(scratch, context), writer(writer) {
  }

  template <typename T>
  Result<void> Visit(T& value, Reader* reader = nullptr) {
    using Value = std::remove_cvref_t<T>;
    if constexpr (RecursiveValue<Value>::value) {
      return stack.template Push<TraversalFrame<Value, Mode>>(value, reader);
    } else if constexpr (Mode == TraversalMode::kSize) {
      auto value_size = Codec<Value>::Size(value, context);
      if (!value_size) {
        return std::unexpected(value_size.error());
      }
      return Add(*value_size);
    } else if constexpr (Mode == TraversalMode::kEncode) {
      return Codec<Value>::Encode(*writer, value, context);
    } else {
      return Codec<Value>::Decode(*reader, value, context);
    }
  }

  Result<void> Add(std::size_t amount) {
    auto total = AddSize(size, amount);
    if (!total) {
      return std::unexpected(total.error());
    }
    size = *total;
    return {};
  }

  Traversal& context;
  TraversalStack<CodecTraversal> stack;
  Writer* writer;
  std::size_t size = 0;
};

template <typename Callback, std::size_t... Indices>
Result<void> DispatchTraversalIndex(
    std::size_t index, Callback&& callback, std::index_sequence<Indices...>) {
  Result<void> result;
  auto visit = [&]<std::size_t Index>() {
    if (index != Index) {
      return false;
    }
    result = callback(std::integral_constant<std::size_t, Index>{});
    return true;
  };
  const bool found = (visit.template operator()<Indices>() || ...);
  if (!found) {
    return std::unexpected(Error{ErrorCode::kInvalidMessage});
  }
  return result;
}

template <std::size_t Count, typename Callback>
Result<void> DispatchTraversalIndex(std::size_t index, Callback&& callback) {
  if constexpr (Count == 0) {
    return std::unexpected(Error{ErrorCode::kInvalidMessage});
  } else {
    return DispatchTraversalIndex(index,
        std::forward<Callback>(callback),
        std::make_index_sequence<Count>{});
  }
}

template <typename Tuple, typename Callback>
Result<void> VisitTraversalField(
    const Tuple& fields, std::size_t index, Callback&& callback) {
  return DispatchTraversalIndex<std::tuple_size_v<Tuple>>(
      index, [&](auto position) {
        return callback(std::get<decltype(position)::value>(fields));
      });
}

struct EmptyFrameField {};

template <typename T, TraversalMode Mode>
  requires RecursiveMessage<T>
struct TraversalFrame<T, Mode> {
  static constexpr auto& kFields = MessageTraversal<T>::kFields;
  static constexpr std::size_t kFieldCount =
      std::tuple_size_v<std::remove_cvref_t<decltype(kFields)>>;

  struct DecodeState {
    Reader* reader = nullptr;
    Reader field_reader{{}};
    std::optional<MessageIndex> index;
    std::span<const std::byte> encoded;
    bool pending = false;
  };

  explicit TraversalFrame(
      TraversalValue<T, Mode>& value, Reader* reader = nullptr)
      : value(value) {
    if constexpr (Mode == TraversalMode::kDecode) {
      decode.reader = reader;
    } else {
      (void)reader;
    }
  }

  Result<void> Step(CodecTraversal<Mode>& machine,
      TraversalStack<CodecTraversal<Mode>>& stack) {
    if (!started) {
      started = true;
      auto result = Start(machine);
      if (!result) {
        return result;
      }
    }
    if constexpr (Mode == TraversalMode::kDecode) {
      if (decode.pending && decode.field_reader.remaining() != 0) {
        return std::unexpected(Error{ErrorCode::kTrailingData,
            decode.field_reader.absolute_position()});
      }
      decode.pending = false;
    }
    if (next == kFieldCount) {
      auto result = Finish(machine);
      if (!result) {
        return result;
      }
      stack.Pop();
      return {};
    }
    return VisitTraversalField(
        kFields, next++, [&](auto field) -> Result<void> {
          auto& member = field.Get(value);
          if constexpr (Mode == TraversalMode::kDecode) {
            using Member = std::remove_reference_t<decltype(member)>;
            if constexpr (std::is_pointer_v<Member>) {
              member = nullptr;
            } else {
              member.reset();
            }
            auto bytes = decode.index->Field(field.kTag);
            if (!bytes) {
              return {};
            }
            decode.field_reader = Reader(*bytes,
                start + static_cast<std::size_t>(
                            bytes->data() - decode.encoded.data()));
            decode.pending = true;
            if constexpr (std::is_pointer_v<Member>) {
              using Element = std::remove_const_t<std::remove_pointer_t<Member>>;
              auto allocation = AllocateArray<Element>(
                  machine.context, 1, decode.field_reader.absolute_position());
              if (!allocation) {
                return std::unexpected(allocation.error());
              }
              member = allocation->data();
              return machine.Visit(allocation->front(), &decode.field_reader);
            } else {
              return machine.Visit(member.emplace(), &decode.field_reader);
            }
          } else {
            if (!member) {
              return {};
            }
            tags[count] = field.kTag;
            if constexpr (Mode == TraversalMode::kEncode) {
              const std::size_t offset = machine.writer->position() - start - 4;
              if (offset > std::numeric_limits<std::uint32_t>::max()) {
                return std::unexpected(
                    Error{ErrorCode::kOverflow, machine.writer->position()});
              }
              offsets[count] = static_cast<std::uint32_t>(offset);
            }
            ++count;
            return machine.Visit(*member);
          }
        });
  }

  Result<void> Start(CodecTraversal<Mode>& machine) {
    if constexpr (Mode == TraversalMode::kSize) {
      start = machine.size;
      return {};
    } else if constexpr (Mode == TraversalMode::kEncode) {
      start = machine.writer->position();
      return machine.writer->Write(std::uint32_t{0});
    } else {
      start = decode.reader->absolute_position();
      decode.encoded = decode.reader->remaining_bytes();
      auto parsed = ReadMessageIndex(*decode.reader);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      if constexpr (requires {
                      MessageTraversal<T>::ClearDeprecatedFields(value);
                    }) {
        MessageTraversal<T>::ClearDeprecatedFields(value);
      }
      decode.index = *parsed;
      return {};
    }
  }

  Result<void> Finish(CodecTraversal<Mode>& machine) {
    if constexpr (Mode == TraversalMode::kSize) {
      const std::size_t payload = machine.size - start;
      auto total = MessageSize(payload, std::span(tags).first(count));
      if (!total) {
        return std::unexpected(total.error());
      }
      return machine.Add(*total - payload);
    } else if constexpr (Mode == TraversalMode::kEncode) {
      return FinishMessage(*machine.writer,
          start,
          std::span(tags).first(count),
          std::span(offsets).first(count));
    } else {
      return {};
    }
  }

  TraversalValue<T, Mode>& value;
  std::size_t next = 0;
  std::size_t start = 0;
  bool started = false;
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<Mode == TraversalMode::kDecode, DecodeState, EmptyFrameField>
          decode{};
  BEBOP_NO_UNIQUE_ADDRESS std::conditional_t<Mode != TraversalMode::kDecode,
      std::array<std::uint8_t, kFieldCount>,
      EmptyFrameField>
      tags{};
  BEBOP_NO_UNIQUE_ADDRESS std::conditional_t<Mode == TraversalMode::kEncode,
      std::array<std::uint32_t, kFieldCount>,
      EmptyFrameField>
      offsets{};
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<Mode != TraversalMode::kDecode, std::size_t, EmptyFrameField>
          count{};
};

template <RecursiveStruct T, TraversalMode Mode>
struct TraversalFrame<T, Mode> {
  static constexpr auto& kFields = StructTraversal<T>::kFields;
  static constexpr std::size_t kFieldCount =
      std::tuple_size_v<std::remove_cvref_t<decltype(kFields)>>;

  explicit TraversalFrame(
      TraversalValue<T, Mode>& value, Reader* reader = nullptr)
      : value(value), reader(reader) {
  }

  Result<void> Step(CodecTraversal<Mode>& machine,
      TraversalStack<CodecTraversal<Mode>>& stack) {
    if (next == kFieldCount) {
      stack.Pop();
      return {};
    }
    return VisitTraversalField(kFields, next++, [&](auto field) {
      return machine.Visit(field.Get(value), reader);
    });
  }

  TraversalValue<T, Mode>& value;
  Reader* reader;
  std::size_t next = 0;
};

template <RecursiveUnion T, TraversalMode Mode>
struct TraversalFrame<T, Mode> {
  static constexpr auto& kTags = UnionTraversal<T>::kTags;
  static constexpr std::size_t kBranches = kTags.size();

  struct DecodeState {
    Reader* reader = nullptr;
    Reader region{{}};
  };

  explicit TraversalFrame(
      TraversalValue<T, Mode>& value, Reader* reader = nullptr)
      : value(value) {
    if constexpr (Mode == TraversalMode::kDecode) {
      decode.reader = reader;
    } else {
      (void)reader;
    }
  }

  Result<void> Step(CodecTraversal<Mode>& machine,
      TraversalStack<CodecTraversal<Mode>>& stack) {
    if (started) {
      auto result = Finish(machine);
      if (!result) {
        return result;
      }
      stack.Pop();
      return {};
    }
    started = true;
    auto result = Start(machine);
    if (!result) {
      return result;
    }
    if (branch == kBranches) {
      return Unknown(machine);
    }
    return DispatchTraversalIndex<kBranches>(branch, [&](auto position) {
      constexpr auto index = decltype(position)::value;
      if constexpr (Mode == TraversalMode::kDecode) {
        auto& payload = value.value.template emplace<index>();
        return machine.Visit(payload, &decode.region);
      } else {
        return machine.Visit(std::get<index>(value.value));
      }
    });
  }

  Result<void> Start(CodecTraversal<Mode>& machine) {
    if constexpr (Mode == TraversalMode::kDecode) {
      auto length = decode.reader->template Read<std::uint32_t>();
      if (!length) {
        return std::unexpected(length.error());
      }
      if (*length == 0) {
        return std::unexpected(
            Error{ErrorCode::kInvalidUnion, decode.reader->absolute_position()});
      }
      auto payload = decode.reader->ReadRegion(*length);
      if (!payload) {
        return std::unexpected(payload.error());
      }
      decode.region = *payload;
      auto discriminator = decode.region.template Read<std::uint8_t>();
      if (!discriminator) {
        return std::unexpected(discriminator.error());
      }
      tag = *discriminator;
      if (tag == 0) {
        return std::unexpected(Error{ErrorCode::kInvalidUnion,
            decode.region.absolute_position() - 1});
      }
      branch = static_cast<std::size_t>(
          std::find(kTags.begin(), kTags.end(), tag) - kTags.begin());
      return {};
    } else {
      branch = value.value.index();
      if (branch > kBranches) {
        return std::unexpected(Error{ErrorCode::kInvalidUnion});
      }
      if (branch == kBranches) {
        tag = std::get<kBranches>(value.value).discriminator;
        if (tag == 0 ||
            std::find(kTags.begin(), kTags.end(), tag) != kTags.end()) {
          return std::unexpected(Error{ErrorCode::kInvalidUnion});
        }
      } else {
        tag = kTags[branch];
      }
      if constexpr (Mode == TraversalMode::kSize) {
        start = machine.size;
        return machine.Add(5);
      } else {
        start = machine.writer->position();
        auto length = machine.writer->Write(std::uint32_t{0});
        if (!length) {
          return length;
        }
        return machine.writer->Write(tag);
      }
    }
  }

  Result<void> Unknown(CodecTraversal<Mode>& machine) {
    if constexpr (Mode == TraversalMode::kDecode) {
      auto consumed = machine.context.Consume(decode.region.remaining());
      if (!consumed) {
        return consumed;
      }
      auto& unknown = value.value.template emplace<kBranches>();
      unknown.discriminator = tag;
      auto bytes = decode.region.ReadBytes(decode.region.remaining());
      if (!bytes) {
        return std::unexpected(bytes.error());
      }
      unknown.payload = *bytes;
      return {};
    } else {
      const auto& unknown = std::get<kBranches>(value.value);
      auto consumed = machine.context.Consume(unknown.payload.size());
      if (!consumed) {
        return consumed;
      }
      if constexpr (Mode == TraversalMode::kSize) {
        return machine.Add(unknown.payload.size());
      } else {
        return machine.writer->WriteBytes(unknown.payload);
      }
    }
  }

  Result<void> Finish(CodecTraversal<Mode>& machine) {
    if constexpr (Mode == TraversalMode::kDecode) {
      if (decode.region.remaining() != 0) {
        return std::unexpected(Error{
            ErrorCode::kTrailingData, decode.region.absolute_position()});
      }
      return {};
    } else {
      std::size_t length = 0;
      if constexpr (Mode == TraversalMode::kSize) {
        length = machine.size - start - 4;
      } else {
        length = machine.writer->position() - start - 4;
      }
      if (length > std::numeric_limits<std::uint32_t>::max()) {
        return std::unexpected(Error{ErrorCode::kOverflow, start});
      }
      if constexpr (Mode == TraversalMode::kEncode) {
        return machine.writer->Patch(start, static_cast<std::uint32_t>(length));
      } else {
        return {};
      }
    }
  }

  TraversalValue<T, Mode>& value;
  std::size_t branch = 0;
  std::uint8_t tag = 0;
  bool started = false;
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<Mode == TraversalMode::kDecode, DecodeState, EmptyFrameField>
          decode{};
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<Mode != TraversalMode::kDecode, std::size_t, EmptyFrameField>
          start{};
};

template <typename Sequence, TraversalMode Mode, bool Dynamic>
struct SequenceTraversalFrame {
  using Element = std::remove_cv_t<typename Sequence::value_type>;

  explicit SequenceTraversalFrame(
      TraversalValue<Sequence, Mode>& value, Reader* reader = nullptr)
      : value(value) {
    if constexpr (Mode == TraversalMode::kDecode) {
      this->reader = reader;
    } else {
      (void)reader;
    }
  }

  Result<void> Step(CodecTraversal<Mode>& machine,
      TraversalStack<CodecTraversal<Mode>>& stack) {
    if (!started) {
      started = true;
      if constexpr (Mode == TraversalMode::kDecode && Dynamic) {
        auto length = reader->template Read<std::uint32_t>();
        if (!length) {
          return std::unexpected(length.error());
        }
        count = *length;
      } else {
        count = value.size();
      }
      auto consumed = machine.context.Consume(count);
      if (!consumed) {
        return consumed;
      }
      if constexpr (Mode == TraversalMode::kDecode) {
        if constexpr (Codec<Element>::kMinSize != 0) {
          if (count > reader->remaining() / Codec<Element>::kMinSize) {
            return std::unexpected(
                Error{ErrorCode::kTruncated, reader->absolute_position()});
          }
        }
        if constexpr (Dynamic) {
          static_assert(std::same_as<Sequence, Array<Element>>);
          auto raw = AllocateRaw<Element>(
              machine.context, count, reader->absolute_position());
          if (!raw) {
            return std::unexpected(raw.error());
          }
          writable = *raw;
        }
      } else if constexpr (Dynamic) {
        if (count > std::numeric_limits<std::uint32_t>::max()) {
          return std::unexpected(Error{ErrorCode::kOverflow});
        }
        if constexpr (Mode == TraversalMode::kSize) {
          auto result = machine.Add(4);
          if (!result) {
            return result;
          }
        } else {
          auto result =
              machine.writer->Write(static_cast<std::uint32_t>(count));
          if (!result) {
            return result;
          }
        }
      }
    }
    if (next == count) {
      if constexpr (Mode == TraversalMode::kDecode && Dynamic) {
        value = Array<Element>(writable, count);
      }
      stack.Pop();
      return {};
    }
    if constexpr (Mode == TraversalMode::kDecode && Dynamic) {
      auto* element = std::construct_at(writable + next++);
      return machine.Visit(*element, reader);
    } else if constexpr (Mode == TraversalMode::kDecode) {
      return machine.Visit(value[next++], reader);
    } else {
      return machine.Visit(value[next++]);
    }
  }

  TraversalValue<Sequence, Mode>& value;
  std::size_t next = 0;
  std::size_t count = 0;
  bool started = false;
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<Mode == TraversalMode::kDecode, Reader*, EmptyFrameField>
          reader{};
  BEBOP_NO_UNIQUE_ADDRESS std::conditional_t<Mode == TraversalMode::kDecode &&
                                               Dynamic,
      Element*,
      EmptyFrameField>
      writable{};
};

template <typename T, typename Allocator, TraversalMode Mode>
  requires(Mode != TraversalMode::kDecode)
struct TraversalFrame<std::vector<T, Allocator>, Mode>
    : SequenceTraversalFrame<std::vector<T, Allocator>, Mode, true> {
  using SequenceTraversalFrame<std::vector<T, Allocator>, Mode, true>::
      SequenceTraversalFrame;
};

template <typename T, std::size_t N, TraversalMode Mode>
struct TraversalFrame<std::array<T, N>, Mode>
    : SequenceTraversalFrame<std::array<T, N>, Mode, false> {
  using SequenceTraversalFrame<std::array<T, N>, Mode, false>::
      SequenceTraversalFrame;
};

template <typename T, std::size_t N, TraversalMode Mode>
  requires(Mode != TraversalMode::kDecode)
struct TraversalFrame<std::span<T, N>, Mode>
    : SequenceTraversalFrame<std::span<T, N>, Mode, N == std::dynamic_extent> {
  using SequenceTraversalFrame<std::span<T, N>,
      Mode,
      N == std::dynamic_extent>::SequenceTraversalFrame;
};

template <typename T, TraversalMode Mode>
struct TraversalFrame<Array<T>, Mode>
    : SequenceTraversalFrame<Array<T>, Mode, true> {
  using SequenceTraversalFrame<Array<T>, Mode, true>::SequenceTraversalFrame;
};

template <typename Map, TraversalMode Mode>
struct MapTraversalFrame {
  static_assert(Mode != TraversalMode::kDecode);
  using Iterator = decltype(std::declval<const Map&>().begin());

  explicit MapTraversalFrame(const Map& value, Reader* = nullptr)
      : value(value) {
  }

  Result<void> Step(CodecTraversal<Mode>& machine,
      TraversalStack<CodecTraversal<Mode>>& stack) {
    if (!iterator) {
      const auto count = value.size();
      if (count > std::numeric_limits<std::uint32_t>::max()) {
        return std::unexpected(Error{ErrorCode::kOverflow});
      }
      auto consumed = machine.context.Consume(count);
      if (!consumed) {
        return consumed;
      }
      if constexpr (Mode == TraversalMode::kSize) {
        auto result = machine.Add(4);
        if (!result) {
          return result;
        }
      } else {
        auto result = machine.writer->Write(static_cast<std::uint32_t>(count));
        if (!result) {
          return result;
        }
      }
      iterator = value.begin();
    }
    if (*iterator == value.end()) {
      stack.Pop();
      return {};
    }
    const auto& [key, element] = *(*iterator)++;
    auto result = machine.Visit(key);
    if (!result) {
      return result;
    }
    return machine.Visit(element);
  }

  const Map& value;
  std::optional<Iterator> iterator;
};

template <typename Key, typename Value, TraversalMode Mode>
  requires(Mode != TraversalMode::kDecode)
struct TraversalFrame<MapRef<Key, Value>, Mode>
    : MapTraversalFrame<MapRef<Key, Value>, Mode> {
  using MapTraversalFrame<MapRef<Key, Value>, Mode>::MapTraversalFrame;
};

template <typename Key, typename Value, MapOrder Order, TraversalMode Mode>
  requires(Mode != TraversalMode::kDecode)
struct TraversalFrame<Map<Key, Value, Order>, Mode>
    : MapTraversalFrame<Map<Key, Value, Order>, Mode> {
  using MapTraversalFrame<Map<Key, Value, Order>, Mode>::MapTraversalFrame;
};

template <typename Key,
    typename Value,
    typename Compare,
    typename Allocator,
    TraversalMode Mode>
  requires(Mode != TraversalMode::kDecode)
struct TraversalFrame<std::map<Key, Value, Compare, Allocator>, Mode>
    : MapTraversalFrame<std::map<Key, Value, Compare, Allocator>, Mode> {
  using MapTraversalFrame<std::map<Key, Value, Compare, Allocator>,
      Mode>::MapTraversalFrame;
};

template <typename Key,
    typename Value,
    typename Hasher,
    typename Equal,
    typename Allocator,
    TraversalMode Mode>
  requires(Mode != TraversalMode::kDecode)
struct TraversalFrame<
    std::unordered_map<Key, Value, Hasher, Equal, Allocator>,
    Mode>
    : MapTraversalFrame<
          std::unordered_map<Key, Value, Hasher, Equal, Allocator>,
          Mode> {
  using MapTraversalFrame<
      std::unordered_map<Key, Value, Hasher, Equal, Allocator>,
      Mode>::MapTraversalFrame;
};

template <typename Key, typename Value, MapOrder Order>
struct TraversalFrame<Map<Key, Value, Order>, TraversalMode::kDecode> {
  using Type = Map<Key, Value, Order>;
  using Machine = CodecTraversal<TraversalMode::kDecode>;

  TraversalFrame(Type& value, Reader* reader) : value(value), reader(reader) {
  }

  Result<void> Step(Machine& machine, TraversalStack<Machine>& stack) {
    if (!storage) {
      auto count = ReadMapCount<Key, Value>(*reader, machine.context);
      if (!count) {
        return std::unexpected(count.error());
      }
      auto* arena = machine.context.arena();
      if (arena == nullptr) {
        return std::unexpected(
            Error{ErrorCode::kBufferTooSmall, reader->absolute_position()});
      }
      auto block = MapStorage<Type>::Allocate(*arena, *count);
      if (!block) {
        return std::unexpected(Error{block.error().code, reader->absolute_position()});
      }
      storage = *block;
    }
    if (next == storage->entries.size()) {
      value = storage->Finish();
      stack.Pop();
      return {};
    }
    const auto row = next++;
    auto& [key, element] = storage->entries[row];
    auto result = Codec<Key>::Decode(*reader, key, machine.context);
    if (!result) {
      return result;
    }
    storage->Insert(row);
    return machine.Visit(element, reader);
  }

  Type& value;
  Reader* reader;
  std::optional<MapStorage<Type>> storage;
  std::uint32_t next = 0;
};

template <typename Callback>
decltype(auto) WithTraversalStorage(Traversal& context, Callback&& callback) {
  auto scratch = context.traversal_scratch();
  if (context.has_traversal_scratch()) {
    return callback(scratch);
  }
  std::array<std::byte, 16 * 1024> storage;
  return callback(std::span(storage));
}

template <typename T>
  requires RecursiveValue<T>::value
Result<std::size_t> TraverseSize(const T& value, Traversal& context) {
  return WithTraversalStorage(
      context, [&](std::span<std::byte> scratch) -> Result<std::size_t> {
        CodecTraversal<TraversalMode::kSize> machine(context, scratch);
        auto root = machine.Visit(value);
        if (!root) {
          return std::unexpected(root.error());
        }
        auto result = machine.stack.Run(machine);
        if (!result) {
          return std::unexpected(result.error());
        }
        return machine.size;
      });
}

template <typename T>
  requires RecursiveValue<T>::value
Result<void> TraverseEncode(
    Writer& writer, const T& value, Traversal& context) {
  return WithTraversalStorage(
      context, [&](std::span<std::byte> scratch) -> Result<void> {
        CodecTraversal<TraversalMode::kEncode> machine(
            context, scratch, &writer);
        auto root = machine.Visit(value);
        if (!root) {
          return root;
        }
        return machine.stack.Run(machine);
      });
}

template <typename T>
  requires RecursiveValue<T>::value
Result<void> TraverseDecode(Reader& reader, T& value, Traversal& context) {
  return WithTraversalStorage(
      context, [&](std::span<std::byte> scratch) -> Result<void> {
        CodecTraversal<TraversalMode::kDecode> machine(context, scratch);
        auto root = machine.Visit(value, &reader);
        if (!root) {
          return root;
        }
        return machine.stack.Run(machine);
      });
}

}  // namespace bebop::internal

namespace bebop::internal {

inline constexpr std::uint32_t kNoViewIndexBlock = UINT32_MAX;
inline constexpr std::uint32_t kViewIndexRootPosition = 20;
inline constexpr std::uint32_t kViewIndexHeaderSize = 28;
inline constexpr std::uint32_t kViewIndexBlockHeaderSize = 9;
inline constexpr std::size_t kViewIndexFenceStride = 8;

enum class ViewIndexBlockKind : std::uint8_t {
  kOffsets = 1,
  kRecords = 2,
  kMapEntries = 3,
  kFences = 4,
};

struct ViewIndexRows {
  std::uint32_t block;
  std::uint32_t width;

  std::uint32_t Word(std::size_t row, std::uint32_t member = 0) const noexcept {
    return block + kViewIndexBlockHeaderSize +
           static_cast<std::uint32_t>(row) * width + member * 4;
  }
};

class ViewIndexWriter {
 public:
  ViewIndexWriter(Writer& payload, std::span<std::byte> destination)
      : payload_(payload), metadata_(destination) {
  }

  Result<void> Begin(UInt128 schema_id) {
    auto result = metadata_.Write(schema_id);
    if (!result) {
      return result;
    }
    return metadata_.Fill(
        kViewIndexHeaderSize - sizeof(schema_id), std::byte{0xff});
  }

  Result<ViewIndexRows> Reserve(
      ViewIndexBlockKind kind, std::size_t count, std::uint32_t parent_link) {
    std::uint32_t width = 4;
    if (kind == ViewIndexBlockKind::kRecords) {
      width = 8;
    } else if (kind == ViewIndexBlockKind::kMapEntries) {
      width = 12;
    }
    constexpr auto overhead = kViewIndexBlockHeaderSize;
    const auto start = metadata_.position();
    if (start > kNoViewIndexBlock - overhead ||
        count > (kNoViewIndexBlock - start - overhead) / width) {
      return std::unexpected(Error{ErrorCode::kOverflow, start});
    }
    const auto bytes = static_cast<std::uint32_t>(count) * width;
    auto result =
        metadata_.Write(static_cast<std::uint32_t>(overhead - 4 + bytes));
    if (!result) {
      return std::unexpected(result.error());
    }
    result = metadata_.Write(static_cast<std::uint8_t>(kind));
    if (!result) {
      return std::unexpected(result.error());
    }
    result = metadata_.Write(static_cast<std::uint32_t>(count));
    if (!result) {
      return std::unexpected(result.error());
    }
    result = metadata_.Fill(bytes, std::byte{0xff});
    if (!result) {
      return std::unexpected(result.error());
    }
    const auto offset = static_cast<std::uint32_t>(start);
    std::uint32_t child = offset;
    if (parent_link != kViewIndexRootPosition) {
      child -= parent_link;
    }
    result = metadata_.Patch(parent_link, child);
    if (!result) {
      return std::unexpected(result.error());
    }
    ++count_;
    return ViewIndexRows{offset, width};
  }

  Result<void> Mark(
      ViewIndexRows rows, std::size_t row, std::uint32_t member = 0) {
    return metadata_.Patch(rows.Word(row, member),
        static_cast<std::uint32_t>(payload_.position()));
  }

  Result<void> WriteFence(
      ViewIndexRows rows, std::size_t group, std::uint32_t key) {
    return metadata_.Patch(rows.Word(group), key);
  }

  Result<std::size_t> Finish() {
    auto result =
        metadata_.Patch(16, static_cast<std::uint32_t>(payload_.position()));
    if (!result) {
      return std::unexpected(result.error());
    }
    result = metadata_.Patch(24, count_);
    if (!result) {
      return std::unexpected(result.error());
    }
    return metadata_.position();
  }

 private:
  Writer& payload_;
  Writer metadata_;
  std::uint32_t count_ = 0;
};

template <typename T>
struct ViewIndexEncoding;

template <typename T>
struct IndexSequence {
  static constexpr bool kEnabled = false;
  static constexpr bool kDynamic = false;
  static constexpr std::size_t kExtent = std::dynamic_extent;
};

template <typename T, typename Allocator>
struct IndexSequence<std::vector<T, Allocator>> {
  static constexpr bool kEnabled = true;
  static constexpr bool kDynamic = true;
  static constexpr std::size_t kExtent = std::dynamic_extent;
  using Element = T;
};

template <typename T, std::size_t N>
struct IndexSequence<std::array<T, N>> {
  static constexpr bool kEnabled = true;
  static constexpr bool kDynamic = false;
  static constexpr std::size_t kExtent = N;
  using Element = T;
};

template <typename T, std::size_t N>
struct IndexSequence<std::span<T, N>> {
  static constexpr bool kEnabled = true;
  static constexpr bool kDynamic = N == std::dynamic_extent;
  static constexpr std::size_t kExtent = N;
  using Element = std::remove_const_t<T>;
};

template <typename T>
struct IndexSequence<Array<T>> : IndexSequence<std::span<const T>> {};

template <typename T>
concept IndexMap = requires {
  typename T::key_type;
  typename T::mapped_type;
};

template <typename T>
constexpr bool IndexFixed() {
  if constexpr (requires { Codec<T>::kViewIndexFixed; }) {
    return Codec<T>::kViewIndexFixed;
  } else if constexpr (WireScalar<T> || std::is_enum_v<T> ||
                       std::same_as<T, Uuid> || std::same_as<T, Duration> ||
                       std::same_as<T, Timestamp>) {
    return true;
  } else if constexpr (IndexSequence<T>::kEnabled &&
                       !IndexSequence<T>::kDynamic) {
    return IndexSequence<T>::kExtent == 0 ||
           IndexFixed<typename IndexSequence<T>::Element>();
  }
  return false;
}

template <typename T>
constexpr bool HasViewIndexBlock() {
  if constexpr (IndexFixed<T>()) {
    return false;
  } else if constexpr (IndexSequence<T>::kEnabled) {
    return !IndexFixed<typename IndexSequence<T>::Element>();
  } else if constexpr (IndexMap<T>) {
    return true;
  }
  return requires { Codec<T>::kViewIndexId; };
}

template <typename Element>
constexpr ViewIndexBlockKind SequenceBlockKind() {
  if constexpr (HasViewIndexBlock<Element>()) {
    return ViewIndexBlockKind::kRecords;
  }
  return ViewIndexBlockKind::kOffsets;
}

template <typename T>
constexpr bool UsesIndexFences() {
  if constexpr (std::is_enum_v<T>) {
    return UsesIndexFences<std::underlying_type_t<T>>();
  }
  return std::same_as<T, std::uint32_t> || std::same_as<T, std::int32_t>;
}

template <typename T>
  requires(UsesIndexFences<T>())
constexpr std::uint32_t FenceKey(T key) {
  if constexpr (std::is_enum_v<T>) {
    return FenceKey(static_cast<std::underlying_type_t<T>>(key));
  } else if constexpr (std::is_signed_v<T>) {
    return static_cast<std::uint32_t>(key) ^ UINT32_C(0x80000000);
  }
  return static_cast<std::uint32_t>(key);
}

constexpr std::size_t ViewIndexFenceCount(std::size_t count) noexcept {
  return (count + kViewIndexFenceStride - 1) / kViewIndexFenceStride;
}

template <typename Key, typename Value>
inline constexpr bool kLookupStoresValue = [] {
  if constexpr (UsesIndexFences<Key>() && WireScalar<Value>) {
    return sizeof(Value) == 4;
  }
  return false;
}();

template <typename T>
struct IndexRecordFrame;

template <typename T>
struct IndexUnionFrame;

template <typename T>
struct IndexSequenceFrame;

template <typename T>
struct IndexMapFrame;

class ViewIndexTraversal {
 public:
  ViewIndexTraversal(Writer& payload,
      ViewIndexWriter& index,
      Traversal& context,
      std::span<std::byte> scratch)
      : payload(payload),
        index(index),
        context(context),
        stack(scratch, context) {
  }

  template <typename T>
  Result<void> Visit(const T& value, std::uint32_t link) {
    if constexpr (!HasViewIndexBlock<T>()) {
      return Codec<T>::Encode(payload, value, context);
    } else if constexpr (IndexMap<T>) {
      return stack.Push<IndexMapFrame<T>>(value, link, *context.arena());
    } else if constexpr (IndexSequence<T>::kEnabled) {
      return stack.Push<IndexSequenceFrame<T>>(value, link);
    } else if constexpr (requires { ViewIndexEncoding<T>::kTags; }) {
      return stack.Push<IndexUnionFrame<T>>(value, link);
    } else {
      return stack.Push<IndexRecordFrame<T>>(value, link);
    }
  }

  Writer& payload;
  ViewIndexWriter& index;
  Traversal& context;
  TraversalStack<ViewIndexTraversal> stack;
};

template <typename T>
struct IndexRecordFrame {
  static constexpr auto& kFields = ViewIndexEncoding<T>::kFields;
  static constexpr std::size_t kCount =
      std::tuple_size_v<std::remove_cvref_t<decltype(kFields)>>;
  static constexpr bool kMessage = ViewIndexEncoding<T>::kMessage;

  IndexRecordFrame(const T& value, std::uint32_t link)
      : value(value), link(link) {
  }

  Result<void> Step(
      ViewIndexTraversal& machine, TraversalStack<ViewIndexTraversal>& stack) {
    if (!rows) {
      if constexpr (kMessage) {
        start = machine.payload.position();
        auto prefix = machine.payload.Write(std::uint32_t{0});
        if (!prefix) {
          return prefix;
        }
      }
      auto block =
          machine.index.Reserve(ViewIndexBlockKind::kRecords, kCount + 1, link);
      if (!block) {
        return std::unexpected(block.error());
      }
      rows = *block;
    }
    while (next != kCount) {
      const auto row = next++;
      auto result = VisitTraversalField(kFields, row, [&](auto field) -> Result<void> {
        if constexpr (decltype(field)::kEnabled) {
          const auto& member = field.Get(value);
          if constexpr (kMessage) {
            if (!member) {
              return {};
            }
            tags[present] = field.kTag;
            offsets[present++] = static_cast<std::uint32_t>(
                machine.payload.position() - start - 4);
          }
          auto marked = machine.index.Mark(*rows, row);
          if (!marked) {
            return marked;
          }
          if constexpr (kMessage) {
            return machine.Visit(*member, rows->Word(row, 1));
          } else {
            return machine.Visit(member, rows->Word(row, 1));
          }
        }
        return {};
      });
      if (!result || !stack.IsCurrent(this)) {
        return result;
      }
    }
    auto result = machine.index.Mark(*rows, next);
    if (!result) {
      return result;
    }
    if constexpr (kMessage) {
      result = FinishMessage(machine.payload,
          start,
          std::span(tags).first(present),
          std::span(offsets).first(present));
      if (!result) {
        return result;
      }
    }
    stack.Pop();
    return {};
  }

  const T& value;
  std::uint32_t link;
  static constexpr auto kMessageFields = [] {
    if constexpr (kMessage) {
      return kCount;
    }
    return std::size_t{0};
  }();
  std::array<std::uint8_t, kMessageFields> tags;
  std::array<std::uint32_t, kMessageFields> offsets;
  std::optional<ViewIndexRows> rows;
  std::size_t start = 0;
  std::size_t next = 0;
  std::size_t present = 0;
};

template <std::uint8_t Tag, auto Member>
struct ViewIndexField : TraversalField<Tag, Member> {
  static constexpr bool kEnabled = true;
};

struct DeprecatedViewIndexField {
  static constexpr bool kEnabled = false;
};

template <typename T>
struct IndexUnionFrame {
  static constexpr auto& kTags = ViewIndexEncoding<T>::kTags;
  static constexpr std::size_t kCount = kTags.size();

  IndexUnionFrame(const T& value, std::uint32_t link)
      : value(value), link(link) {
  }

  Result<void> Step(
      ViewIndexTraversal& machine, TraversalStack<ViewIndexTraversal>& stack) {
    if (rows) {
      auto result = machine.index.Mark(*rows, 1);
      if (!result) {
        return result;
      }
      const auto length =
          static_cast<std::uint32_t>(machine.payload.position() - start - 4);
      result = machine.payload.Patch(start, length);
      if (!result) {
        return result;
      }
      stack.Pop();
      return {};
    }
    const auto branch = value.value.index();
    if (branch > kCount) {
      return std::unexpected(Error{ErrorCode::kInvalidUnion});
    }
    start = machine.payload.position();
    auto result = machine.payload.Write(std::uint32_t{0});
    if (!result) {
      return result;
    }
    auto block = machine.index.Reserve(ViewIndexBlockKind::kRecords, 2, link);
    if (!block) {
      return std::unexpected(block.error());
    }
    rows = *block;
    if (branch == kCount) {
      const auto& unknown = std::get<kCount>(value.value);
      const auto tag = unknown.discriminator;
      if (tag == 0 || std::ranges::find(kTags, tag) != kTags.end()) {
        return std::unexpected(Error{ErrorCode::kInvalidUnion});
      }
      result = machine.context.Consume(unknown.payload.size());
      if (!result) {
        return result;
      }
      result = machine.payload.Write(tag);
      if (!result) {
        return result;
      }
      result = machine.index.Mark(*rows, 0);
      if (!result) {
        return result;
      }
      return machine.payload.WriteBytes(unknown.payload);
    }
    result = machine.payload.Write(kTags[branch]);
    if (!result) {
      return result;
    }
    result = machine.index.Mark(*rows, 0);
    if (!result) {
      return result;
    }
    return DispatchTraversalIndex<kCount>(branch, [&](auto position) {
      return machine.Visit(
          std::get<decltype(position)::value>(value.value), rows->Word(0, 1));
    });
  }

  const T& value;
  std::uint32_t link;
  std::optional<ViewIndexRows> rows;
  std::size_t start = 0;
};

template <typename T>
struct IndexSequenceFrame {
  using Element = typename IndexSequence<T>::Element;

  IndexSequenceFrame(const T& value, std::uint32_t link)
      : value(value), link(link) {
  }

  Result<void> Step(
      ViewIndexTraversal& machine, TraversalStack<ViewIndexTraversal>& stack) {
    if (!rows) {
      if (value.size() >= kNoViewIndexBlock) {
        return std::unexpected(Error{ErrorCode::kOverflow});
      }
      auto result = machine.context.Consume(value.size());
      if (!result) {
        return result;
      }
      if constexpr (IndexSequence<T>::kDynamic) {
        result =
            machine.payload.Write(static_cast<std::uint32_t>(value.size()));
        if (!result) {
          return result;
        }
      }
      auto block = machine.index.Reserve(
          SequenceBlockKind<Element>(), value.size() + 1, link);
      if (!block) {
        return std::unexpected(block.error());
      }
      rows = *block;
    }
    while (next != value.size()) {
      const auto row = next++;
      auto result = machine.index.Mark(*rows, row);
      if (!result) {
        return result;
      }
      if constexpr (HasViewIndexBlock<Element>()) {
        return machine.Visit(value[row], rows->Word(row, 1));
      }
      result = machine.Visit(value[row], kNoViewIndexBlock);
      if (!result) {
        return result;
      }
    }
    auto result = machine.index.Mark(*rows, next);
    if (result) {
      stack.Pop();
    }
    return result;
  }

  const T& value;
  std::uint32_t link;
  std::optional<ViewIndexRows> rows;
  std::size_t next = 0;
};

template <typename T>
struct IndexMapFrame {
  using Key = typename T::key_type;
  using Value = typename T::mapped_type;
  using SortKey =
      std::conditional_t<std::is_convertible_v<const Key&, std::string_view>,
          std::string_view,
          Key>;
  static constexpr bool kFences = UsesIndexFences<Key>() && IndexFixed<Value>();
  static constexpr bool kLeaves = !HasViewIndexBlock<Value>();
  static constexpr bool kPacked = kLookupStoresValue<Key, Value>;

  struct Entry {
    SortKey key;
    std::conditional_t<kPacked, Value, const Value*> value;
  };

  IndexMapFrame(const T& value, std::uint32_t link, Arena& arena)
      : value(value), link(link), arena(arena) {
  }

  Result<void> Step(
      ViewIndexTraversal& machine, TraversalStack<ViewIndexTraversal>& stack) {
    if (!rows) {
      const auto count = value.size();
      if (count >= kNoViewIndexBlock) {
        return std::unexpected(Error{ErrorCode::kOverflow});
      }
      auto result = machine.context.Consume(count);
      if (!result) {
        return result;
      }
      result = machine.payload.Write(static_cast<std::uint32_t>(count));
      if (!result) {
        return result;
      }
      auto kind = ViewIndexBlockKind::kMapEntries;
      auto slots = count + 1;
      if constexpr (kFences) {
        kind = ViewIndexBlockKind::kFences;
        slots = ViewIndexFenceCount(count);
      } else if constexpr (kLeaves) {
        kind = ViewIndexBlockKind::kOffsets;
      }
      auto block = machine.index.Reserve(kind, slots, link);
      if (!block) {
        return std::unexpected(block.error());
      }
      rows = *block;
      if (count <= local.size()) {
        order = std::span(local).first(count);
      } else {
        workspace.emplace(arena);
        auto entries = arena.Allocate<Entry>(count);
        if (!entries) {
          return std::unexpected(Error{ErrorCode::kScratchTooSmall});
        }
        order = *entries;
      }
      auto entry = order.begin();
      for (const auto& [key, element] : value) {
        if constexpr (kPacked) {
          *entry++ = Entry{SortKey(key), element};
        } else {
          *entry++ = Entry{SortKey(key), std::addressof(element)};
        }
      }
      const auto less = [](const Entry& a, const Entry& b) {
        return a.key < b.key;
      };
      if (!std::ranges::is_sorted(order, less)) {
        if constexpr (kFences) {
          const auto descending = [&](const Entry& a, const Entry& b) {
            return less(b, a);
          };
          if (std::ranges::is_sorted(order, descending)) {
            std::ranges::reverse(order);
          } else if (order.size() >= kRadix) {
            SortIntegerEntries();
          } else {
            std::ranges::sort(order, less);
          }
        } else {
          std::ranges::sort(order, less);
        }
      }
    }
    if constexpr (kFences) {
      for (std::size_t row = 0; row < order.size(); ++row) {
        const auto& entry = order[row];
        if (row % kViewIndexFenceStride == 0) {
          auto fence = machine.index.WriteFence(
              *rows, row / kViewIndexFenceStride, FenceKey(entry.key));
          if (!fence) {
            return fence;
          }
        }
        if constexpr (!kPacked) {
          auto result = Codec<SortKey>::Encode(
              machine.payload, entry.key, machine.context);
          if (!result) {
            return result;
          }
          result = Codec<Value>::Encode(
              machine.payload, *entry.value, machine.context);
          if (!result) {
            return result;
          }
        }
      }
      if constexpr (kPacked) {
        static_assert(sizeof(Entry) == 8 && offsetof(Entry, value) == 4);
        auto result = machine.payload.WriteBytes(std::as_bytes(order));
        if (!result) {
          return result;
        }
      }
      stack.Pop();
      return {};
    } else {
      while (next != value.size()) {
        const auto row = next++;
        auto result = machine.index.Mark(*rows, row);
        if (!result) {
          return result;
        }
        result = Codec<SortKey>::Encode(
            machine.payload, order[row].key, machine.context);
        if (!result) {
          return result;
        }
        if constexpr (!kLeaves) {
          result = machine.index.Mark(*rows, row, 1);
          if (!result) {
            return result;
          }
          return machine.Visit(*order[row].value, rows->Word(row, 2));
        }
        result = machine.Visit(*order[row].value, kNoViewIndexBlock);
        if (!result) {
          return result;
        }
      }
      auto result = machine.index.Mark(*rows, next);
      if (result) {
        stack.Pop();
      }
      return result;
    }
  }

  static constexpr std::size_t kRadix = 256;

  void SortIntegerEntries() requires(kFences) {
    ArenaCheckpoint checkpoint(arena);
    auto scratch = arena.Allocate<Entry>(order.size());
    if (!scratch) {
      std::ranges::sort(order, [](const Entry& a, const Entry& b) {
        return a.key < b.key;
      });
      return;
    }
    std::array<std::array<std::uint32_t, kRadix>, 4> buckets{};
    for (const auto& entry : order) {
      auto key = FenceKey(entry.key);
      for (auto& pass : buckets) {
        ++pass[key & (kRadix - 1)];
        key >>= 8;
      }
    }
    auto source = order;
    auto target = *scratch;
    for (std::size_t pass = 0; pass < buckets.size(); ++pass) {
      auto& offsets = buckets[pass];
      if (std::ranges::find(offsets, order.size()) != offsets.end()) {
        continue;
      }
      std::uint32_t end = 0;
      for (auto& offset : offsets) {
        end += std::exchange(offset, end);
      }
      const auto shift = pass * 8;
      for (const auto& entry : source) {
        const auto digit = (FenceKey(entry.key) >> shift) & (kRadix - 1);
        target[offsets[digit]++] = entry;
      }
      std::swap(source, target);
    }
    if (source.data() != order.data()) {
      std::ranges::copy(source, order.begin());
    }
  }

  const T& value;
  std::uint32_t link;
  Arena& arena;
  std::array<Entry, 8> local;
  std::optional<ArenaCheckpoint> workspace;
  std::span<Entry> order;
  std::optional<ViewIndexRows> rows;
  std::size_t next = 0;
};

}  // namespace bebop::internal

namespace bebop {

//! Generated record types supported by the public serialization functions
template <typename T>
concept Record = requires { Codec<T>::kRecord; } && Codec<T>::kRecord;

//! Get the encoded size of a record
//! No output buffer is allocated.
template <Record T>
[[nodiscard]] Result<std::size_t> EncodedSize(
    const T& value, DecodeOptions options = {}) {
  internal::Traversal context(options);
  auto size = Codec<T>::Size(value, context);
  if (!size) {
    return std::unexpected(size.error());
  }
  if (*size > options.max_bytes) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }
  return size;
}

//! Encode a record into caller-owned storage
//! @return Bytes written, or an error; failure may leave partial output
//!
//! The destination must not overlap storage borrowed by value.
template <Record T>
[[nodiscard]] Result<std::size_t> EncodeTo(const T& value,
    std::span<std::byte> destination,
    DecodeOptions options = {}) {
  const std::size_t capacity = std::min(destination.size(), options.max_bytes);
  Writer writer(destination.first(capacity));
  internal::Traversal context(options);

  auto result = Codec<T>::Encode(writer, value, context);
  if (!result) {
    return std::unexpected(result.error());
  }
  return writer.position();
}

//! Caller-owned storage for the optional view index
struct IndexOutput {
  explicit IndexOutput(std::span<std::byte> bytes, Arena* scratch = nullptr)
      noexcept : bytes(bytes), scratch(scratch) {
  }

  std::span<std::byte> bytes;
  //! Optional workspace for ordering map entries. Reused after each call.
  Arena* scratch;
};

struct IndexedSize {
  std::size_t payload;
  std::size_t index;
};

enum class ViewIndexValidation {
  kChecked,
  kTrusted,
};

class MapLookupStorage;

//! Index bytes for the exact immutable payload supplied to ParseView
//! Use kTrusted for pairs produced by EncodeTo and retained unchanged.
struct IndexInput {
  explicit IndexInput(internal::BorrowedBytes bytes,
      ViewIndexValidation validation = ViewIndexValidation::kChecked) noexcept
      : validation(validation), bytes_(bytes.bytes), has_index_(true) {
  }

  explicit IndexInput(MapLookupStorage& storage) noexcept
      : validation(ViewIndexValidation::kChecked),
        map_lookup(&storage),
        has_index_(false) {
  }

  [[nodiscard]] std::span<const std::byte> bytes() const noexcept {
    return bytes_;
  }

  [[nodiscard]] bool has_index() const noexcept {
    return has_index_;
  }

  ViewIndexValidation validation;
  //! Build hash lookups for all maps while opening the view.
  MapLookupStorage* map_lookup = nullptr;

 private:
  std::span<const std::byte> bytes_;
  bool has_index_;
};

//! Encode a record and its view index in one pass
//! Both destinations and scratch storage must be disjoint.
//! Failure may leave partial output.
template <Record T>
  requires requires { Codec<T>::kViewIndexId; }
[[nodiscard]] Result<IndexedSize> EncodeTo(const T& value,
    std::span<std::byte> destination,
    IndexOutput output,
    DecodeOptions options = {}) {
  if (!destination.empty() && !output.bytes.empty()) {
    const std::less<const std::byte*> less;
    if (less(destination.data(), output.bytes.data() + output.bytes.size()) &&
        less(output.bytes.data(), destination.data() + destination.size())) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage});
    }
  }
  const std::size_t capacity = std::min({destination.size(),
      options.max_bytes,
      static_cast<std::size_t>(internal::kNoViewIndexBlock) - 1});
  Writer writer(destination.first(capacity));
  internal::ViewIndexWriter index(writer, output.bytes);
  auto begin = index.Begin(Codec<T>::kViewIndexId);
  if (!begin) {
    return std::unexpected(begin.error());
  }
  auto encode = [&](Arena& workspace) -> Result<IndexedSize> {
    internal::Traversal context(options, &workspace);
    auto result = internal::WithTraversalStorage(
        context, [&](std::span<std::byte> scratch) -> Result<void> {
          internal::ViewIndexTraversal machine(writer, index, context, scratch);
          auto root = machine.Visit(value, internal::kViewIndexRootPosition);
          if (!root) {
            return root;
          }
          return machine.stack.Run(machine);
        });
    if (!result) {
      return std::unexpected(result.error());
    }
    auto size = index.Finish();
    if (!size) {
      return std::unexpected(size.error());
    }
    return IndexedSize{writer.position(), *size};
  };
  if (output.scratch != nullptr) {
    return encode(*output.scratch);
  }
  std::array<std::byte, 8192> memory;
  Arena workspace(memory);
  return encode(workspace);
}

//! Encode a record using the supplied byte allocator
//! Input ranges must remain unchanged between sizing and encoding.
template <Record T, typename Allocator = std::allocator<std::byte>>
  requires std::is_same_v<typename Allocator::value_type, std::byte>
[[nodiscard]] Result<std::vector<std::byte, Allocator>> Encode(const T& value,
    const Allocator& allocator = {},
    DecodeOptions options = {}) {
  auto size = EncodedSize(value, options);
  if (!size) {
    return std::unexpected(size.error());
  }

  std::vector<std::byte, Allocator> bytes(*size, std::byte{0}, allocator);
  auto written = EncodeTo(value, bytes, options);
  if (!written) {
    return std::unexpected(written.error());
  }
  if (*written != bytes.size()) {
    return std::unexpected(Error{ErrorCode::kInvalidMessage, *written});
  }
  return bytes;
}

//! Encode a record using a memory resource
//! The resource must outlive the returned buffer.
template <Record T>
[[nodiscard]] Result<std::pmr::vector<std::byte>> Encode(const T& value,
    std::pmr::memory_resource& resource,
    DecodeOptions options = {}) {
  const std::pmr::polymorphic_allocator<std::byte> allocator(&resource);
  return Encode(value, allocator, options);
}

//! Decode one complete record using a fixed arena. Failed decodes rewind it.
//! The source, arena, and workspace must be disjoint.
//! Keep the source and arena alive while using the record.
template <Record T>
  requires requires(Reader& reader, T& value, internal::Traversal& context) {
    Codec<T>::Decode(reader, value, context);
  }
[[nodiscard]] Result<T> Decode(internal::BorrowedBytes packet,
    Arena& arena,
    DecodeOptions options = {}) {
  static_assert(std::is_trivially_destructible_v<T>);
  const auto source = packet.bytes;
  if (source.size() > options.max_bytes) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }
  internal::ArenaCheckpoint checkpoint(arena);
  Reader reader(source);
  internal::Traversal context(options, &arena);
  T value{};
  auto result = Codec<T>::Decode(reader, value, context);
  if (!result) {
    return std::unexpected(result.error());
  }
  if (reader.remaining() != 0) {
    return std::unexpected(
        Error{ErrorCode::kTrailingData, reader.absolute_position()});
  }
  checkpoint.Commit();
  return value;
}

class IndexBuffer;

}  // namespace bebop

namespace bebop::internal {

template <typename T>
struct ViewTraits;

template <typename T>
struct IndexTraits;

template <typename T>
struct IndexRecordFields;

inline constexpr std::size_t kNoIndex = std::numeric_limits<std::size_t>::max();
inline constexpr std::size_t kLocalIndexHeaderWords = 3;
inline constexpr std::size_t kLocalIndex = 0;
inline constexpr std::size_t kLocalArenaNode = 2;
inline constexpr std::size_t kLocalArenaMapLookup = 3;

static_assert(sizeof(std::size_t) >= sizeof(const void*));

class LookupArena {
 public:
  LookupArena() noexcept : current_(std::in_place, std::span<std::byte>{}) {
  }

  explicit LookupArena(std::span<std::byte> workspace) noexcept
      : fixed_(true), current_(std::in_place, workspace) {
  }

  LookupArena(const LookupArena&) = delete;
  LookupArena& operator=(const LookupArena&) = delete;

  ~LookupArena() noexcept {
    Chunk* chunk = head_;
    while (chunk != nullptr) {
      Chunk* next = chunk->next;
      ::operator delete(chunk);
      chunk = next;
    }
  }

  void Reset() noexcept {
    if (fixed_) {
      current_->Reset();
      return;
    }
    active_ = head_;
    if (active_ != nullptr) {
      current_.emplace(active_->Bytes());
    } else {
      current_.emplace(std::span<std::byte>{});
    }
  }

  [[nodiscard]] Result<void*> Allocate(
      std::size_t size, std::size_t alignment) noexcept {
    if (size == 0) {
      return nullptr;
    }
    auto result = current_->Allocate(size, alignment);
    if (result) {
      return result;
    }
    if (result.error().code != ErrorCode::kBufferTooSmall) {
      return result;
    }
    if (fixed_) {
      return std::unexpected(Error{ErrorCode::kScratchTooSmall});
    }
    return AllocateFromChunks(size, alignment);
  }

  template <typename T>
    requires(std::is_trivially_destructible_v<T> &&
             std::is_nothrow_default_constructible_v<T>)
  [[nodiscard]] Result<std::span<T>> AllocateArray(std::size_t count) noexcept {
    if (count == 0) {
      return std::span<T>{};
    }
    if (count > std::numeric_limits<std::size_t>::max() / sizeof(T)) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    auto memory = Allocate(count * sizeof(T), alignof(T));
    if (!memory) {
      return std::unexpected(memory.error());
    }
    return std::span<T>(::new (*memory) T[count], count);
  }

  template <typename T, typename... Args>
    requires(std::is_trivially_destructible_v<T> &&
             std::is_nothrow_constructible_v<T, Args...>)
  [[nodiscard]] Result<T*> Emplace(Args&&... args) noexcept {
    auto memory = Allocate(sizeof(T), alignof(T));
    if (!memory) {
      return std::unexpected(memory.error());
    }
    return std::construct_at(
        static_cast<T*>(*memory), std::forward<Args>(args)...);
  }

 private:
  struct Chunk {
    Chunk* next = nullptr;
    std::byte* data = nullptr;
    std::size_t capacity = 0;

    std::span<std::byte> Bytes() const noexcept {
      return {data, capacity};
    }
  };

  Result<void*> AllocateFromChunks(
      std::size_t size, std::size_t alignment) noexcept {
    while (active_ != nullptr && active_->next != nullptr) {
      active_ = active_->next;
      current_.emplace(active_->Bytes());
      auto reused = current_->Allocate(size, alignment);
      if (reused) {
        return reused;
      }
    }
    constexpr auto kMaxSize = std::numeric_limits<std::size_t>::max();
    if (alignment - 1 > kMaxSize - size) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    const std::size_t needed = size + (alignment - 1);
    const std::size_t chunk_cap =
        std::max<std::size_t>({needed, next_chunk_size_, 4096});
    if (chunk_cap > kMaxSize - sizeof(Chunk)) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    void* raw = ::operator new(sizeof(Chunk) + chunk_cap, std::nothrow);
    if (raw == nullptr) {
      return std::unexpected(Error{ErrorCode::kScratchTooSmall});
    }
    auto* chunk = std::construct_at(static_cast<Chunk*>(raw),
        Chunk{
            .next = nullptr,
            .data = static_cast<std::byte*>(raw) + sizeof(Chunk),
            .capacity = chunk_cap,
        });
    if (active_ != nullptr) {
      chunk->next = active_->next;
      active_->next = chunk;
    } else {
      head_ = chunk;
    }
    active_ = chunk;
    if (next_chunk_size_ <= kMaxSize / 2) {
      next_chunk_size_ =
          std::max<std::size_t>(chunk_cap, next_chunk_size_ * 2);
    }
    current_.emplace(active_->Bytes());
    auto result = current_->Allocate(size, alignment);
    if (!result) {
      return std::unexpected(Error{ErrorCode::kScratchTooSmall});
    }
    return result;
  }

  bool fixed_ = false;
  std::optional<Arena> current_;
  Chunk* head_ = nullptr;
  Chunk* active_ = nullptr;
  std::size_t next_chunk_size_ = 4096;
};

struct PreparedIndex;

struct PreparedBlock {
  static constexpr std::uint32_t kMarker = 4;
  std::uint32_t marker = kMarker;
  bool has_high_children = false;
  const std::byte* bytes = nullptr;
  const PreparedIndex* index = nullptr;
  const void* lookup = nullptr;
  std::uint64_t child_mask = 0;
};

static_assert(std::is_standard_layout_v<PreparedBlock>);
static_assert(std::is_trivially_destructible_v<PreparedBlock>);
static_assert(offsetof(PreparedBlock, marker) == 0);

struct PreparedIndex {
  void Reset() noexcept {
    slots_ = {};
    count_ = 0;
  }

  std::size_t size() const noexcept {
    return count_;
  }

  bool empty() const noexcept {
    return count_ == 0;
  }

  Result<void> Insert(LookupArena& arena, const PreparedBlock& block) noexcept {
    if (slots_.empty() || count_ * 2 >= slots_.size()) {
      auto grown = Grow(arena);
      if (!grown) {
        return grown;
      }
    }
    InsertRaw(slots_, block);
    ++count_;
    return {};
  }

  const PreparedBlock* Find(const std::byte* bytes) const noexcept {
    if (slots_.empty() || bytes == nullptr) {
      return nullptr;
    }
    const auto mask = slots_.size() - 1;
    auto slot = Bucket(bytes, mask);
    for (;;) {
      const auto& entry = slots_[slot];
      if (entry.bytes == nullptr) {
        return nullptr;
      }
      if (entry.bytes == bytes) {
        return &entry;
      }
      slot = (slot + 1) & mask;
    }
  }

 private:
  static std::size_t Bucket(const std::byte* bytes, std::size_t mask) noexcept {
    auto hash =
        static_cast<std::uint64_t>(reinterpret_cast<std::uintptr_t>(bytes));
    hash = (hash ^ (hash >> 32)) * UINT64_C(0x9e3779b97f4a7c15);
    return static_cast<std::size_t>(hash ^ (hash >> 32)) & mask;
  }

  static void InsertRaw(
      std::span<PreparedBlock> table, const PreparedBlock& block) noexcept {
    const auto mask = table.size() - 1;
    auto slot = Bucket(block.bytes, mask);
    while (table[slot].bytes != nullptr) {
      slot = (slot + 1) & mask;
    }
    table[slot] = block;
  }

  Result<void> Grow(LookupArena& arena) noexcept {
    constexpr auto kMaxSize = std::numeric_limits<std::size_t>::max();
    std::size_t capacity = 8;
    if (!slots_.empty()) {
      if (slots_.size() > kMaxSize / 2) {
        return std::unexpected(Error{ErrorCode::kOverflow});
      }
      capacity = slots_.size() * 2;
    }
    auto next = arena.AllocateArray<PreparedBlock>(capacity);
    if (!next) {
      return std::unexpected(next.error());
    }
    for (const auto& entry : slots_) {
      if (entry.bytes != nullptr) {
        InsertRaw(*next, entry);
      }
    }
    slots_ = *next;
    return {};
  }

  std::span<PreparedBlock> slots_;
  std::size_t count_ = 0;
};

template <typename Key>
class MapLookup {
 public:
  static_assert(std::is_trivially_destructible_v<Key>);

  struct Slot {
    Key key{};
    std::uint32_t row_plus_one = 0;
  };

  Result<void> Reserve(LookupArena& arena, std::size_t count) noexcept {
    if (count == 0) {
      return {};
    }
    constexpr auto kMaxSize = std::numeric_limits<std::size_t>::max();
    if (count > std::bit_floor(kMaxSize / sizeof(Slot)) / 2) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    const auto capacity = std::bit_ceil(count * 2);
    auto allocated = arena.AllocateArray<Slot>(capacity);
    if (!allocated) {
      return std::unexpected(allocated.error());
    }
    slots_ = *allocated;
    mask_ = capacity - 1;
    return {};
  }

  bool Insert(const Key& key, std::uint32_t row) noexcept {
    if (slots_.empty() || row == std::numeric_limits<std::uint32_t>::max()) {
      return false;
    }
    auto slot = Bucket(key);
    for (;;) {
      auto& entry = slots_[slot];
      if (entry.row_plus_one == 0) {
        entry.key = key;
        entry.row_plus_one = row + 1;
        return true;
      }
      if (entry.key == key) {
        return false;
      }
      slot = (slot + 1) & mask_;
    }
  }

  std::optional<std::uint32_t> Find(const Key& key) const noexcept {
    if (slots_.empty()) {
      return std::nullopt;
    }
    auto slot = Bucket(key);
    for (;;) {
      const auto& entry = slots_[slot];
      if (entry.row_plus_one == 0) {
        return std::nullopt;
      }
      if (entry.key == key) {
        return entry.row_plus_one - 1;
      }
      slot = (slot + 1) & mask_;
    }
  }

 private:
  std::size_t Bucket(const Key& key) const noexcept {
    std::uint64_t hash = Hash<Key>{}(key);
    hash = (hash ^ (hash >> 32)) * UINT64_C(0x9e3779b97f4a7c15);
    return static_cast<std::size_t>(hash ^ (hash >> 32)) & mask_;
  }

  std::span<Slot> slots_;
  std::size_t mask_ = 0;
};

template <typename Key>
  requires(UsesIndexFences<Key>())
class MapLookup<Key> {
 public:
  Result<void> Reserve(LookupArena& arena, std::size_t count) noexcept {
    if (count == 0) {
      return {};
    }
    constexpr auto kMaxSize = std::numeric_limits<std::size_t>::max();
    if (count > std::bit_floor(kMaxSize / sizeof(std::uint64_t)) / 2) {
      return std::unexpected(Error{ErrorCode::kOverflow});
    }
    const auto capacity = std::bit_ceil(std::max(count, kGroupSize / 2) * 2);
    auto allocated = arena.AllocateArray<std::uint64_t>(capacity);
    if (!allocated) {
      return std::unexpected(allocated.error());
    }
    std::memset(allocated->data(), 0, allocated->size_bytes());
    slots_ = *allocated;
    mask_ = capacity - 1;
    shift_ = 64 - std::countr_zero(capacity);
    return {};
  }

  bool Insert(Key key, std::uint32_t value) noexcept {
    const auto bits = static_cast<std::uint32_t>(key);
    if (bits == 0) {
      if (zero_) {
        return false;
      }
      zero_ = value;
      return true;
    }
    auto position = Bucket(bits);
    for (;;) {
      const auto group = ReadGroup(position);
      unsigned matches = 0;
      for (unsigned offset = 0; offset < kGroupSize; ++offset) {
        const auto stored = static_cast<std::uint32_t>(group[offset]);
        matches |= static_cast<unsigned>(stored == 0 || stored == bits)
                   << offset;
      }
      if (matches != 0) {
        const auto offset = static_cast<std::size_t>(std::countr_zero(matches));
        if (group[offset] != 0) {
          return false;
        }
        slots_[position + offset] =
            (static_cast<std::uint64_t>(value) << 32) | bits;
        return true;
      }
      position = (position + kGroupSize) & mask_;
    }
  }

  std::optional<std::uint32_t> Find(Key key) const noexcept {
    const auto bits = static_cast<std::uint32_t>(key);
    if (bits == 0) {
      return zero_;
    }
    auto position = Bucket(bits);
    for (;;) {
      const auto group = ReadGroup(position);
      unsigned matches = 0;
      for (unsigned offset = 0; offset < kGroupSize; ++offset) {
        matches |= static_cast<unsigned>(
                       static_cast<std::uint32_t>(group[offset]) == bits)
                   << offset;
      }
      if (matches != 0) {
        const auto offset = static_cast<std::size_t>(std::countr_zero(matches));
        return static_cast<std::uint32_t>(group[offset] >> 32);
      }
      if (group.back() == 0) {
        return std::nullopt;
      }
      position = (position + kGroupSize) & mask_;
    }
  }

 private:
  static constexpr std::size_t kGroupSize = 4;
  using Group = std::array<std::uint64_t, kGroupSize>;

  Group ReadGroup(std::size_t position) const noexcept {
    Group group;
    std::memcpy(group.data(), slots_.data() + position, sizeof(group));
    return group;
  }

  std::size_t Bucket(std::uint32_t key) const noexcept {
    const auto position = (key * UINT64_C(0x9e3779b97f4a7c15)) >> shift_;
    return static_cast<std::size_t>(position) & ~(kGroupSize - 1);
  }

  std::span<std::uint64_t> slots_;
  std::optional<std::uint32_t> zero_;
  std::size_t mask_ = 0;
  int shift_ = 0;
};

struct PortableBlock {
  const std::byte* bytes = nullptr;

  explicit operator bool() const noexcept {
    return bytes != nullptr;
  }

  ViewIndexBlockKind Kind() const noexcept {
    return static_cast<ViewIndexBlockKind>(
        std::to_integer<std::uint8_t>(bytes[4]));
  }

  std::size_t Width() const noexcept {
    return Width(Kind());
  }

  static std::size_t Width(ViewIndexBlockKind kind) noexcept {
    if (kind == ViewIndexBlockKind::kRecords) {
      return 8;
    }
    if (kind == ViewIndexBlockKind::kMapEntries) {
      return 12;
    }
    return 4;
  }

  const std::byte* WordAddress(
      std::size_t row, std::size_t member) const noexcept {
    return bytes + kViewIndexBlockHeaderSize + row * Width() + member * 4;
  }

  std::uint32_t Word(std::size_t row, std::size_t member = 0) const noexcept {
    return LoadOffset(WordAddress(row, member), 4);
  }

  std::uint32_t ChildOffset(std::span<const std::byte> metadata,
      std::size_t row,
      std::size_t member) const noexcept {
    const auto* word = WordAddress(row, member);
    const auto delta = LoadOffset(word, 4);
    if (delta == kNoViewIndexBlock) {
      return delta;
    }
    const auto position = static_cast<std::size_t>(word - metadata.data());
    if (delta == 0 || delta >= metadata.size() - position) {
      return 0;
    }
    return static_cast<std::uint32_t>(position + delta);
  }
  std::span<const std::byte> Range(std::span<const std::byte> encoded,
      std::size_t row,
      std::optional<ViewIndexBlockKind> kind) const noexcept {
    const auto width = Width(kind.value_or(Kind()));
    const auto* words = bytes + kViewIndexBlockHeaderSize;
    const auto origin = LoadOffset(words, 4);
    const auto start = LoadOffset(words + row * width, 4);
    const auto end = LoadOffset(words + (row + 1) * width, 4);
    return encoded.subspan(start - origin, end - start);
  }

  const std::byte* Child(std::size_t row,
      std::optional<ViewIndexBlockKind> expected) const noexcept {
    const auto kind = expected.value_or(Kind());
    if (kind != ViewIndexBlockKind::kRecords &&
        kind != ViewIndexBlockKind::kMapEntries) {
      return nullptr;
    }
    const auto* word =
        bytes + kViewIndexBlockHeaderSize + (row + 1) * Width(kind) - 4;
    const auto offset = LoadOffset(word, 4);
    if (offset == kNoViewIndexBlock) {
      return nullptr;
    }
    return word + offset;
  }
};

struct ViewIndexRef {
  const void* node = nullptr;

  explicit operator bool() const noexcept {
    return node != nullptr;
  }

  bool IsPortable() const noexcept {
    return node != nullptr &&
           LoadOffset(static_cast<const std::byte*>(node), 4) >=
               PreparedBlock::kMarker;
  }

  const PreparedBlock* Prepared() const noexcept {
    if (node != nullptr && LoadOffset(static_cast<const std::byte*>(node), 4) ==
                               PreparedBlock::kMarker) {
      return static_cast<const PreparedBlock*>(node);
    }
    return nullptr;
  }

  const std::byte* Bytes() const noexcept {
    if (const auto* prepared = Prepared()) {
      return prepared->bytes;
    }
    return static_cast<const std::byte*>(node);
  }

  ViewIndexBlockKind Kind() const noexcept {
    return PortableBlock{Bytes()}.Kind();
  }

  const std::byte* WordAddress(
      std::size_t row, std::size_t member) const noexcept {
    return PortableBlock{Bytes()}.WordAddress(row, member);
  }

  std::uint32_t Word(std::size_t row, std::size_t member = 0) const noexcept {
    return PortableBlock{Bytes()}.Word(row, member);
  }

  std::span<const std::byte> Range(std::span<const std::byte> encoded,
      std::size_t row,
      std::optional<ViewIndexBlockKind> kind = std::nullopt) const noexcept {
    const auto* bytes = static_cast<const std::byte*>(node);
    const auto prefix = LoadOffset(bytes, 4);
    if (prefix >= 5) {
      return PortableBlock{bytes}.Range(encoded, row, kind);
    }
    if (prefix == PreparedBlock::kMarker) {
      const auto* prepared = static_cast<const PreparedBlock*>(node);
      return PortableBlock{prepared->bytes}.Range(encoded, row, kind);
    }
    const auto* words = static_cast<const std::size_t*>(node);
    const auto* offsets = words + kLocalIndexHeaderWords;
    return encoded.subspan(
        offsets[row] - offsets[0], offsets[row + 1] - offsets[row]);
  }

#if __has_cpp_attribute(gnu::always_inline)
  [[gnu::always_inline]]
#endif
  ViewIndexRef Child(std::size_t row,
      std::size_t portable_row,
      std::optional<ViewIndexBlockKind> kind = std::nullopt) const noexcept {
    if (node == nullptr) {
      return {};
    }
    const auto* bytes = static_cast<const std::byte*>(node);
    const auto prefix = LoadOffset(bytes, 4);
    if (prefix >= 5) {
      return {PortableBlock{bytes}.Child(portable_row, kind)};
    }
    if (prefix == PreparedBlock::kMarker) {
      const auto* prepared = static_cast<const PreparedBlock*>(node);
      const auto* child =
          PortableBlock{prepared->bytes}.Child(portable_row, kind);
      if (child != nullptr) {
        const bool maybe_prepared =
            portable_row < 64
                ? ((prepared->child_mask &
                       (std::uint64_t{1} << portable_row)) != 0)
                : prepared->has_high_children;
        if (maybe_prepared) {
          if (const auto* indexed = prepared->index->Find(child)) {
            return {indexed};
          }
        }
      }
      return {child};
    }
    const auto* words = static_cast<const std::size_t*>(node);
    if (words[1] == kNoIndex) {
      return {};
    }
    const auto link = words[words[1] + row];
    if (link == kNoIndex) {
      return {};
    }
    if (words[0] >= kLocalArenaNode) {
      return {reinterpret_cast<const void*>(link)};
    }
    return {words + link};
  }

  ViewIndexRef Child(std::size_t row) const noexcept {
    return Child(row, row);
  }

#if __has_cpp_attribute(gnu::always_inline)
  [[gnu::always_inline]]
#endif
  std::pair<std::span<const std::byte>, ViewIndexRef> Entry(
      std::span<const std::byte> encoded,
      std::size_t row,
      std::optional<ViewIndexBlockKind> kind = std::nullopt) const noexcept {
    const auto* bytes = static_cast<const std::byte*>(node);
    if (LoadOffset(bytes, 4) >= 5) {
      const auto block = PortableBlock{bytes};
      return {block.Range(encoded, row, kind), {block.Child(row, kind)}};
    }
    return {Range(encoded, row, kind), Child(row, row, kind)};
  }

  std::span<const std::size_t> Order(std::size_t count) const noexcept {
    if (count == 0) {
      return {};
    }
    const auto* words = static_cast<const std::size_t*>(node);
    if (words[2] == kNoIndex) {
      return {};
    }
    return {words + words[2], count};
  }

  template <typename Key>
  const MapLookup<Key>* LocalLookup() const noexcept {
    const auto* words = static_cast<const std::size_t*>(node);
    if (words[0] != kLocalArenaMapLookup) {
      return nullptr;
    }
    return reinterpret_cast<const MapLookup<Key>*>(words[2]);
  }
};

template <typename T>
typename ViewTraits<T>::Type MakeView(
    std::span<const std::byte> encoded, ViewIndexRef index = {}) noexcept;

class IndexTraversal;
template <bool PrepareMaps>
class IndexValidation;

template <typename Callback>
Result<ViewIndexRef> BuildViewIndex(IndexBuffer& buffer,
    std::span<const std::byte> encoded,
    DecodeOptions options,
    Callback&& start) noexcept;

template <typename T, std::size_t N>
struct SequenceIndexTraits;

template <typename T, std::size_t N>
struct SequenceViewTraits;

template <typename Key, typename Value>
struct MapViewTraits;

template <typename Key, typename Value>
struct MapIndexTraits;

inline void AdvanceTrusted(Reader& reader, std::size_t size) noexcept {
  if (!reader.ReadBytes(size)) {
    std::unreachable();
  }
}

template <typename T>
constexpr std::size_t ViewFixedDepth() noexcept {
  if constexpr (requires { ViewTraits<T>::kFixedDepth; }) {
    return ViewTraits<T>::kFixedDepth;
  } else {
    return 0;
  }
}

template <typename T>
constexpr std::size_t ViewFixedElements() noexcept {
  if constexpr (requires { ViewTraits<T>::kFixedElements; }) {
    return ViewTraits<T>::kFixedElements;
  } else {
    return 0;
  }
}

template <typename T, auto ReadValue, std::size_t Size, bool Trivial>
struct ValueViewTraits {
  using Type = T;
  static constexpr bool kFixed = true;
  static constexpr std::size_t kFixedSize = Size;
  static constexpr std::size_t kMinSize = Size;
  static constexpr bool kTrivial = Trivial;
  static constexpr std::size_t kFixedDepth = 0;
  static constexpr std::size_t kFixedElements = 0;

  static Result<Type> Read(Reader& reader, Traversal&) noexcept {
    return std::invoke(ReadValue, reader);
  }

  static Type ReadTrusted(Reader& reader) noexcept {
    auto value = std::invoke(ReadValue, reader);
    if (!value) {
      std::unreachable();
    }
    return *value;
  }

  static Type FromValidated(std::span<const std::byte> encoded) noexcept {
    Reader reader(encoded);
    return ReadTrusted(reader);
  }

  static void SkipTrusted(Reader& reader) noexcept {
    AdvanceTrusted(reader, kFixedSize);
  }
};

template <WireScalar T>
struct ViewTraits<T> : ValueViewTraits<T, &Reader::Read<T>, sizeof(T), true> {};

struct StringViewTraits {
  using Type = std::string_view;
  static constexpr bool kFixed = false;
  static constexpr std::size_t kFixedSize = 0;
  static constexpr std::size_t kMinSize = 5;
  static constexpr bool kTrivial = false;
  static constexpr std::size_t kFixedDepth = 0;
  static constexpr std::size_t kFixedElements = 0;

  static Result<Type> Read(Reader& reader, Traversal&) noexcept {
    return reader.ReadString();
  }

  static Type ReadTrusted(Reader& reader) noexcept {
    auto value = reader.ReadString();
    if (!value) {
      std::unreachable();
    }
    return *value;
  }

  static Type FromValidated(std::span<const std::byte> encoded) noexcept {
    Reader reader(encoded);
    return ReadTrusted(reader);
  }

  static void SkipTrusted(Reader& reader) noexcept {
    const auto length = ViewTraits<std::uint32_t>::ReadTrusted(reader);
    AdvanceTrusted(reader, static_cast<std::size_t>(length) + 1);
  }
};

template <>
struct ViewTraits<std::string_view> : StringViewTraits {};

template <typename Traits, typename Allocator>
struct ViewTraits<std::basic_string<char, Traits, Allocator>>
    : StringViewTraits {};

template <>
struct ViewTraits<Uuid> : ValueViewTraits<Uuid, &Reader::ReadUuid, 16, true> {};

template <>
struct ViewTraits<Timestamp>
    : ValueViewTraits<Timestamp, &Reader::ReadTimestamp, 16, true> {};

template <>
struct ViewTraits<Duration>
    : ValueViewTraits<Duration, &Reader::ReadDuration, 12, true> {};

template <typename T>
[[nodiscard]] Result<void> ValidateMessageField(const MessageIndex& index,
    std::size_t start,
    std::uint8_t tag,
    Traversal& context) noexcept {
  auto field_bytes = index.Field(tag);
  if (!field_bytes) {
    return {};
  }
  Reader field_reader(*field_bytes,
      start + static_cast<std::size_t>(
                  field_bytes->data() - index.encoded().data()));
  auto field = ViewTraits<T>::Read(field_reader, context);
  if (!field) {
    return std::unexpected(field.error());
  }
  if (field_reader.remaining() != 0) {
    return std::unexpected(
        Error{ErrorCode::kTrailingData, field_reader.absolute_position()});
  }
  return {};
}

template <typename Traits>
class ViewIterator {
 public:
  using value_type = typename Traits::Type;
  using difference_type = std::ptrdiff_t;
  using iterator_concept = std::input_iterator_tag;

  ViewIterator() = default;

  ViewIterator(std::span<const std::byte> bytes,
      std::size_t count,
      ViewIndexRef index = {}) noexcept
      : reader_(bytes), remaining_(count), count_(count), index_(index) {
    ReadNext();
  }

  value_type operator*() const noexcept {
    return *current_;
  }

  ViewIterator& operator++() noexcept {
    --remaining_;
    ReadNext();
    return *this;
  }

  void operator++(int) noexcept {
    ++*this;
  }

  friend bool operator==(
      const ViewIterator& iterator, std::default_sentinel_t) noexcept {
    return iterator.remaining_ == 0;
  }

 private:
  void ReadNext() noexcept {
    if (remaining_ != 0) {
      if (index_) {
        const auto position = count_ - remaining_;
        const auto [bytes, child] =
            index_.Entry(reader_.remaining_bytes(), position);
        current_ = Traits::FromIndex(bytes, child);
      } else {
        current_ = Traits::ReadTrusted(reader_);
      }
    } else {
      current_.reset();
    }
  }

  Reader reader_{std::span<const std::byte>{}};
  std::size_t remaining_ = 0;
  std::size_t count_ = 0;
  ViewIndexRef index_;
  std::optional<value_type> current_;
};

template <typename T>
struct ArrayElementViewTraits : ViewTraits<T> {
  static typename ViewTraits<T>::Type FromIndex(
      std::span<const std::byte> bytes, ViewIndexRef index) noexcept {
    return MakeView<T>(bytes, index);
  }
};

}  // namespace bebop::internal

namespace bebop {

//! Validated array elements borrowed from encoded bytes
//! The bytes must remain alive and unchanged while the view is used.
template <typename T>
class ArrayView {
 public:
  using value_type = typename internal::ViewTraits<T>::Type;

  using Iterator = internal::ViewIterator<internal::ArrayElementViewTraits<T>>;

  std::size_t size() const noexcept {
    return count_;
  }

  bool empty() const noexcept {
    return count_ == 0;
  }

  Iterator begin() const noexcept {
    if (index_) {
      return Iterator(Elements(), count_, index_);
    }
    return Iterator(Elements(), count_);
  }

  std::default_sentinel_t end() const noexcept {
    return {};
  }

  //! Read an element, returning no value when the index is out of range
  //! Fixed-width and indexed access is direct; otherwise preceding elements
  //! are scanned.
#if __has_cpp_attribute(gnu::always_inline)
  [[gnu::always_inline]]
#endif
  std::optional<value_type> At(std::size_t index) const noexcept {
    if (index >= count_) {
      return std::nullopt;
    }
    if constexpr (internal::ViewTraits<T>::kFixed) {
      constexpr auto size = internal::ViewTraits<T>::kFixedSize;
      if constexpr (size == 0) {
        return internal::ViewTraits<T>::FromValidated({});
      } else {
        Reader reader(Elements().subspan(index * size, size));
        return internal::ViewTraits<T>::ReadTrusted(reader);
      }
    }
    if (index_) {
      constexpr auto kind = internal::SequenceBlockKind<T>();
      const auto [bytes, child] = index_.Entry(Elements(), index, kind);
      return internal::MakeView<T>(bytes, child);
    }
    Reader reader(Elements());
    for (std::size_t preceding = 0; preceding < index; ++preceding) {
      internal::ViewTraits<T>::SkipTrusted(reader);
    }
    return internal::ViewTraits<T>::ReadTrusted(reader);
  }

  //! Index this array and its nested variable-size values in caller-owned
  //! storage Keep the storage and encoded bytes alive and unchanged with the
  //! view.
  [[nodiscard]] Result<ArrayView> Index(
      IndexBuffer& buffer, DecodeOptions options = {}) const noexcept;

  //! Borrow the complete array encoding, including its count when dynamic
  std::span<const std::byte> encoded() const noexcept {
    return encoded_;
  }

 private:
  template <typename, std::size_t>
  friend struct internal::SequenceViewTraits;

  template <typename, std::size_t>
  friend struct internal::SequenceIndexTraits;

  ArrayView(std::span<const std::byte> encoded,
      std::size_t count,
      bool dynamic) noexcept
      : encoded_(encoded), count_(count) {
    if (dynamic) {
      prefix_size_ = 4;
    }
  }

  std::span<const std::byte> Elements() const noexcept {
    return encoded_.subspan(prefix_size_);
  }

  std::span<const std::byte> encoded_;
  std::size_t count_;
  std::uint8_t prefix_size_ = 0;
  internal::ViewIndexRef index_;
};

}  // namespace bebop

namespace bebop::internal {

template <typename T, std::size_t N>
struct SequenceViewTraits {
  using Type = ArrayView<T>;
  static constexpr bool kFixed =
      N != std::dynamic_extent && (N == 0 || ViewTraits<T>::kFixed);
  static constexpr bool kTrivial =
      N != std::dynamic_extent && (N == 0 || ViewTraits<T>::kTrivial);
  static constexpr std::size_t kMinSize = [] {
    if constexpr (N == std::dynamic_extent) {
      return std::size_t{4};
    }
    return ViewTraits<T>::kMinSize * N;
  }();
  static constexpr std::size_t kFixedSize = [] {
    if constexpr (N == std::dynamic_extent) {
      return std::size_t{0};
    }
    return ViewTraits<T>::kFixedSize * N;
  }();
  static constexpr std::size_t kFixedDepth = [] {
    if constexpr (N == std::dynamic_extent) {
      return std::size_t{0};
    } else if constexpr (N == 0) {
      return std::size_t{1};
    } else if constexpr (ViewTraits<T>::kFixed) {
      return std::size_t{1} + ViewFixedDepth<T>();
    } else {
      return std::size_t{0};
    }
  }();
  static constexpr std::size_t kFixedElements = [] {
    if constexpr (N == std::dynamic_extent || N == 0) {
      return std::size_t{0};
    } else if constexpr (ViewTraits<T>::kFixed) {
      return FixedArrayElements(N, ViewFixedElements<T>());
    } else {
      return std::size_t{0};
    }
  }();

  static Result<Type> Read(Reader& reader, Traversal& context) noexcept {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    const auto encoded = reader.remaining_bytes();
    std::size_t count = N;
    if constexpr (N == std::dynamic_extent) {
      auto length = reader.Read<std::uint32_t>();
      if (!length) {
        return std::unexpected(length.error());
      }
      count = *length;
    }
    auto consumed = context.Consume(count);
    if (!consumed) {
      return std::unexpected(consumed.error());
    }
    if constexpr (ViewTraits<T>::kMinSize != 0) {
      if (count > reader.remaining() / ViewTraits<T>::kMinSize) {
        return std::unexpected(
            Error{ErrorCode::kTruncated, reader.absolute_position()});
      }
    }
    if constexpr (ViewTraits<T>::kTrivial) {
      auto fixed = AccountFixed<ViewFixedDepth<T>(), ViewFixedElements<T>()>(
          context, count);
      if (!fixed) {
        return std::unexpected(fixed.error());
      }
      if constexpr (ViewTraits<T>::kFixedSize != 0) {
        auto bytes = reader.ReadBytes(count * ViewTraits<T>::kFixedSize);
        if (!bytes) {
          return std::unexpected(bytes.error());
        }
      }
    } else {
      for (std::size_t index = 0; index < count; ++index) {
        auto value = ViewTraits<T>::Read(reader, context);
        if (!value) {
          return std::unexpected(value.error());
        }
      }
    }
    const std::size_t size = encoded.size() - reader.remaining();
    return Type(encoded.first(size), count, N == std::dynamic_extent);
  }

  static Type ReadTrusted(Reader& reader) noexcept {
    const auto encoded = reader.remaining_bytes();
    std::size_t count = N;
    if constexpr (N == std::dynamic_extent) {
      count = ViewTraits<std::uint32_t>::ReadTrusted(reader);
    }
    SkipElements(reader, count);
    const std::size_t size = encoded.size() - reader.remaining();
    return Type(encoded.first(size), count, N == std::dynamic_extent);
  }

  static Type FromValidated(std::span<const std::byte> encoded) noexcept {
    std::size_t count = N;
    if constexpr (N == std::dynamic_extent) {
      Reader reader(encoded);
      count = ViewTraits<std::uint32_t>::ReadTrusted(reader);
    }
    return Type(encoded, count, N == std::dynamic_extent);
  }

  static void SkipTrusted(Reader& reader) noexcept {
    std::size_t count = N;
    if constexpr (N == std::dynamic_extent) {
      count = ViewTraits<std::uint32_t>::ReadTrusted(reader);
    }
    SkipElements(reader, count);
  }

 private:
  static void SkipElements(Reader& reader, std::size_t count) noexcept {
    if constexpr (ViewTraits<T>::kFixed) {
      if constexpr (ViewTraits<T>::kFixedSize != 0) {
        AdvanceTrusted(reader, count * ViewTraits<T>::kFixedSize);
      }
    } else {
      for (std::size_t index = 0; index < count; ++index) {
        ViewTraits<T>::SkipTrusted(reader);
      }
    }
  }
};

template <typename T, typename Allocator>
struct ViewTraits<std::vector<T, Allocator>>
    : SequenceViewTraits<T, std::dynamic_extent> {};

template <typename T, std::size_t N>
struct ViewTraits<std::array<T, N>> : SequenceViewTraits<T, N> {};

template <typename T>
struct ViewTraits<Array<T>> : SequenceViewTraits<T, std::dynamic_extent> {};

template <typename Key, typename Value>
struct MapEntryViewTraits {
  using Type = std::pair<typename ViewTraits<Key>::Type,
      typename ViewTraits<Value>::Type>;

  static Type FromIndex(
      std::span<const std::byte> bytes, ViewIndexRef index) noexcept {
    Reader reader(bytes);
    auto key = ViewTraits<Key>::ReadTrusted(reader);
    return {key, MakeView<Value>(reader.remaining_bytes(), index)};
  }

  static Type ReadTrusted(Reader& reader) noexcept {
    auto key = ViewTraits<Key>::ReadTrusted(reader);
    auto value = ViewTraits<Value>::ReadTrusted(reader);
    return {key, value};
  }
};

}  // namespace bebop::internal

namespace bebop {

//! Validated map entries borrowed from encoded bytes
//! The bytes must remain alive and unchanged while the view is used.
template <typename Key, typename Value>
class MapView {
 public:
  using key_type = typename internal::ViewTraits<Key>::Type;
  using mapped_type = typename internal::ViewTraits<Value>::Type;
  using value_type = std::pair<key_type, mapped_type>;
  using Iterator =
      internal::ViewIterator<internal::MapEntryViewTraits<Key, Value>>;

  std::size_t size() const noexcept {
    return count_;
  }

  bool empty() const noexcept {
    return count_ == 0;
  }

  Iterator begin() const noexcept {
    if constexpr (internal::UsesIndexFences<Key>() && WireScalar<Value>) {
      return Iterator(encoded_.subspan(4), count_);
    }
    if (index_ && (!index_.IsPortable() ||
                      index_.Kind() != internal::ViewIndexBlockKind::kFences)) {
      return Iterator(encoded_.subspan(4), count_, index_);
    }
    return Iterator(encoded_.subspan(4), count_);
  }

  std::default_sentinel_t end() const noexcept {
    return {};
  }

  //! Find a map entry by key.
  std::optional<mapped_type> Find(const key_type& key) const noexcept {
    if constexpr (internal::kLookupStoresValue<Key, Value>) {
      if (scalar_lookup_ != nullptr) {
        return FindPrepared(key, *scalar_lookup_, {});
      }
    }
    return FindEncoded(key);
  }

  std::span<const std::byte> encoded() const noexcept {
    return encoded_;
  }

 private:
  template <typename, typename>
  friend struct internal::MapViewTraits;

  template <typename, typename>
  friend struct internal::MapIndexTraits;

  MapView(std::span<const std::byte> encoded, std::size_t count) noexcept
      : encoded_(encoded), count_(count) {
  }

  std::optional<mapped_type> FindEncoded(const key_type& key) const noexcept {
    if (count_ == 0) {
      return std::nullopt;
    }
    if (index_) {
      const auto* bytes = static_cast<const std::byte*>(index_.node);
      const auto prefix = internal::LoadOffset(bytes, 4);
      if (prefix >= 5) {
        return FindIndexed(key, {bytes});
      }
      if (prefix == internal::PreparedBlock::kMarker) {
        const auto* prepared =
            static_cast<const internal::PreparedBlock*>(index_.node);
        const auto* lookup =
            static_cast<const internal::MapLookup<key_type>*>(prepared->lookup);
        const auto block = internal::PortableBlock{prepared->bytes};
        if (lookup != nullptr) {
          return FindPrepared(key, *lookup, block);
        }
        return FindIndexed(key, block);
      }
      if (const auto* lookup = index_.LocalLookup<key_type>()) {
        return FindPrepared(key, *lookup, {});
      }
      const auto order = index_.Order(count_);
      const auto found =
          std::ranges::lower_bound(order, key, {}, [&](std::size_t position) {
            Reader reader(Entry(position));
            return internal::ViewTraits<Key>::ReadTrusted(reader);
          });
      if (found == order.end()) {
        return std::nullopt;
      }
      Reader reader(Entry(*found));
      if (internal::ViewTraits<Key>::ReadTrusted(reader) != key) {
        return std::nullopt;
      }
      return internal::MakeView<Value>(
          reader.remaining_bytes(), index_.Child(*found));
    }
    Reader reader(encoded_.subspan(4));
    for (std::size_t index = 0; index < count_; ++index) {
      const auto candidate = internal::ViewTraits<Key>::ReadTrusted(reader);
      if (candidate == key) {
        return internal::ViewTraits<Value>::ReadTrusted(reader);
      }
      internal::ViewTraits<Value>::SkipTrusted(reader);
    }
    return std::nullopt;
  }

  std::span<const std::byte> Entry(std::size_t position) const noexcept {
    return index_.Range(encoded_.subspan(4), position);
  }

  std::optional<mapped_type> FindPrepared(const key_type& key,
      const internal::MapLookup<key_type>& lookup,
      internal::PortableBlock block) const noexcept {
    const auto found = lookup.Find(key);
    if (!found) {
      return std::nullopt;
    }
    if constexpr (internal::kLookupStoresValue<Key, Value>) {
      return std::bit_cast<Value>(*found);
    }
    return ValueAt(*found, block);
  }

  std::optional<mapped_type> FindIndexed(
      const key_type& key, internal::PortableBlock block) const noexcept {
    const auto* bytes = block.bytes + internal::kViewIndexBlockHeaderSize;
    if constexpr (internal::UsesIndexFences<Key>() &&
                  internal::IndexFixed<Value>()) {
      return FindFenced(key, bytes);
    }
    const auto width = block.Width();
    const auto origin = internal::LoadOffset(bytes, 4);
    const auto entries = encoded_.subspan(4);
    const auto key_at = [&](std::size_t row) {
      const auto offset = internal::LoadOffset(bytes + row * width, 4);
      Reader reader(entries.subspan(offset - origin));
      return internal::ViewTraits<Key>::ReadTrusted(reader);
    };
    const auto rows = std::views::iota(std::size_t{0}, count_);
    const auto found = std::ranges::lower_bound(rows, key, {}, key_at);
    if (found == rows.end() || key_at(*found) != key) {
      return std::nullopt;
    }
    return ValueAt(static_cast<std::uint32_t>(*found), block);
  }

  mapped_type ValueAt(
      std::uint32_t row, internal::PortableBlock block) const noexcept {
    if constexpr (internal::UsesIndexFences<Key>() &&
                  internal::IndexFixed<Value>()) {
      if (block || WireScalar<Value>) {
        constexpr auto stride = 4 + internal::ViewTraits<Value>::kFixedSize;
        return internal::MakeView<Value>(encoded_.subspan(
            8 + static_cast<std::size_t>(row) * stride, stride - 4));
      }
    }
    if (!block) {
      Reader reader(Entry(row));
      internal::ViewTraits<Key>::SkipTrusted(reader);
      return internal::MakeView<Value>(
          reader.remaining_bytes(), index_.Child(row));
    }
    const auto kind = block.Kind();
    const auto entry = block.Range(encoded_.subspan(4), row, kind);
    if (kind == internal::ViewIndexBlockKind::kMapEntries) {
      const auto key_size = block.Word(row, 1) - block.Word(row);
      return internal::MakeView<Value>(
          entry.subspan(key_size), index_.Child(row));
    }
    Reader reader(entry);
    internal::ViewTraits<Key>::SkipTrusted(reader);
    return internal::MakeView<Value>(reader.remaining_bytes());
  }

  std::optional<mapped_type> FindFenced(
      const key_type& key, const std::byte* fences) const noexcept
    requires(internal::UsesIndexFences<Key>() && internal::IndexFixed<Value>())
  {
    if (count_ == 0) {
      return std::nullopt;
    }
    constexpr auto stride = 4 + internal::ViewTraits<Value>::kFixedSize;
    const auto target = internal::FenceKey(key);
    const auto* entries = encoded_.data() + 4;
    const auto find_key = [&](std::size_t row) {
      Key stored{};
      std::memcpy(&stored, entries + row * stride, 4);
      return internal::FenceKey(stored);
    };
    std::size_t group = 0;
    for (auto remaining = internal::ViewIndexFenceCount(count_);
        remaining > 1;) {
      const auto half = remaining / 2;
      if (internal::LoadOffset(fences + (group + half) * 4, 4) <= target) {
        group += half;
      }
      remaining -= half;
    }
    std::size_t row = group * internal::kViewIndexFenceStride;
    const auto end = std::min(row + internal::kViewIndexFenceStride, count_);
    for (std::size_t step = 4; step != 0; step >>= 1) {
      if (row + step < end && find_key(row + step) <= target) {
        row += step;
      }
    }
    if (find_key(row) != target) {
      return std::nullopt;
    }
    const auto bytes = encoded_.subspan(8 + row * stride, stride - 4);
    return internal::ViewTraits<Value>::FromValidated(bytes);
  }

  std::span<const std::byte> encoded_;
  std::size_t count_;
  internal::ViewIndexRef index_;
  struct NoScalarLookup {};
  BEBOP_NO_UNIQUE_ADDRESS std::conditional_t<
      internal::kLookupStoresValue<Key, Value>,
      const internal::MapLookup<key_type>*, NoScalarLookup> scalar_lookup_{};
};

}  // namespace bebop

namespace bebop::internal {

template <typename Key, typename Value>
struct MapViewTraits {
  using Type = MapView<Key, Value>;
  static constexpr bool kFixed = false;
  static constexpr bool kTrivial = false;
  static constexpr std::size_t kFixedSize = 0;
  static constexpr std::size_t kMinSize = 4;
  static constexpr std::size_t kFixedDepth = 0;
  static constexpr std::size_t kFixedElements = 0;

  static Result<Type> Read(Reader& reader, Traversal& context) noexcept {
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    const auto encoded = reader.remaining_bytes();
    auto count = reader.Read<std::uint32_t>();
    if (!count) {
      return std::unexpected(count.error());
    }
    auto consumed = context.Consume(*count);
    if (!consumed) {
      return std::unexpected(consumed.error());
    }
    constexpr auto entry_min_size =
        ViewTraits<Key>::kMinSize + ViewTraits<Value>::kMinSize;
    if constexpr (entry_min_size != 0) {
      if (*count > reader.remaining() / entry_min_size) {
        return std::unexpected(
            Error{ErrorCode::kTruncated, reader.absolute_position()});
      }
    }
    if constexpr (ViewTraits<Key>::kTrivial && ViewTraits<Value>::kTrivial) {
      constexpr auto fixed_depth =
          std::max(ViewFixedDepth<Key>(), ViewFixedDepth<Value>());
      constexpr auto fixed_elements =
          AddSaturating(ViewFixedElements<Key>(), ViewFixedElements<Value>());
      auto fixed = AccountFixed<fixed_depth, fixed_elements>(context, *count);
      if (!fixed) {
        return std::unexpected(fixed.error());
      }
      SkipEntries(reader, *count);
    } else {
      for (std::uint32_t index = 0; index < *count; ++index) {
        auto key = ViewTraits<Key>::Read(reader, context);
        if (!key) {
          return std::unexpected(key.error());
        }
        auto value = ViewTraits<Value>::Read(reader, context);
        if (!value) {
          return std::unexpected(value.error());
        }
      }
    }
    const auto size = encoded.size() - reader.remaining();
    return Type(encoded.first(size), *count);
  }

  static Type ReadTrusted(Reader& reader) noexcept {
    const auto encoded = reader.remaining_bytes();
    const auto count = ViewTraits<std::uint32_t>::ReadTrusted(reader);
    SkipEntries(reader, count);
    const auto size = encoded.size() - reader.remaining();
    return Type(encoded.first(size), count);
  }

  static Type FromValidated(std::span<const std::byte> encoded) noexcept {
    Reader reader(encoded);
    const auto count = ViewTraits<std::uint32_t>::ReadTrusted(reader);
    return Type(encoded, count);
  }

  static void SkipTrusted(Reader& reader) noexcept {
    const auto count = ViewTraits<std::uint32_t>::ReadTrusted(reader);
    SkipEntries(reader, count);
  }

 private:
  static void SkipEntries(Reader& reader, std::size_t count) noexcept {
    if constexpr (ViewTraits<Key>::kFixed && ViewTraits<Value>::kFixed) {
      constexpr auto entry_size =
          ViewTraits<Key>::kFixedSize + ViewTraits<Value>::kFixedSize;
      if constexpr (entry_size != 0) {
        AdvanceTrusted(reader, count * entry_size);
      }
    } else {
      for (std::size_t index = 0; index < count; ++index) {
        ViewTraits<Key>::SkipTrusted(reader);
        ViewTraits<Value>::SkipTrusted(reader);
      }
    }
  }
};

template <typename Key, typename Value, typename Compare, typename Allocator>
struct ViewTraits<std::map<Key, Value, Compare, Allocator>>
    : MapViewTraits<Key, Value> {};

template <typename Key, typename Value, MapOrder Order>
struct ViewTraits<Map<Key, Value, Order>> : MapViewTraits<Key, Value> {};

template <typename Key,
    typename Value,
    typename Hasher,
    typename Equal,
    typename Allocator>
struct ViewTraits<std::unordered_map<Key, Value, Hasher, Equal, Allocator>>
    : MapViewTraits<Key, Value> {};

template <typename T>
struct TraversalPayload;

template <typename T>
struct TraversalPayload<std::optional<T>> {
  using Type = T;
};

template <typename T>
struct TraversalPayload<T*> {
  using Type = std::remove_const_t<T>;
};

template <typename T>
struct ValidationFrame;

class ValidationTraversal {
 public:
  ValidationTraversal(Traversal& context, std::span<std::byte> scratch)
      : context(context), stack(scratch, context) {
  }

  template <typename T>
  Result<void> Visit(Reader& reader) {
    if constexpr (RecursiveValue<T>::value) {
      return stack.Push<ValidationFrame<T>>(reader);
    } else {
      auto value = ViewTraits<T>::Read(reader, context);
      if (!value) {
        return std::unexpected(value.error());
      }
      return {};
    }
  }

  Traversal& context;
  TraversalStack<ValidationTraversal> stack;
};

template <RecursiveMessage T>
struct ValidationFrame<T> {
  static constexpr auto& kFields = MessageTraversal<T>::kFields;
  static constexpr std::size_t kFieldCount =
      std::tuple_size_v<std::remove_cvref_t<decltype(kFields)>>;

  explicit ValidationFrame(
      Reader& reader, std::optional<MessageIndex>* result = nullptr)
      : reader(reader), result(result) {
  }

  Result<void> Step(ValidationTraversal& machine,
      TraversalStack<ValidationTraversal>& stack) {
    if (!index) {
      start = reader.absolute_position();
      encoded = reader.remaining_bytes();
      auto length = reader.Read<std::uint32_t>();
      if (!length) {
        return std::unexpected(length.error());
      }
      auto body = reader.ReadBytes(*length);
      if (!body) {
        return std::unexpected(body.error());
      }
      auto parsed = MessageIndex::Parse(
          encoded.first(4 + static_cast<std::size_t>(*length)));
      if (!parsed) {
        auto error = parsed.error();
        error.offset += start;
        return std::unexpected(error);
      }
      index = *parsed;
      if (result != nullptr) {
        *result = *parsed;
      }
    }
    if (pending && field_reader.remaining() != 0) {
      return std::unexpected(
          Error{ErrorCode::kTrailingData, field_reader.absolute_position()});
    }
    pending = false;
    if (next == kFieldCount) {
      stack.Pop();
      return {};
    }
    return VisitTraversalField(
        kFields, next++, [&](auto field) -> Result<void> {
          auto bytes = index->Field(field.kTag);
          if (!bytes) {
            return {};
          }
          field_reader = Reader(*bytes,
              start + static_cast<std::size_t>(bytes->data() - encoded.data()));
          using Storage =
              std::remove_cvref_t<decltype(field.Get(std::declval<T&>()))>;
          using Value = typename TraversalPayload<Storage>::Type;
          pending = true;
          return machine.Visit<Value>(field_reader);
        });
  }

  Reader& reader;
  std::optional<MessageIndex>* result;
  Reader field_reader{{}};
  std::optional<MessageIndex> index;
  std::span<const std::byte> encoded;
  std::size_t next = 0;
  std::size_t start = 0;
  bool pending = false;
};

template <RecursiveStruct T>
struct ValidationFrame<T> {
  static constexpr auto& kFields = StructTraversal<T>::kFields;
  static constexpr std::size_t kFieldCount =
      std::tuple_size_v<std::remove_cvref_t<decltype(kFields)>>;

  explicit ValidationFrame(Reader& reader) : reader(reader) {
  }

  Result<void> Step(ValidationTraversal& machine,
      TraversalStack<ValidationTraversal>& stack) {
    if (next == kFieldCount) {
      stack.Pop();
      return {};
    }
    return VisitTraversalField(kFields, next++, [&](auto field) {
      using Value =
          std::remove_cvref_t<decltype(field.Get(std::declval<T&>()))>;
      return machine.Visit<Value>(reader);
    });
  }

  Reader& reader;
  std::size_t next = 0;
};

template <RecursiveUnion T>
struct ValidationFrame<T> {
  static constexpr auto& kTags = UnionTraversal<T>::kTags;
  static constexpr std::size_t kBranches = kTags.size();

  explicit ValidationFrame(Reader& reader) : reader(reader) {
  }

  Result<void> Step(ValidationTraversal& machine,
      TraversalStack<ValidationTraversal>& stack) {
    if (started) {
      if (region.remaining() != 0) {
        return std::unexpected(
            Error{ErrorCode::kTrailingData, region.absolute_position()});
      }
      stack.Pop();
      return {};
    }
    started = true;
    auto length = reader.Read<std::uint32_t>();
    if (!length) {
      return std::unexpected(length.error());
    }
    if (*length == 0) {
      return std::unexpected(
          Error{ErrorCode::kInvalidUnion, reader.absolute_position()});
    }
    auto bytes = reader.ReadRegion(*length);
    if (!bytes) {
      return std::unexpected(bytes.error());
    }
    region = *bytes;
    auto tag = region.Read<std::uint8_t>();
    if (!tag) {
      return std::unexpected(tag.error());
    }
    if (*tag == 0) {
      return std::unexpected(
          Error{ErrorCode::kInvalidUnion, region.absolute_position() - 1});
    }
    const auto branch = static_cast<std::size_t>(
        std::find(kTags.begin(), kTags.end(), *tag) - kTags.begin());
    if (branch == kBranches) {
      auto consumed = machine.context.Consume(region.remaining());
      if (!consumed) {
        return consumed;
      }
      auto payload = region.ReadBytes(region.remaining());
      if (!payload) {
        return std::unexpected(payload.error());
      }
      return {};
    }
    return DispatchTraversalIndex<kBranches>(branch, [&](auto position) {
      using Value = std::variant_alternative_t<decltype(position)::value,
          decltype(T::value)>;
      return machine.Visit<Value>(region);
    });
  }

  Reader& reader;
  Reader region{{}};
  bool started = false;
};

template <typename T, std::size_t N>
struct SequenceValidationFrame {
  explicit SequenceValidationFrame(Reader& reader) : reader(reader) {
  }

  Result<void> Step(ValidationTraversal& machine,
      TraversalStack<ValidationTraversal>& stack) {
    if (!started) {
      started = true;
      if constexpr (N == std::dynamic_extent) {
        auto length = reader.Read<std::uint32_t>();
        if (!length) {
          return std::unexpected(length.error());
        }
        count = *length;
      } else {
        count = N;
      }
      auto consumed = machine.context.Consume(count);
      if (!consumed) {
        return consumed;
      }
      if constexpr (ViewTraits<T>::kMinSize != 0) {
        if (count > reader.remaining() / ViewTraits<T>::kMinSize) {
          return std::unexpected(
              Error{ErrorCode::kTruncated, reader.absolute_position()});
        }
      }
    }
    if (next == count) {
      stack.Pop();
      return {};
    }
    ++next;
    return machine.Visit<T>(reader);
  }

  Reader& reader;
  std::size_t count = 0;
  std::size_t next = 0;
  bool started = false;
};

template <typename T, typename Allocator>
struct ValidationFrame<std::vector<T, Allocator>>
    : SequenceValidationFrame<T, std::dynamic_extent> {
  using SequenceValidationFrame<T,
      std::dynamic_extent>::SequenceValidationFrame;
};

template <typename T, std::size_t N>
struct ValidationFrame<std::array<T, N>> : SequenceValidationFrame<T, N> {
  using SequenceValidationFrame<T, N>::SequenceValidationFrame;
};

template <typename T>
struct ValidationFrame<Array<T>> : SequenceValidationFrame<T, std::dynamic_extent> {
  using SequenceValidationFrame<T, std::dynamic_extent>::SequenceValidationFrame;
};

template <typename Key, typename Value>
struct MapValidationFrame {
  explicit MapValidationFrame(Reader& reader) : reader(reader) {
  }

  Result<void> Step(ValidationTraversal& machine,
      TraversalStack<ValidationTraversal>& stack) {
    if (!started) {
      started = true;
      auto length = reader.Read<std::uint32_t>();
      if (!length) {
        return std::unexpected(length.error());
      }
      count = *length;
      auto consumed = machine.context.Consume(count);
      if (!consumed) {
        return consumed;
      }
      constexpr auto entry_min_size =
          ViewTraits<Key>::kMinSize + ViewTraits<Value>::kMinSize;
      if constexpr (entry_min_size != 0) {
        if (count > reader.remaining() / entry_min_size) {
          return std::unexpected(
              Error{ErrorCode::kTruncated, reader.absolute_position()});
        }
      }
    }
    if (next == count) {
      stack.Pop();
      return {};
    }
    ++next;
    auto key = ViewTraits<Key>::Read(reader, machine.context);
    if (!key) {
      return std::unexpected(key.error());
    }
    return machine.Visit<Value>(reader);
  }

  Reader& reader;
  std::size_t count = 0;
  std::size_t next = 0;
  bool started = false;
};

template <typename Key, typename Value, typename Compare, typename Allocator>
struct ValidationFrame<std::map<Key, Value, Compare, Allocator>>
    : MapValidationFrame<Key, Value> {
  using MapValidationFrame<Key, Value>::MapValidationFrame;
};

template <typename Key, typename Value, MapOrder Order>
struct ValidationFrame<Map<Key, Value, Order>> : MapValidationFrame<Key, Value> {
  using MapValidationFrame<Key, Value>::MapValidationFrame;
};

template <typename Key,
    typename Value,
    typename Hasher,
    typename Equal,
    typename Allocator>
struct ValidationFrame<std::unordered_map<Key, Value, Hasher, Equal, Allocator>>
    : MapValidationFrame<Key, Value> {
  using MapValidationFrame<Key, Value>::MapValidationFrame;
};

template <typename T>
  requires RecursiveValue<T>::value
Result<void> ValidateRecursiveValue(
    Reader& reader, Traversal& context) noexcept {
  return WithTraversalStorage(
      context, [&](std::span<std::byte> scratch) -> Result<void> {
        ValidationTraversal machine(context, scratch);
        auto root = machine.Visit<T>(reader);
        if (!root) {
          return root;
        }
        return machine.stack.Run(machine);
      });
}

template <RecursiveMessage T>
Result<MessageIndex> ValidateRecursiveMessage(
    Reader& reader, Traversal& context) noexcept {
  return WithTraversalStorage(
      context, [&](std::span<std::byte> scratch) -> Result<MessageIndex> {
        ValidationTraversal machine(context, scratch);
        std::optional<MessageIndex> index;
        auto root = machine.stack.Push<ValidationFrame<T>>(reader, &index);
        if (!root) {
          return std::unexpected(root.error());
        }
        auto result = machine.stack.Run(machine);
        if (!result) {
          return std::unexpected(result.error());
        }
        return *index;
      });
}

}  // namespace bebop::internal

namespace bebop {

//! Validate a complete value and borrow its contents without allocating
//! The source must remain alive and unchanged while the returned view is used.
template <typename T>
[[nodiscard]] Result<typename internal::ViewTraits<T>::Type> ParseView(
    internal::BorrowedBytes packet, DecodeOptions options = {}) noexcept {
  const auto source = packet.bytes;
  if (source.size() > options.max_bytes) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }
  Reader reader(source);
  internal::Traversal context(options);
  auto value = internal::ViewTraits<T>::Read(reader, context);
  if (!value) {
    return std::unexpected(value.error());
  }
  if (reader.remaining() != 0) {
    return std::unexpected(
        Error{ErrorCode::kTrailingData, reader.absolute_position()});
  }
  return value;
}

//! Owns hash lookups for an open view. Reset invalidates the view.
class MapLookupStorage {
 public:
  MapLookupStorage() noexcept = default;

  //! Uses a fixed workspace. Keep the buffer alive until this storage is destroyed.
  explicit MapLookupStorage(std::span<std::byte> workspace) noexcept
      : arena_(workspace) {
  }

  MapLookupStorage(const MapLookupStorage&) = delete;
  MapLookupStorage& operator=(const MapLookupStorage&) = delete;

  void Reset() noexcept {
    prepared_.Reset();
    arena_.Reset();
    occupied_ = false;
  }

 private:
  friend class internal::IndexTraversal;
  template <bool PrepareMaps>
  friend class internal::IndexValidation;

  internal::LookupArena arena_;
  internal::PreparedIndex prepared_;
  bool occupied_ = false;
};

//! Storage for a packet's nested view indexes
//! Reset invalidates all indexes built in this storage.
class IndexBuffer {
 public:
  explicit IndexBuffer(std::span<std::size_t> storage) noexcept
      : storage_(storage) {
  }

  IndexBuffer(const IndexBuffer&) = delete;
  IndexBuffer& operator=(const IndexBuffer&) = delete;

  std::size_t used() const noexcept {
    return used_;
  }

  void Reset() noexcept {
    used_ = 0;
  }

 private:
  friend class internal::IndexTraversal;

  template <typename Callback>
  friend Result<internal::ViewIndexRef> internal::BuildViewIndex(
      IndexBuffer& buffer,
      std::span<const std::byte> encoded,
      DecodeOptions options,
      Callback&& start) noexcept;

  std::span<std::size_t> storage() const noexcept {
    return storage_;
  }

  Result<std::size_t> Allocate(std::size_t count) noexcept {
    if (count > storage_.size() - used_) {
      return std::unexpected(Error{ErrorCode::kBufferTooSmall});
    }
    const auto position = used_;
    used_ += count;
    return position;
  }

  void Rewind(std::size_t position) noexcept {
    used_ = position;
  }

  std::span<std::size_t> storage_;
  std::size_t used_ = 0;
};

}  // namespace bebop

namespace bebop::internal {

struct IndexLink {
  std::size_t* parent = nullptr;
  std::size_t* slot = nullptr;
};

template <typename T>
struct IndexTraits {
  static constexpr bool kEnabled = false;
};

template <typename T>
typename ViewTraits<T>::Type MakeView(
    std::span<const std::byte> encoded, ViewIndexRef index) noexcept {
  if constexpr (IndexTraits<T>::kEnabled) {
    return IndexTraits<T>::Make(encoded, index);
  } else {
    return ViewTraits<T>::FromValidated(encoded);
  }
}

class IndexTraversal {
 public:
  IndexTraversal(IndexBuffer& buffer,
      Traversal& context,
      std::span<std::byte> scratch) noexcept
      : buffer(&buffer),
        arena(nullptr),
        context(context),
        stack(scratch, context),
        checked(false) {
  }

  IndexTraversal(LookupArena& arena,
      Traversal& context,
      std::span<std::byte> scratch) noexcept
      : buffer(nullptr),
        arena(&arena),
        context(context),
        stack(scratch, context),
        checked(true) {
  }

  template <typename T>
  static Result<typename ViewTraits<T>::Type> Prepare(
      std::span<const std::byte> encoded,
      MapLookupStorage& storage,
      DecodeOptions options) noexcept;

  Result<std::size_t*> AllocateNode(IndexLink link,
      std::size_t offsets,
      std::size_t children,
      std::size_t order = 0) noexcept {
    constexpr auto kMaxSize = std::numeric_limits<std::size_t>::max();
    std::size_t total = kLocalIndexHeaderWords;
    for (std::size_t part : {offsets, children, order}) {
      if (part > kMaxSize - total) {
        return std::unexpected(Error{ErrorCode::kOverflow});
      }
      total += part;
    }
    std::size_t* node = nullptr;
    if (arena != nullptr) {
      auto allocated = arena->AllocateArray<std::size_t>(total);
      if (!allocated) {
        return std::unexpected(allocated.error());
      }
      node = allocated->data();
      node[0] = kLocalArenaNode;
    } else {
      auto position = buffer->Allocate(total);
      if (!position) {
        return std::unexpected(position.error());
      }
      node = buffer->storage().data() + *position;
      node[0] = kLocalIndex;
    }
    std::size_t cursor = kLocalIndexHeaderWords + offsets;
    if (children != 0) {
      node[1] = cursor;
      std::ranges::fill(std::span(node + cursor, children), kNoIndex);
      cursor += children;
    } else {
      node[1] = kNoIndex;
    }
    if (order != 0) {
      node[2] = cursor;
    } else {
      node[2] = kNoIndex;
    }
    if (link.slot != nullptr) {
      if (link.parent != nullptr && arena == nullptr) {
        *link.slot = static_cast<std::size_t>(node - link.parent);
      } else {
        *link.slot = reinterpret_cast<std::size_t>(node);
      }
    }
    return node;
  }

  static std::span<std::size_t> Slots(
      std::size_t* node, std::size_t member, std::size_t count) noexcept {
    if (member == 0) {
      return {node + kLocalIndexHeaderWords, count};
    }
    return {node + node[member], count};
  }

  template <typename Key>
  Result<MapLookup<Key>*> PrepareMap(std::size_t count) noexcept {
    if (arena == nullptr || count == 0) {
      return nullptr;
    }
    auto lookup = arena->Emplace<MapLookup<Key>>();
    if (!lookup) {
      return std::unexpected(lookup.error());
    }
    auto reserved = (*lookup)->Reserve(*arena, count);
    if (!reserved) {
      return std::unexpected(reserved.error());
    }
    return *lookup;
  }

  template <typename T>
  Result<bool> Visit(Reader& reader, IndexLink link) {
    if constexpr (!IndexTraits<T>::kEnabled) {
      if (checked) {
        if constexpr (ViewTraits<T>::kTrivial) {
          auto fixed =
              AccountFixed<ViewFixedDepth<T>(), ViewFixedElements<T>()>(
                  context);
          if (!fixed) {
            return std::unexpected(fixed.error());
          }
          if constexpr (ViewTraits<T>::kFixedSize != 0) {
            auto bytes = reader.ReadBytes(ViewTraits<T>::kFixedSize);
            if (!bytes) {
              return std::unexpected(bytes.error());
            }
          }
        } else {
          auto value = ViewTraits<T>::Read(reader, context);
          if (!value) {
            return std::unexpected(value.error());
          }
        }
      } else if constexpr (ViewTraits<T>::kFixed) {
        auto fixed =
            AccountFixed<ViewFixedDepth<T>(), ViewFixedElements<T>()>(context);
        if (!fixed) {
          return std::unexpected(fixed.error());
        }
        ViewTraits<T>::SkipTrusted(reader);
      } else if constexpr (IndexSequence<T>::kEnabled) {
        using Element = typename IndexSequence<T>::Element;
        static_assert(IndexSequence<T>::kDynamic && ViewTraits<Element>::kFixed);
        auto scope = context.Enter();
        if (!scope) {
          return std::unexpected(scope.error());
        }
        const auto count = ViewTraits<std::uint32_t>::ReadTrusted(reader);
        auto consumed = context.Consume(count);
        if (!consumed) {
          return std::unexpected(consumed.error());
        }
        auto fixed = AccountFixed<ViewFixedDepth<Element>(),
            ViewFixedElements<Element>()>(context, count);
        if (!fixed) {
          return std::unexpected(fixed.error());
        }
        if constexpr (ViewTraits<Element>::kFixedSize != 0) {
          AdvanceTrusted(reader, count * ViewTraits<Element>::kFixedSize);
        }
      } else {
        ViewTraits<T>::SkipTrusted(reader);
      }
      return false;
    } else {
      auto pushed = IndexTraits<T>::Push(*this, reader, link);
      if (!pushed) {
        return std::unexpected(pushed.error());
      }
      return true;
    }
  }

  template <std::size_t MinSize>
  Result<void> CheckCount(Reader& reader, std::size_t count) noexcept {
    auto consumed = context.Consume(count);
    if (!consumed) {
      return consumed;
    }
    if (count == std::numeric_limits<std::size_t>::max()) {
      return std::unexpected(Error{ErrorCode::kBufferTooSmall});
    }
    if constexpr (MinSize != 0) {
      if (count > reader.remaining() / MinSize) {
        return std::unexpected(
            Error{ErrorCode::kTruncated, reader.absolute_position()});
      }
    }
    return {};
  }

  IndexBuffer* buffer;
  LookupArena* arena;
  Traversal& context;
  TraversalStack<IndexTraversal> stack;
  const bool checked;
};

template <typename Callback>
Result<ViewIndexRef> BuildViewIndex(IndexBuffer& buffer,
    std::span<const std::byte> encoded,
    DecodeOptions options,
    Callback&& start) noexcept {
  const auto mark = buffer.used();
  Traversal context(options);
  auto result = WithTraversalStorage(
      context, [&](std::span<std::byte> scratch) -> Result<ViewIndexRef> {
        IndexTraversal machine(buffer, context, scratch);
        Reader reader(encoded);
        std::size_t root = kNoIndex;
        auto pushed = start(machine, reader, IndexLink{nullptr, &root});
        if (!pushed) {
          return std::unexpected(pushed.error());
        }
        auto indexed = machine.stack.Run(machine);
        if (!indexed) {
          return std::unexpected(indexed.error());
        }
        if (reader.remaining() != 0) {
          return std::unexpected(
              Error{ErrorCode::kTrailingData, reader.absolute_position()});
        }
        if (root == kNoIndex) {
          return ViewIndexRef{};
        }
        return ViewIndexRef{reinterpret_cast<const void*>(root)};
      });
  if (!result) {
    buffer.Rewind(mark);
  }
  return result;
}

template <typename T>
struct SequenceIndexFrame {
  SequenceIndexFrame(Reader& reader, IndexLink link, std::size_t extent)
      : reader(reader), link(link), start(reader.position()), count(extent) {
  }

  Result<void> Step(
      IndexTraversal& machine, TraversalStack<IndexTraversal>& stack) {
    if (node == nullptr) {
      if (count == std::dynamic_extent) {
        auto length = reader.Read<std::uint32_t>();
        if (!length) {
          return std::unexpected(length.error());
        }
        count = *length;
      }
      auto checked = machine.CheckCount<ViewTraits<T>::kMinSize>(reader, count);
      if (!checked) {
        return checked;
      }
      const std::size_t children = IndexTraits<T>::kEnabled ? count : 0;
      auto allocated = machine.AllocateNode(link, count + 1, children);
      if (!allocated) {
        return std::unexpected(allocated.error());
      }
      node = *allocated;
    }
    auto offsets = IndexTraversal::Slots(node, 0, count + 1);
    while (next < count) {
      const auto row = next++;
      offsets[row] = reader.position() - start;
      IndexLink child_link{};
      if constexpr (IndexTraits<T>::kEnabled) {
        child_link = {node, &IndexTraversal::Slots(node, 1, count)[row]};
      }
      auto child = machine.Visit<T>(reader, child_link);
      if (!child) {
        return std::unexpected(child.error());
      }
      if (*child) {
        return {};
      }
    }
    offsets[count] = reader.position() - start;
    stack.Pop();
    return {};
  }

  Reader& reader;
  IndexLink link;
  std::size_t* node = nullptr;
  std::size_t start;
  std::size_t count;
  std::size_t next = 0;
};

template <typename T, std::size_t N>
struct SequenceIndexTraits {
  static constexpr bool kEnabled = N != 0 && !ViewTraits<T>::kFixed;
  using Type = ArrayView<T>;

  static Type Make(
      std::span<const std::byte> encoded, ViewIndexRef index) noexcept {
    auto view = SequenceViewTraits<T, N>::FromValidated(encoded);
    view.index_ = index;
    return view;
  }

  static Result<void> Push(
      IndexTraversal& machine, Reader& reader, IndexLink link) {
    return machine.stack.template Push<SequenceIndexFrame<T>>(reader, link, N);
  }
};

template <typename T, typename A>
struct IndexTraits<std::vector<T, A>>
    : SequenceIndexTraits<T, std::dynamic_extent> {};

template <typename T, std::size_t N>
struct IndexTraits<std::array<T, N>> : SequenceIndexTraits<T, N> {};

template <typename T>
struct IndexTraits<Array<T>> : SequenceIndexTraits<T, std::dynamic_extent> {};

template <typename Key, typename Value>
struct MapIndexFrame {
  using KeyView = typename ViewTraits<Key>::Type;
  static constexpr bool kFixedRows =
      UsesIndexFences<Key>() && WireScalar<Value>;

  MapIndexFrame(Reader& reader, IndexLink link)
      : reader(reader),
        encoded(reader.remaining_bytes()),
        link(link),
        start(reader.position()) {
  }

  Result<void> Start(IndexTraversal& machine) {
    auto length = reader.Read<std::uint32_t>();
    if (!length) {
      return std::unexpected(length.error());
    }
    count = *length;
    constexpr auto min_size =
        ViewTraits<Key>::kMinSize + ViewTraits<Value>::kMinSize;
    auto checked = machine.CheckCount<min_size>(reader, count);
    if (!checked) {
      return checked;
    }
    auto hashed = machine.PrepareMap<KeyView>(count);
    if (!hashed) {
      return std::unexpected(hashed.error());
    }
    rows = *hashed;
    if constexpr (kFixedRows) {
      if (rows != nullptr) {
        auto allocated = machine.AllocateNode(link, 0, 0, 0);
        if (!allocated) {
          return std::unexpected(allocated.error());
        }
        node = *allocated;
        node[0] = kLocalArenaMapLookup;
        node[2] = reinterpret_cast<std::size_t>(rows);
        return {};
      }
    }
    const std::size_t children = IndexTraits<Value>::kEnabled ? count : 0;
    const std::size_t order_slots = (rows == nullptr) ? count : 0;
    auto allocated = machine.AllocateNode(link, count + 1, children, order_slots);
    if (!allocated) {
      return std::unexpected(allocated.error());
    }
    node = *allocated;
    if (rows != nullptr) {
      node[0] = kLocalArenaMapLookup;
      node[2] = reinterpret_cast<std::size_t>(rows);
    }
    return {};
  }

  Result<void> Step(
      IndexTraversal& machine, TraversalStack<IndexTraversal>& stack) {
    if (node == nullptr) {
      auto result = Start(machine);
      if (!result) {
        return result;
      }
    }
    if constexpr (kFixedRows) {
      if (rows != nullptr) {
        constexpr auto stride = 4 + ViewTraits<Value>::kFixedSize;
        const auto position = reader.absolute_position();
        auto entries = reader.ReadBytes(count * stride);
        if (!entries) {
          return std::unexpected(entries.error());
        }
        for (std::size_t row = 0; row < count; ++row) {
          const auto* entry = entries->data() + row * stride;
          KeyView key;
          std::memcpy(&key, entry, 4);
          auto value = static_cast<std::uint32_t>(row);
          if constexpr (kLookupStoresValue<Key, Value>) {
            value = LoadOffset(entry + 4, 4);
          }
          if (!rows->Insert(key, value)) {
            return std::unexpected(
                Error{ErrorCode::kDuplicateMapKey, position + row * stride});
          }
        }
        stack.Pop();
        return {};
      }
    }
    auto offsets = IndexTraversal::Slots(node, 0, count + 1);
    while (next < count) {
      const auto row = next++;
      offsets[row] = reader.position() - start;
      if (rows != nullptr) {
        const auto key_position = reader.absolute_position();
        auto key = ViewTraits<Key>::Read(reader, machine.context);
        if (!key) {
          return std::unexpected(key.error());
        }
        if (!rows->Insert(*key, static_cast<std::uint32_t>(row))) {
          return std::unexpected(
              Error{ErrorCode::kDuplicateMapKey, key_position});
        }
      } else {
        ViewTraits<Key>::SkipTrusted(reader);
        IndexTraversal::Slots(node, 2, count)[row] = row;
      }
      IndexLink child_link{};
      if constexpr (IndexTraits<Value>::kEnabled) {
        child_link = {node, &IndexTraversal::Slots(node, 1, count)[row]};
      }
      auto child = machine.Visit<Value>(reader, child_link);
      if (!child) {
        return std::unexpected(child.error());
      }
      if (*child) {
        return {};
      }
    }
    offsets[count] = reader.position() - start;
    if (rows == nullptr && count > 1) {
      SortLocalOrder(offsets);
    }
    stack.Pop();
    return {};
  }

  void SortLocalOrder(std::span<const std::size_t> offsets) const noexcept {
    auto order = IndexTraversal::Slots(node, 2, count);
    const auto* base = encoded.data();
    auto read_key = [&](std::size_t row) noexcept -> KeyView {
      const auto* ptr = base + offsets[row];
      if constexpr (std::same_as<KeyView, std::string_view>) {
        const auto length = LoadOffset(ptr, 4);
        return std::string_view(reinterpret_cast<const char*>(ptr + 4), length);
      } else if constexpr (std::same_as<KeyView, bool>) {
        return *ptr != std::byte{0};
      } else if constexpr (WireScalar<KeyView>) {
        KeyView key;
        std::memcpy(&key, ptr, sizeof(KeyView));
        return key;
      } else if constexpr (std::same_as<KeyView, Uuid>) {
        Uuid key;
        std::memcpy(key.bytes.data(), ptr, 16);
        return key;
      } else {
        Reader key_reader(
            encoded.subspan(offsets[row], offsets[row + 1] - offsets[row]));
        return ViewTraits<Key>::ReadTrusted(key_reader);
      }
    };
    constexpr std::size_t kStackCache = 256;
    if (count <= kStackCache) {
      struct Cached {
        KeyView key;
        std::size_t row;
      };
      std::array<Cached, kStackCache> entries;
      for (std::size_t row = 0; row < count; ++row) {
        entries[row] = {read_key(row), row};
      }
      auto slice = std::span(entries).first(count);
      const auto less = [](const Cached& a, const Cached& b) {
        return a.key < b.key;
      };
      if (!std::ranges::is_sorted(slice, less)) {
        std::ranges::sort(slice, less);
        for (std::size_t index = 0; index < count; ++index) {
          order[index] = slice[index].row;
        }
      }
    } else {
      const auto less = [&](std::size_t a, std::size_t b) {
        return read_key(a) < read_key(b);
      };
      if (!std::ranges::is_sorted(order, less)) {
        std::ranges::sort(order, less);
      }
    }
  }

  Reader& reader;
  std::span<const std::byte> encoded;
  IndexLink link;
  std::size_t* node = nullptr;
  std::size_t start;
  MapLookup<KeyView>* rows = nullptr;
  std::size_t count = 0;
  std::size_t next = 0;
};

template <typename Key, typename Value>
struct MapIndexTraits {
  static constexpr bool kEnabled = true;
  using Type = MapView<Key, Value>;

  static Type Make(
      std::span<const std::byte> encoded, ViewIndexRef index) noexcept {
    auto view = MapViewTraits<Key, Value>::FromValidated(encoded);
    view.index_ = index;
    if constexpr (kLookupStoresValue<Key, Value>) {
      using Lookup = MapLookup<typename Type::key_type>;
      if (const auto* prepared = index.Prepared()) {
        view.scalar_lookup_ = static_cast<const Lookup*>(prepared->lookup);
      } else if (index && !index.IsPortable()) {
        view.scalar_lookup_ = index.LocalLookup<typename Type::key_type>();
      }
    }
    return view;
  }

  static Result<void> Push(
      IndexTraversal& machine, Reader& reader, IndexLink link) {
    return machine.stack.template Push<MapIndexFrame<Key, Value>>(reader, link);
  }
};

template <typename K, typename V, typename C, typename A>
struct IndexTraits<std::map<K, V, C, A>> : MapIndexTraits<K, V> {};

template <typename K, typename V, typename H, typename E, typename A>
struct IndexTraits<std::unordered_map<K, V, H, E, A>> : MapIndexTraits<K, V> {};

template <typename K, typename V, MapOrder Order>
struct IndexTraits<Map<K, V, Order>> : MapIndexTraits<K, V> {};

template <std::uint8_t Tag, typename T, bool Deprecated = false>
struct IndexField {
  using Value = T;
  static constexpr auto kTag = Tag;
  static constexpr bool kDeprecated = Deprecated;
  static constexpr bool kHasIndex = !Deprecated && IndexTraits<T>::kEnabled;
};

template <typename Tuple, std::size_t... N>
constexpr std::size_t IndexChildCount(std::index_sequence<N...>) {
  return (std::size_t{0} + ... + std::tuple_element_t<N, Tuple>::kHasIndex);
}

template <typename T>
struct RecordIndexFrame {
  using Record = IndexRecordFields<T>;
  using Fields = std::remove_cvref_t<decltype(Record::kFields)>;
  static constexpr auto kCount = std::tuple_size_v<Fields>;
  static constexpr auto kChildren =
      IndexChildCount<Fields>(std::make_index_sequence<kCount>{});
  static constexpr bool kHasFieldReader = Record::kMessage || Record::kUnion;
  static constexpr bool kStruct = !kHasFieldReader;

  struct FieldReaderState {
    Reader reader{{}};
    bool pending = false;
  };

  RecordIndexFrame(Reader& reader, IndexLink link) noexcept
      : reader(reader), link(link) {
    if constexpr (kStruct) {
      start = reader.position();
    }
  }

  Result<void> Start(IndexTraversal& machine) {
    if constexpr (Record::kMessage) {
      auto parsed = ReadMessageIndex(reader);
      if (!parsed) {
        return std::unexpected(parsed.error());
      }
      message = *parsed;
    } else if constexpr (Record::kUnion) {
      auto length = reader.Read<std::uint32_t>();
      if (!length) {
        return std::unexpected(length.error());
      }
      if (*length == 0) {
        return std::unexpected(
            Error{ErrorCode::kInvalidUnion, reader.absolute_position()});
      }
      auto region = reader.ReadRegion(*length);
      if (!region) {
        return std::unexpected(region.error());
      }
      field_state.reader = *region;
      auto tag = field_state.reader.template Read<std::uint8_t>();
      if (!tag) {
        return std::unexpected(tag.error());
      }
      if (*tag == 0) {
        return std::unexpected(Error{ErrorCode::kInvalidUnion,
            field_state.reader.absolute_position() - 1});
      }
      discriminator = *tag;
    }
    constexpr std::size_t kOffsets = kStruct ? kCount + 1 : 0;
    auto allocated = machine.AllocateNode(link, kOffsets, kChildren);
    if (!allocated) {
      return std::unexpected(allocated.error());
    }
    node = *allocated;
    return {};
  }

  template <std::size_t Position>
  Result<bool> Field(IndexTraversal& machine) {
    using Field = std::tuple_element_t<Position, Fields>;
    using Value = typename Field::Value;
    Reader* source = &reader;
    if constexpr (kHasFieldReader) {
      if constexpr (Field::kDeprecated) {
        return false;
      }
      if constexpr (!Field::kHasIndex) {
        if (!machine.checked) {
          if constexpr (ViewFixedDepth<Value>() == 0 &&
                        ViewFixedElements<Value>() == 0 &&
                        !IndexSequence<Value>::kEnabled) {
            return false;
          }
        }
      }
      if constexpr (Record::kMessage) {
        auto bytes = message->Field(Field::kTag);
        if (!bytes) {
          return false;
        }
        const auto offset = bytes->data() - message->encoded().data();
        const auto base =
            reader.absolute_position() - message->encoded().size();
        field_state.reader =
            Reader(*bytes, base + static_cast<std::size_t>(offset));
      } else {
        if (discriminator != Field::kTag) {
          return false;
        }
      }
      field_state.pending = true;
      source = &field_state.reader;
    } else {
      IndexTraversal::Slots(node, 0, kCount + 1)[Position] =
          reader.position() - start;
    }
    IndexLink child_link{};
    if constexpr (Field::kHasIndex) {
      constexpr auto slot =
          IndexChildCount<Fields>(std::make_index_sequence<Position>{});
      child_link = {node, &IndexTraversal::Slots(node, 1, kChildren)[slot]};
    }
    return machine.Visit<Value>(*source, child_link);
  }

  Result<void> Step(
      IndexTraversal& machine, TraversalStack<IndexTraversal>& stack) {
    if (node == nullptr) {
      auto result = Start(machine);
      if (!result) {
        return result;
      }
    }
    while (true) {
      if constexpr (kHasFieldReader) {
        if (field_state.pending) {
          if (field_state.reader.remaining() != 0) {
            return std::unexpected(Error{ErrorCode::kTrailingData,
                field_state.reader.absolute_position()});
          }
          field_state.pending = false;
          if constexpr (Record::kUnion) {
            break;
          }
        }
      }
      if (next == kCount) {
        if constexpr (Record::kUnion) {
          if (machine.checked) {
            auto consumed =
                machine.context.Consume(field_state.reader.remaining());
            if (!consumed) {
              return consumed;
            }
          }
        } else if constexpr (kStruct) {
          IndexTraversal::Slots(node, 0, kCount + 1)[kCount] =
              reader.position() - start;
        }
        break;
      }
      bool pushed = false;
      auto result = DispatchTraversalIndex<kCount>(
          next++, [&](auto index) -> Result<void> {
            auto child = Field<decltype(index)::value>(machine);
            if (!child) {
              return std::unexpected(child.error());
            }
            pushed = *child;
            return {};
          });
      if (!result) {
        return result;
      }
      if (pushed) {
        return {};
      }
    }
    stack.Pop();
    return {};
  }

  Reader& reader;
  IndexLink link;
  std::size_t* node = nullptr;
  std::size_t next = 0;
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<kStruct, std::size_t, EmptyFrameField>
          start{};
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<kHasFieldReader, FieldReaderState, EmptyFrameField>
          field_state{};
  BEBOP_NO_UNIQUE_ADDRESS std::conditional_t<Record::kMessage,
      std::optional<MessageIndex>,
      EmptyFrameField>
      message{};
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<Record::kUnion, std::uint8_t, EmptyFrameField>
          discriminator{};
};

struct PortableIndex {
  std::span<const std::byte> data;
  std::span<const std::byte> payload;
  std::uint32_t root;
  std::uint32_t count;

  static Result<PortableIndex> Open(std::span<const std::byte> data,
      std::span<const std::byte> payload,
      UInt128 schema_id) noexcept {
    Reader reader(data);
    auto id = reader.Read<UInt128>();
    auto size = reader.Read<std::uint32_t>();
    auto root = reader.Read<std::uint32_t>();
    auto count = reader.Read<std::uint32_t>();
    if (!id || !size || !root || !count || *id != schema_id ||
        *size != payload.size() || data.size() > UINT32_MAX ||
        *count > reader.remaining() / kViewIndexBlockHeaderSize) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage});
    }
    if (*root == kNoViewIndexBlock) {
      if (*count != 0 || reader.remaining() != 0) {
        return std::unexpected(Error{ErrorCode::kInvalidMessage});
      }
    } else if (*root != kViewIndexHeaderSize || *count == 0) {
      return std::unexpected(Error{ErrorCode::kInvalidMessage});
    }
    return PortableIndex{data, payload, *root, *count};
  }

  ViewIndexRef Ref(std::uint32_t offset) const noexcept {
    if (offset == kNoViewIndexBlock) {
      return {};
    }
    return {data.data() + offset};
  }
};

template <typename T, bool PrepareMaps>
struct IndexValidationFrame;

template <bool PrepareMaps>
class IndexValidation {
 public:
  IndexValidation(const PortableIndex& index,
      Traversal& context,
      std::span<std::byte> scratch,
      LookupArena* arena = nullptr,
      PreparedIndex* prepared = nullptr,
      bool checked = true)
      : index(index),
        context(context),
        stack(scratch, context),
        arena(arena),
        prepared(prepared),
        checked(checked) {
  }

  template <typename T>
  static Result<ViewIndexRef> Prepare(const PortableIndex& index,
      MapLookupStorage& storage,
      DecodeOptions options,
      bool checked) noexcept;

  static std::unexpected<Error> Invalid() noexcept {
    return std::unexpected(Error{ErrorCode::kInvalidMessage});
  }

  Result<PortableBlock> Block(
      std::uint32_t offset, ViewIndexBlockKind kind, std::size_t count) {
    if (offset != next_block || blocks >= index.count ||
        index.data.size() - next_block < kViewIndexBlockHeaderSize) {
      return Invalid();
    }
    const auto* data = index.data.data() + offset;
    const auto ref = PortableBlock{data};
    const std::size_t length = LoadOffset(data, 4);
    if (length < 5 || length > index.data.size() - next_block - 4 ||
        ref.Kind() != kind || LoadOffset(data + 5, 4) != count ||
        count > (length - 5) / ref.Width()) {
      return Invalid();
    }
    const auto used = 5 + count * ref.Width();
    if (length != used) {
      return Invalid();
    }
    next_block += length + 4;
    ++blocks;
    return ref;
  }

  Result<std::span<const std::byte>> Slice(std::span<const std::byte> parent,
      std::uint32_t start,
      std::uint32_t end) const noexcept {
    const auto first =
        static_cast<std::size_t>(parent.data() - index.payload.data());
    if (start < first || end < start || end - first > parent.size()) {
      return Invalid();
    }
    return index.payload.subspan(start, end - start);
  }

  template <typename T>
  Result<void> Visit(std::span<const std::byte> encoded, std::uint32_t offset) {
    if constexpr (HasViewIndexBlock<T>()) {
      if (offset == kNoViewIndexBlock) {
        return Invalid();
      }
      return stack.template Push<IndexValidationFrame<T, PrepareMaps>>(
          encoded, offset);
    } else {
      if (offset != kNoViewIndexBlock) {
        return Invalid();
      }
      if (!VerifyPayload()) {
        return {};
      }
      const auto base_offset =
          static_cast<std::size_t>(encoded.data() - index.payload.data());
      Reader reader(encoded, base_offset);
      auto value = ViewTraits<T>::Read(reader, context);
      if (!value) {
        return std::unexpected(value.error());
      }
      if (reader.remaining() != 0) {
        return Invalid();
      }
      return {};
    }
  }

  bool VerifyPayload() const noexcept {
    if constexpr (PrepareMaps) {
      return checked;
    }
    return true;
  }

  const PortableIndex& index;
  Traversal& context;
  TraversalStack<IndexValidation> stack;
  LookupArena* arena;
  PreparedIndex* prepared;
  bool checked;
  std::size_t next_block = kViewIndexHeaderSize;
  std::uint32_t blocks = 0;
};

template <typename T, bool PrepareMaps>
struct IndexValidationFrame {
  using Validation = IndexValidation<PrepareMaps>;

  struct LookupState {
    void* rows = nullptr;
    std::size_t first_child = 0;
    std::size_t last_count = 0;
    std::uint64_t child_mask = 0;
    bool has_high_children = false;
  };

  static constexpr bool kMap = IndexMap<T>;
  static constexpr bool kSequence = IndexSequence<T>::kEnabled;
  static constexpr bool kUnion = requires { ViewIndexEncoding<T>::kTags; };
  static constexpr bool kFencedMap = [] {
    if constexpr (kMap) {
      return UsesIndexFences<typename T::key_type>() &&
             IndexFixed<typename T::mapped_type>();
    }
    return false;
  }();
  static constexpr bool kLeafMap = [] {
    if constexpr (kMap) {
      return !HasViewIndexBlock<typename T::mapped_type>();
    }
    return false;
  }();
  static constexpr bool kMessage = [] {
    if constexpr (requires { ViewIndexEncoding<T>::kMessage; }) {
      return ViewIndexEncoding<T>::kMessage;
    }
    return false;
  }();

  IndexValidationFrame(
      std::span<const std::byte> encoded, std::uint32_t block) noexcept
      : encoded(encoded), block(block) {
  }

  Result<void> Step(Validation& machine, TraversalStack<Validation>& stack) {
    if (!refs) {
      auto start = Start(machine);
      if (!start) {
        return start;
      }
    }
    if constexpr (PrepareMaps) {
      if (next != 0 && machine.prepared->size() != lookup.last_count) {
        const auto child_row = next - 1;
        if (child_row < 64) {
          lookup.child_mask |= std::uint64_t{1} << child_row;
        } else {
          lookup.has_high_children = true;
        }
        lookup.last_count = machine.prepared->size();
      }
    }
    if (next == count) {
      if constexpr (PrepareMaps) {
        if (lookup.rows != nullptr ||
            machine.prepared->size() != lookup.first_child) {
          PreparedBlock entry{
              .marker = PreparedBlock::kMarker,
              .has_high_children = lookup.has_high_children,
              .bytes = refs.bytes,
              .index = machine.prepared,
              .lookup = lookup.rows,
              .child_mask = lookup.child_mask,
          };
          auto inserted = machine.prepared->Insert(*machine.arena, entry);
          if (!inserted) {
            return inserted;
          }
        }
      }
      stack.Pop();
      return {};
    }
    const auto row = next++;
    if constexpr (kMap) {
      return MapEntry(machine, row);
    } else if constexpr (kSequence) {
      return SequenceElement(machine, row);
    } else if constexpr (kUnion) {
      return UnionBranch(machine);
    } else {
      return RecordField(machine, row);
    }
  }

  Result<void> Start(Validation& machine) {
    const auto base =
        static_cast<std::size_t>(encoded.data() - machine.index.payload.data());
    ViewIndexBlockKind kind = ViewIndexBlockKind::kRecords;
    auto region = encoded;
    if constexpr (kMap || kSequence) {
      if constexpr (kMap || IndexSequence<T>::kDynamic) {
        Reader length(encoded, base);
        auto size = length.Read<std::uint32_t>();
        if (!size) {
          return std::unexpected(size.error());
        }
        count = *size;
        region = length.remaining_bytes();
      } else {
        count = std::tuple_size_v<T>;
      }
      auto consume = machine.context.Consume(count);
      if (!consume) {
        return consume;
      }
      if constexpr (kFencedMap) {
        kind = ViewIndexBlockKind::kFences;
        constexpr auto stride =
            4 + ViewTraits<typename T::mapped_type>::kFixedSize;
        if (count > region.size() / stride || count * stride != region.size()) {
          return Validation::Invalid();
        }
      } else if constexpr (kMap) {
        if constexpr (kLeafMap) {
          kind = ViewIndexBlockKind::kOffsets;
        } else {
          kind = ViewIndexBlockKind::kMapEntries;
        }
      } else {
        kind = SequenceBlockKind<typename IndexSequence<T>::Element>();
      }
    } else if constexpr (kUnion) {
      Reader reader(encoded, base);
      auto size = reader.Read<std::uint32_t>();
      auto tag = reader.Read<std::uint8_t>();
      if (!size || !tag || *tag == 0 || *size != encoded.size() - 4) {
        return Validation::Invalid();
      }
      discriminator = *tag;
      count = 1;
      region = reader.remaining_bytes();
    } else {
      count = std::tuple_size_v<decltype(ViewIndexEncoding<T>::kFields)>;
      if constexpr (kMessage) {
        auto parsed = MessageIndex::Parse(encoded);
        if (!parsed) {
          return std::unexpected(
              Error{parsed.error().code, base + parsed.error().offset});
        }
        message = *parsed;
      }
    }
    auto slots = count + 1;
    if constexpr (kFencedMap) {
      slots = ViewIndexFenceCount(count);
    }
    auto found = machine.Block(block, kind, slots);
    if (!found) {
      return std::unexpected(found.error());
    }
    refs = *found;
    if constexpr (PrepareMaps) {
      lookup.first_child = machine.prepared->size();
      lookup.last_count = lookup.first_child;
      if constexpr (kMap) {
        if (count != 0) {
          using KeyView = typename ViewTraits<typename T::key_type>::Type;
          auto rows = machine.arena->template Emplace<MapLookup<KeyView>>();
          if (!rows) {
            return std::unexpected(rows.error());
          }
          auto reserved = (*rows)->Reserve(*machine.arena, count);
          if (!reserved) {
            return std::unexpected(reserved.error());
          }
          lookup.rows = *rows;
        }
      }
    }
    if constexpr (kFencedMap) {
      if constexpr (WireScalar<typename T::mapped_type>) {
        using Key = typename T::key_type;
        using Value = typename T::mapped_type;
        constexpr auto stride =
            4 + ViewTraits<Value>::kFixedSize;
        std::uint32_t previous = 0;
        for (std::size_t row = 0; row < count; ++row) {
          const auto* entry = region.data() + row * stride;
          Key key{};
          std::memcpy(&key, entry, 4);
          const auto order = FenceKey(key);
          if (machine.VerifyPayload() &&
              ((row != 0 && order <= previous) ||
                  (row % kViewIndexFenceStride == 0 &&
                      refs.Word(row / kViewIndexFenceStride) != order))) {
            return Validation::Invalid();
          }
          auto value = row;
          if constexpr (PrepareMaps && kLookupStoresValue<Key, Value>) {
            value = LoadOffset(entry + 4, 4);
          }
          if (!AddKey(key, value)) {
            return Validation::Invalid();
          }
          previous = order;
        }
        count = 0;
      }
    }
    if constexpr (kMessage) {
      const auto payload_end = base + 4 + message->payload_size();
      if (refs.Word(count) != payload_end ||
          refs.Word(count, 1) != kNoViewIndexBlock) {
        return Validation::Invalid();
      }
    } else if constexpr (!kFencedMap) {
      const auto first = static_cast<std::size_t>(
          region.data() - machine.index.payload.data());
      if (refs.Word(0) != first || refs.Word(count) != first + region.size()) {
        return Validation::Invalid();
      }
    }
    return {};
  }

  Result<void> MapEntry(Validation& machine, std::size_t row) {
    using Key = typename T::key_type;
    if constexpr (kFencedMap) {
      constexpr auto stride =
          4 + ViewTraits<typename T::mapped_type>::kFixedSize;
      const auto entry = encoded.subspan(4 + row * stride, stride);
      Key key{};
      std::memcpy(&key, entry.data(), 4);
      const auto order = FenceKey(key);
      if (machine.VerifyPayload() &&
          ((row != 0 && order <= previous_integer) ||
              (row % kViewIndexFenceStride == 0 &&
                  refs.Word(row / kViewIndexFenceStride) != order))) {
        return Validation::Invalid();
      }
      if (!AddKey(key, row)) {
        return Validation::Invalid();
      }
      previous_integer = order;
      return machine.template Visit<typename T::mapped_type>(
          entry.subspan(4), kNoViewIndexBlock);
    } else {
      auto entry = machine.Slice(encoded, refs.Word(row), refs.Word(row + 1));
      if (!entry) {
        return Validation::Invalid();
      }
      Reader key_reader(*entry,
          static_cast<std::size_t>(
              entry->data() - machine.index.payload.data()));
      auto key = ViewTraits<Key>::Read(key_reader, machine.context);
      if (!key) {
        return Validation::Invalid();
      }
      if (machine.VerifyPayload() && row != 0 &&
          !(ViewTraits<Key>::FromValidated(previous) < *key)) {
        return Validation::Invalid();
      }
      if (!AddKey(*key, row)) {
        return Validation::Invalid();
      }
      previous = entry->first(entry->size() - key_reader.remaining());
      std::uint32_t child = kNoViewIndexBlock;
      if constexpr (!kLeafMap) {
        const auto value_offset = static_cast<std::size_t>(
            key_reader.remaining_bytes().data() - machine.index.payload.data());
        if (refs.Word(row, 1) != value_offset) {
          return Validation::Invalid();
        }
        child = refs.ChildOffset(machine.index.data, row, 2);
      }
      return machine.template Visit<typename T::mapped_type>(
          key_reader.remaining_bytes(), child);
    }
  }

  template <typename Key>
  bool AddKey(const Key& key, std::size_t row) noexcept {
    if constexpr (PrepareMaps) {
      if (lookup.rows != nullptr) {
        return static_cast<MapLookup<Key>*>(lookup.rows)
            ->Insert(key, static_cast<std::uint32_t>(row));
      }
    }
    return true;
  }

  Result<void> SequenceElement(Validation& machine, std::size_t row) {
    using Element = typename IndexSequence<T>::Element;
    auto value = machine.Slice(encoded, refs.Word(row), refs.Word(row + 1));
    if (!value) {
      return std::unexpected(value.error());
    }
    std::uint32_t child = kNoViewIndexBlock;
    if constexpr (HasViewIndexBlock<Element>()) {
      child = refs.ChildOffset(machine.index.data, row, 1);
    }
    return machine.template Visit<Element>(*value, child);
  }

  Result<void> UnionBranch(Validation& machine) {
    using Variant = decltype(std::declval<T>().value);
    static constexpr auto& tags = ViewIndexEncoding<T>::kTags;
    const auto branch = std::ranges::find(tags, discriminator);
    if (branch == tags.end()) {
      if (refs.Word(0, 1) != kNoViewIndexBlock) {
        return Validation::Invalid();
      }
      return machine.context.Consume(encoded.size() - 5);
    }
    const auto alternative = static_cast<std::size_t>(branch - tags.begin());
    return DispatchTraversalIndex<tags.size()>(alternative, [&](auto index) {
      using Value = std::variant_alternative_t<decltype(index)::value, Variant>;
      return machine.template Visit<Value>(
          encoded.subspan(5), refs.ChildOffset(machine.index.data, 0, 1));
    });
  }

  Result<void> RecordField(Validation& machine, std::size_t row) {
    auto& fields = ViewIndexEncoding<T>::kFields;
    return VisitTraversalField(fields, row, [&](auto field) -> Result<void> {
      const auto offset = refs.Word(row);
      const auto child = refs.ChildOffset(machine.index.data, row, 1);
      if constexpr (!decltype(field)::kEnabled) {
        if (offset != kNoViewIndexBlock || child != kNoViewIndexBlock) {
          return Validation::Invalid();
        }
        return {};
      } else {
        using Member =
            std::remove_cvref_t<decltype(field.Get(std::declval<const T&>()))>;
        if constexpr (kMessage) {
          auto bytes = message->Field(field.kTag);
          if (!bytes) {
            if (offset != kNoViewIndexBlock || child != kNoViewIndexBlock) {
              return Validation::Invalid();
            }
            return {};
          }
          if (bytes->data() - machine.index.payload.data() != offset) {
            return Validation::Invalid();
          }
          using Value = std::remove_cvref_t<decltype(*std::declval<Member&>())>;
          return machine.template Visit<Value>(*bytes, child);
        } else {
          auto bytes = machine.Slice(encoded, offset, refs.Word(row + 1));
          if (!bytes) {
            return std::unexpected(bytes.error());
          }
          return machine.template Visit<Member>(*bytes, child);
        }
      }
    });
  }

  std::span<const std::byte> encoded;
  std::uint32_t block;
  PortableBlock refs;
  std::size_t count = 0;
  std::size_t next = 0;
  BEBOP_NO_UNIQUE_ADDRESS std::conditional_t<kMap && !kFencedMap,
      std::span<const std::byte>,
      EmptyFrameField>
      previous{};
  BEBOP_NO_UNIQUE_ADDRESS std::conditional_t<kMessage,
      std::optional<MessageIndex>,
      EmptyFrameField>
      message{};
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<kUnion, std::uint8_t, EmptyFrameField>
          discriminator{};
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<kFencedMap, std::uint32_t, EmptyFrameField>
          previous_integer{};
  BEBOP_NO_UNIQUE_ADDRESS std::
      conditional_t<PrepareMaps, LookupState, EmptyFrameField>
          lookup{};
};

template <typename T, bool PrepareMaps = false>
Result<void> ValidatePortableIndex(const PortableIndex& index,
    DecodeOptions options,
    LookupArena* arena = nullptr,
    PreparedIndex* prepared = nullptr,
    bool checked = true) {
  Traversal context(options);
  return WithTraversalStorage(
      context, [&](std::span<std::byte> scratch) -> Result<void> {
        IndexValidation<PrepareMaps> validation(
            index, context, scratch, arena, prepared, checked);
        auto root = validation.template Visit<T>(index.payload, index.root);
        if (!root) {
          return root;
        }
        auto result = validation.stack.Run(validation);
        if (!result) {
          return result;
        }
        if (validation.next_block != index.data.size() ||
            validation.blocks != index.count) {
          return IndexValidation<PrepareMaps>::Invalid();
        }
        return {};
      });
}

template <bool PrepareMaps>
template <typename T>
Result<ViewIndexRef> IndexValidation<PrepareMaps>::Prepare(
    const PortableIndex& index,
    MapLookupStorage& storage,
    DecodeOptions options,
    bool checked) noexcept {
  if (storage.occupied_) {
    return Invalid();
  }
  auto result = ValidatePortableIndex<T, true>(
      index, options, &storage.arena_, &storage.prepared_, checked);
  if (!result) {
    storage.Reset();
    return std::unexpected(result.error());
  }
  storage.occupied_ = true;
  if (index.root == kNoViewIndexBlock) {
    return ViewIndexRef{};
  }
  if (const auto* root =
          storage.prepared_.Find(index.data.data() + index.root)) {
    return ViewIndexRef{root};
  }
  return index.Ref(index.root);
}

template <typename T, std::size_t Position>
auto ReadViewField(
    std::span<const std::byte> encoded, ViewIndexRef index) noexcept {
  using Fields = std::remove_cvref_t<decltype(IndexRecordFields<T>::kFields)>;
  using Field = std::tuple_element_t<Position, Fields>;
  constexpr auto slot =
      IndexChildCount<Fields>(std::make_index_sequence<Position>{});
  const auto bytes =
      index.Range(encoded, Position, ViewIndexBlockKind::kRecords);
  if constexpr (Field::kHasIndex) {
    return MakeView<typename Field::Value>(
        bytes, index.Child(slot, Position, ViewIndexBlockKind::kRecords));
  } else {
    return MakeView<typename Field::Value>(bytes);
  }
}

template <typename T>
Result<typename ViewTraits<T>::Type> IndexView(
    typename ViewTraits<T>::Type view,
    IndexBuffer& buffer,
    DecodeOptions options = {}) noexcept {
  if (view.encoded().size() > options.max_bytes) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }
  if constexpr (!IndexTraits<T>::kEnabled) {
    if constexpr (ViewTraits<T>::kFixed) {
      Traversal context(options);
      auto fixed =
          AccountFixed<ViewFixedDepth<T>(), ViewFixedElements<T>()>(context);
      if (!fixed) {
        return std::unexpected(fixed.error());
      }
    }
    return view;
  } else {
    auto index = BuildViewIndex(buffer,
        view.encoded(),
        options,
        [&](IndexTraversal& machine, Reader& reader, IndexLink link) {
          return machine.template Visit<T>(reader, link);
        });
    if (!index) {
      return std::unexpected(index.error());
    }
    return MakeView<T>(view.encoded(), *index);
  }
}

template <typename T>
Result<typename ViewTraits<T>::Type> IndexTraversal::Prepare(
    std::span<const std::byte> encoded,
    MapLookupStorage& storage,
    DecodeOptions options) noexcept {
  if (storage.occupied_) {
    return std::unexpected(Error{ErrorCode::kInvalidMessage});
  }
  if constexpr (!IndexTraits<T>::kEnabled) {
    auto view = ParseView<T>(encoded, options);
    if (view) {
      storage.occupied_ = true;
    }
    return view;
  } else {
    Traversal context(options);
    auto index = WithTraversalStorage(
        context, [&](std::span<std::byte> scratch) -> Result<ViewIndexRef> {
          IndexTraversal machine(storage.arena_, context, scratch);
          Reader reader(encoded);
          std::size_t root = kNoIndex;
          auto pushed =
              machine.template Visit<T>(reader, IndexLink{nullptr, &root});
          if (!pushed) {
            return std::unexpected(pushed.error());
          }
          auto indexed = machine.stack.Run(machine);
          if (!indexed) {
            return std::unexpected(indexed.error());
          }
          if (reader.remaining() != 0) {
            return std::unexpected(
                Error{ErrorCode::kTrailingData, reader.absolute_position()});
          }
          if (root == kNoIndex) {
            return ViewIndexRef{};
          }
          return ViewIndexRef{reinterpret_cast<const void*>(root)};
        });
    if (!index) {
      storage.Reset();
      return std::unexpected(index.error());
    }
    storage.occupied_ = true;
    return MakeView<T>(encoded, *index);
  }
}

template <typename T>
[[nodiscard]] Result<typename ViewTraits<T>::Type> ParseIndexedView(
    BorrowedBytes packet,
    IndexInput input,
    DecodeOptions options) noexcept {
  const auto encoded = packet.bytes;
  if (encoded.size() > options.max_bytes) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }
  if (!input.has_index() && input.map_lookup != nullptr) {
    return IndexTraversal::Prepare<T>(
        encoded, *input.map_lookup, options);
  }
  if constexpr (requires { Codec<T>::kViewIndexId; }) {
    auto index = PortableIndex::Open(
        input.bytes(), encoded, Codec<T>::kViewIndexId);
    if (!index) {
      return std::unexpected(index.error());
    }
    const bool checked = input.validation == ViewIndexValidation::kChecked;
    if (input.map_lookup != nullptr) {
      auto prepared = IndexValidation<true>::Prepare<T>(*index,
          *input.map_lookup,
          options,
          checked);
      if (!prepared) {
        return std::unexpected(prepared.error());
      }
      return MakeView<T>(encoded, *prepared);
    }
    if (checked) {
      auto result = ValidatePortableIndex<T>(*index, options);
      if (!result) {
        return std::unexpected(result.error());
      }
    }
    return MakeView<T>(encoded, index->Ref(index->root));
  }
  return std::unexpected(Error{ErrorCode::kInvalidMessage});
}

}  // namespace bebop::internal

namespace bebop {

//! Borrow an encoded record and its view index.
//! Keep both byte buffers alive and immutable while using the returned view.
template <typename T>
[[nodiscard]] Result<typename internal::ViewTraits<T>::Type> ParseView(
    internal::BorrowedBytes packet, IndexInput input) noexcept {
  return internal::ParseIndexedView<T>(packet, input, {});
}

//! Validate an indexed view against explicit decode limits.
template <typename T>
[[nodiscard]] Result<typename internal::ViewTraits<T>::Type> ParseView(
    internal::BorrowedBytes packet,
    IndexInput input,
    DecodeOptions options) noexcept {
  input.validation = ViewIndexValidation::kChecked;
  return internal::ParseIndexedView<T>(packet, input, options);
}

template <typename T>
Result<ArrayView<T>> ArrayView<T>::Index(
    IndexBuffer& buffer, DecodeOptions options) const noexcept {
  if (encoded_.size() > options.max_bytes) {
    return std::unexpected(Error{ErrorCode::kOverflow});
  }
  if constexpr (internal::ViewTraits<T>::kFixed) {
    internal::Traversal context(options);
    auto scope = context.Enter();
    if (!scope) {
      return std::unexpected(scope.error());
    }
    auto consumed = context.Consume(count_);
    if (!consumed) {
      return std::unexpected(consumed.error());
    }
    auto fixed = internal::AccountFixed<internal::ViewFixedDepth<T>(),
        internal::ViewFixedElements<T>()>(context, count_);
    if (!fixed) {
      return std::unexpected(fixed.error());
    }
    return *this;
  }
  auto extent = count_;
  if (prefix_size_ != 0) {
    extent = std::dynamic_extent;
  }
  auto index = internal::BuildViewIndex(buffer,
      encoded_,
      options,
      [&](internal::IndexTraversal& machine,
          Reader& reader,
          internal::IndexLink link) -> Result<bool> {
        auto pushed =
            machine.stack.template Push<internal::SequenceIndexFrame<T>>(
                reader, link, extent);
        if (!pushed) {
          return std::unexpected(pushed.error());
        }
        return true;
      });
  if (!index) {
    return std::unexpected(index.error());
  }
  auto view = *this;
  view.index_ = *index;
  return view;
}

}  // namespace bebop

namespace bebop::reflection {

enum class TypeKind {
  kBool,
  kByte,
  kInt8,
  kInt16,
  kUint16,
  kInt32,
  kUint32,
  kInt64,
  kUint64,
  kInt128,
  kUint128,
  kFloat16,
  kFloat32,
  kFloat64,
  kBfloat16,
  kString,
  kUuid,
  kTimestamp,
  kDuration,
  kArray,
  kFixedArray,
  kMap,
  kDefined,
};

enum class DefinitionKind {
  kEnum,
  kStruct,
  kMessage,
  kUnion,
};

enum class Visibility {
  kDefault,
  kExport,
  kLocal,
};

struct Definition;

//! Wire type information independent of C++ storage layout
struct Type {
  TypeKind kind;
  std::uint32_t scalar_size = 0;
  std::uint32_t extent = 0;
  const Type* element = nullptr;
  const Type* key = nullptr;
  const Type* value = nullptr;
  const Definition* definition = nullptr;

  //! Fixed wire size, or zero for variable-sized values
  constexpr std::uint32_t FixedSize() const noexcept;
};

//! Exact signed-magnitude representation of a decorator integer
struct Integer {
  UInt128 magnitude;
  bool negative = false;
};

//! Decorator value and optional unexpanded source text
struct Literal {
  std::variant<std::monostate,
      bool,
      Integer,
      double,
      std::string_view,
      Uuid,
      std::span<const std::byte>,
      Timestamp,
      Duration>
      value;
  std::string_view raw_text;
};

struct Argument {
  std::string_view name;
  Literal value;
};

struct Decorator {
  std::string_view name;
  std::span<const Argument> arguments;
  std::span<const Argument> exports;
};

struct Field {
  std::string_view name;
  std::string_view cpp_name;
  std::string_view documentation;
  const Type* type;
  std::uint8_t tag = 0;
  std::span<const Decorator> decorators;
};

struct EnumMember {
  std::string_view name;
  std::string_view cpp_name;
  std::string_view documentation;
  std::uint64_t value_bits;
  std::span<const Decorator> decorators;
};

struct Branch {
  std::string_view name;
  std::string_view cpp_name;
  std::string_view documentation;
  const Type* type;
  std::uint8_t discriminator;
  std::span<const Decorator> decorators;
};

//! Schema definition and its generated C++ representation
struct Definition {
  std::string_view name;
  std::string_view full_name;
  std::string_view cpp_name;
  std::string_view documentation;
  DefinitionKind kind;
  Visibility visibility = Visibility::kDefault;
  std::uint32_t fixed_size = 0;
  bool is_mutable = false;
  bool is_flags = false;
  bool is_borrowed = false;
  bool is_view = false;
  const Type* underlying_type = nullptr;
  std::span<const Field> fields{};
  std::span<const EnumMember> members{};
  std::span<const Branch> branches{};
  std::span<const Definition* const> nested{};
  std::span<const Decorator> decorators{};
};

constexpr std::uint32_t Type::FixedSize() const noexcept {
  if (kind == TypeKind::kDefined) {
    return definition->fixed_size;
  }
  if (kind == TypeKind::kFixedArray) {
    const auto size = element->FixedSize();
    if (size == 0 ||
        extent > std::numeric_limits<std::uint32_t>::max() / size) {
      return 0;
    }
    return size * extent;
  }
  return scalar_size;
}

//! Reflection traits specialized by generated headers
template <typename T>
struct Traits;

template <typename T>
concept Reflected = requires { Traits<std::remove_cvref_t<T>>::kDefinition; };

template <typename T>
struct TypeMetadata {
  static inline constexpr Type kType{
      .kind = TypeKind::kDefined, .definition = &Traits<T>::kDefinition};
};

template <TypeKind Kind, std::uint32_t Size>
struct ScalarType {
  static inline constexpr Type kType{.kind = Kind, .scalar_size = Size};
};

template <>
struct TypeMetadata<bool> : ScalarType<TypeKind::kBool, 1> {};

template <>
struct TypeMetadata<std::uint8_t> : ScalarType<TypeKind::kByte, 1> {};

template <>
struct TypeMetadata<std::int8_t> : ScalarType<TypeKind::kInt8, 1> {};

template <>
struct TypeMetadata<std::int16_t> : ScalarType<TypeKind::kInt16, 2> {};

template <>
struct TypeMetadata<std::uint16_t> : ScalarType<TypeKind::kUint16, 2> {};

template <>
struct TypeMetadata<std::int32_t> : ScalarType<TypeKind::kInt32, 4> {};

template <>
struct TypeMetadata<std::uint32_t> : ScalarType<TypeKind::kUint32, 4> {};

template <>
struct TypeMetadata<std::int64_t> : ScalarType<TypeKind::kInt64, 8> {};

template <>
struct TypeMetadata<std::uint64_t> : ScalarType<TypeKind::kUint64, 8> {};

template <>
struct TypeMetadata<Int128> : ScalarType<TypeKind::kInt128, 16> {};

template <>
struct TypeMetadata<UInt128> : ScalarType<TypeKind::kUint128, 16> {};

template <>
struct TypeMetadata<Float16> : ScalarType<TypeKind::kFloat16, 2> {};

template <>
struct TypeMetadata<float> : ScalarType<TypeKind::kFloat32, 4> {};

template <>
struct TypeMetadata<double> : ScalarType<TypeKind::kFloat64, 8> {};

template <>
struct TypeMetadata<BFloat16> : ScalarType<TypeKind::kBfloat16, 2> {};

template <>
struct TypeMetadata<Uuid> : ScalarType<TypeKind::kUuid, 16> {};

template <>
struct TypeMetadata<Timestamp> : ScalarType<TypeKind::kTimestamp, 16> {};

template <>
struct TypeMetadata<Duration> : ScalarType<TypeKind::kDuration, 12> {};

template <typename Traits, typename Allocator>
struct TypeMetadata<std::basic_string<char, Traits, Allocator>>
    : ScalarType<TypeKind::kString, 0> {};

template <>
struct TypeMetadata<std::string_view> : ScalarType<TypeKind::kString, 0> {};

template <typename T>
struct TypeMetadata<std::optional<T>> : TypeMetadata<T> {};

template <typename T>
struct TypeMetadata<T*> : TypeMetadata<std::remove_const_t<T>> {};

template <typename T, typename Allocator>
struct TypeMetadata<std::vector<T, Allocator>> {
  static inline constexpr Type kType{
      .kind = TypeKind::kArray, .element = &TypeMetadata<T>::kType};
};

template <typename T, std::size_t N>
struct TypeMetadata<std::array<T, N>> {
  static inline constexpr Type kType{.kind = TypeKind::kFixedArray,
      .extent = static_cast<std::uint32_t>(N),
      .element = &TypeMetadata<T>::kType};
};

template <typename T, std::size_t N>
struct TypeMetadata<std::span<T, N>> {
  static inline constexpr Type kType = [] {
    if constexpr (N == std::dynamic_extent) {
      return Type{.kind = TypeKind::kArray,
          .element = &TypeMetadata<std::remove_const_t<T>>::kType};
    } else {
      return Type{.kind = TypeKind::kFixedArray,
          .extent = static_cast<std::uint32_t>(N),
          .element = &TypeMetadata<std::remove_const_t<T>>::kType};
    }
  }();
};

template <typename T>
struct TypeMetadata<Array<T>> : TypeMetadata<std::span<const T>> {};

template <typename Key, typename Value>
struct MapType {
  static inline constexpr Type kType{.kind = TypeKind::kMap,
      .key = &TypeMetadata<Key>::kType,
      .value = &TypeMetadata<Value>::kType};
};

template <typename Key, typename Value, MapOrder Order>
struct TypeMetadata<Map<Key, Value, Order>> : MapType<Key, Value> {};

template <typename Key, typename Value, typename Compare, typename Allocator>
struct TypeMetadata<std::map<Key, Value, Compare, Allocator>>
    : MapType<Key, Value> {};

template <typename Key,
    typename Value,
    typename Hasher,
    typename Equal,
    typename Allocator>
struct TypeMetadata<std::unordered_map<Key, Value, Hasher, Equal, Allocator>>
    : MapType<Key, Value> {};

template <typename Key, typename Value>
struct TypeMetadata<MapRef<Key, Value>> : MapType<Key, Value> {};

template <typename T>
constexpr const Type& TypeOf() noexcept {
  return TypeMetadata<std::remove_cvref_t<T>>::kType;
}

template <auto Member, bool Optional, std::size_t Index>
struct Accessor {
  static constexpr bool kOptional = Optional;
  static constexpr std::size_t kIndex = Index;

  template <typename T>
  constexpr decltype(auto) Get(T&& value) const {
    return std::invoke(Member, std::forward<T>(value));
  }
};

}  // namespace bebop::reflection

namespace bebop {

//! Inspect the schema definition of a generated type
template <reflection::Reflected T>
constexpr const reflection::Definition& Describe() noexcept {
  return reflection::Traits<std::remove_cvref_t<T>>::kDefinition;
}

template <reflection::Reflected T>
constexpr const reflection::Definition& Describe(const T&) noexcept {
  return Describe<T>();
}

//! Visit fields in schema declaration order, including absent message fields
//! The callback receives field metadata and its typed value.
template <reflection::Reflected T, typename Visitor>
  requires requires { reflection::Traits<std::remove_cvref_t<T>>::kFields; }
constexpr void VisitFields(T&& value, Visitor&& visitor) {
  using Metadata = reflection::Traits<std::remove_cvref_t<T>>;
  std::apply(
      [&](const auto&... field) {
        (std::invoke(visitor,
             Metadata::kFieldData[field.kIndex],
             field.Get(std::forward<T>(value))),
            ...);
      },
      Metadata::kFields);
}

//! Visit present message fields and all struct fields in declaration order
//! Present optional fields are unwrapped before invoking the callback.
template <reflection::Reflected T, typename Visitor>
  requires requires { reflection::Traits<std::remove_cvref_t<T>>::kFields; }
constexpr void VisitPresentFields(T&& value, Visitor&& visitor) {
  using Metadata = reflection::Traits<std::remove_cvref_t<T>>;
  auto visit = [&](const auto& field) {
    auto&& item = field.Get(std::forward<T>(value));
    const auto& metadata = Metadata::kFieldData[field.kIndex];
    if constexpr (std::remove_cvref_t<decltype(field)>::kOptional) {
      if (item) {
        std::invoke(visitor, metadata, *item);
      }
    } else {
      std::invoke(visitor, metadata, std::forward<decltype(item)>(item));
    }
  };
  std::apply(
      [&](const auto&... field) {
        (visit(field), ...);
      },
      Metadata::kFields);
}

//! Visit the active union branch with its typed payload
//! Branch metadata is null for an unknown discriminator.
template <reflection::Reflected T, typename Visitor>
  requires requires { reflection::Traits<std::remove_cvref_t<T>>::kValue; }
constexpr decltype(auto) VisitUnion(T&& value, Visitor&& visitor) {
  using Metadata = reflection::Traits<std::remove_cvref_t<T>>;
  decltype(auto) variant =
      std::invoke(Metadata::kValue, std::forward<T>(value));
  const reflection::Branch* branch = nullptr;
  if (variant.index() < Metadata::kBranches.size()) {
    branch = &Metadata::kBranches[variant.index()];
  }
  return std::visit(
      [&](auto&& payload) -> decltype(auto) {
        return std::invoke(
            visitor, branch, std::forward<decltype(payload)>(payload));
      },
      std::forward<decltype(variant)>(variant));
}

//! Find the schema name of an exactly matching enum member
template <typename T>
  requires std::is_enum_v<T> && reflection::Reflected<T>
constexpr std::optional<std::string_view> EnumName(T value) noexcept {
  using Metadata = reflection::Traits<T>;
  for (std::size_t index = 0; index < Metadata::kValues.size(); ++index) {
    if (Metadata::kValues[index] == value) {
      return Metadata::kMembers[index].name;
    }
  }
  return std::nullopt;
}

//! Find an enum member by its schema name
template <typename T>
  requires std::is_enum_v<T> && reflection::Reflected<T>
constexpr std::optional<T> EnumValue(std::string_view name) noexcept {
  using Metadata = reflection::Traits<T>;
  for (std::size_t index = 0; index < Metadata::kValues.size(); ++index) {
    if (Metadata::kMembers[index].name == name) {
      return Metadata::kValues[index];
    }
  }
  return std::nullopt;
}

}  // namespace bebop

#undef BEBOP_NO_UNIQUE_ADDRESS

#if defined(__clang__) || defined(__GNUC__)
#pragma GCC diagnostic pop
#elif defined(_MSC_VER)
#pragma warning(pop)
#endif

#endif  // BEBOP_HPP_
