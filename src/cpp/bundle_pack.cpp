// LaVista: A Modern Platform for C++ Desktop Apps.
//
// Copyright (C) 2026 I-A-S (ias@iasoft.dev)
// Copyright (C) 2026 IASoft (PVT) LTD (contact@iasoft.dev)
//
// Licensed under the Apache License, Version 2.0 (the "License");
// you may not use this file except in compliance with the License.
// You may obtain a copy of the License at
//
// http://www.apache.org/licenses/LICENSE-2.0
//
// Unless required by applicable law or agreed to in writing, software
// distributed under the License is distributed on an "AS IS" BASIS,
// WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
// See the License for the specific language governing permissions and
// limitations under the License.

module;

#include <auxid/macros.hpp>

#include <utility> // std::move

module lavista.internal;

AU_PROFILE(strict);

namespace lavista::_internal
{
  namespace
  {
    // .lvpack layout (see tools/lvpack.py). All integers little-endian, all
    // offsets absolute from the start of the image.
    constexpr StringView LVPACK_MAGIC = "LVPK";
    constexpr u32 LVPACK_VERSION = 1;
    constexpr usize LVPACK_HEADER_SIZE = 12;  // magic(4) + version(4) + count(4)
    constexpr usize LVPACK_INDEX_ENTRY_SIZE = 24;  // 6 * u32

    /// @pre @p at + 4 is not past the end of @p bytes.
    auto read_u32_le(Span<const u8> bytes, usize at) -> u32
    {
      return static_cast<u32>(bytes[at]) | (static_cast<u32>(bytes[at + 1]) << 8) |
             (static_cast<u32>(bytes[at + 2]) << 16) | (static_cast<u32>(bytes[at + 3]) << 24);
    }

    AU_TRUSTED("a char may read any byte, and the text is as long as the bytes")
    auto text_of(Span<const u8> AU_IN(a) bytes) -> StringView AU_IN(a)
    {
      return StringView(reinterpret_cast<const char *>(bytes.data()), bytes.size());
    }

    // Global active pack (see header). Raw pointer: the BundlePack is owned by
    // Window::create's caller state / a static in the app; this only observes it.
    BundlePack *g_active_bundle_pack = nullptr;
  } // namespace

  AU_TRUSTED("only the main thread creates windows, and it sets this before a window can ask for a file")
  auto set_active_bundle_pack(BundlePack *pack) -> void
  {
    g_active_bundle_pack = pack;
  }

  AU_TRUSTED("only the main thread creates windows, and it sets this before a window can ask for a file")
  auto active_bundle_pack() -> BundlePack *
  {
    return g_active_bundle_pack;
  }

  auto BundlePack::parse(Span<const u8> AU_IN(static) image) -> Result<BundlePack>
  {
    const usize size = image.size();
    if (size < LVPACK_HEADER_SIZE)
    {
      return fail(Status::ParseError, "lvpack: image too small for header ({} bytes)", size);
    }
    if (text_of(image.first(LVPACK_MAGIC.size())) != LVPACK_MAGIC)
    {
      return fail(Status::ParseError, "lvpack: bad magic");
    }
    const u32 version = read_u32_le(image, 4);
    if (version != LVPACK_VERSION)
    {
      return fail(Status::Unsupported, "lvpack: unsupported version {}", version);
    }
    const u32 count = read_u32_le(image, 8);
    // Index must fit. Use 64-bit math so a hostile count can't wrap.
    const u64 index_end = static_cast<u64>(LVPACK_HEADER_SIZE) + static_cast<u64>(count) * LVPACK_INDEX_ENTRY_SIZE;
    if (index_end > size)
    {
      return fail(Status::ParseError, "lvpack: truncated index ({} entries)", count);
    }

    BundlePack pack;
    pack.entries_.reserve(count);
    for (u32 i = 0; i < count; ++i)
    {
      const usize rec = LVPACK_HEADER_SIZE + static_cast<usize>(i) * LVPACK_INDEX_ENTRY_SIZE;
      const u32 path_off = read_u32_le(image, rec);
      const u32 path_len = read_u32_le(image, rec + 4);
      const u32 mime_off = read_u32_le(image, rec + 8);
      const u32 mime_len = read_u32_le(image, rec + 12);
      const u32 data_off = read_u32_le(image, rec + 16);
      const u32 data_len = read_u32_le(image, rec + 20);

      // Every referenced range must lie within the image (64-bit to avoid wrap).
      const u64 path_end = static_cast<u64>(path_off) + path_len;
      const u64 mime_end = static_cast<u64>(mime_off) + mime_len;
      const u64 data_end = static_cast<u64>(data_off) + data_len;
      if (path_end > size || mime_end > size || data_end > size)
      {
        return fail(Status::ParseError, "lvpack: entry {} range out of bounds", i);
      }

      String key(text_of(image.subspan(path_off, path_len)));
      const BundlePackEntry entry{.data = image.subspan(data_off, data_len),
                                  .mime = text_of(image.subspan(mime_off, mime_len))};
      pack.entries_.insert_if_absent(std::move(key), entry);
    }
    return pack;
  }

  auto BundlePack::lookup(StringView path) const -> const BundlePackEntry *
  {
    // au HashMap::find returns a pointer to the value (nullptr if absent).
    return entries_.find(String(path));
  }
} // namespace lavista::_internal
