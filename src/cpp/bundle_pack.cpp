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

#include <cstring>
#include <utility> // std::move

module lavista.internal;

namespace LaVista::_internal
{
  namespace
  {
    // .lvpack layout (see tools/lvpack.py). All integers little-endian, all
    // offsets absolute from the start of the image.
    constexpr u8 LVPACK_MAGIC[4] = {'L', 'V', 'P', 'K'};
    constexpr u32 LVPACK_VERSION = 1;
    constexpr usize LVPACK_HEADER_SIZE = 12;  // magic(4) + version(4) + count(4)
    constexpr usize LVPACK_INDEX_ENTRY_SIZE = 24;  // 6 * u32

    auto read_u32_le(const u8 *p) -> u32
    {
      return static_cast<u32>(p[0]) | (static_cast<u32>(p[1]) << 8) | (static_cast<u32>(p[2]) << 16) |
             (static_cast<u32>(p[3]) << 24);
    }

    // Global active pack (see header). Raw pointer: the BundlePack is owned by
    // create_window's caller state / a static in the app; this only observes it.
    BundlePack *g_active_bundle_pack = nullptr;
  } // namespace

  auto set_active_bundle_pack(BundlePack *pack) -> void { g_active_bundle_pack = pack; }
  auto active_bundle_pack() -> BundlePack * { return g_active_bundle_pack; }

  auto BundlePack::parse(const u8 *data, usize size) -> Result<BundlePack>
  {
    if (data == nullptr || size < LVPACK_HEADER_SIZE)
    {
      return fail("lvpack: image too small for header ({} bytes)", size);
    }
    if (std::memcmp(data, LVPACK_MAGIC, sizeof(LVPACK_MAGIC)) != 0)
    {
      return fail("lvpack: bad magic");
    }
    const u32 version = read_u32_le(data + 4);
    if (version != LVPACK_VERSION)
    {
      return fail("lvpack: unsupported version {}", version);
    }
    const u32 count = read_u32_le(data + 8);
    // Index must fit. Use 64-bit math so a hostile count can't wrap.
    const u64 index_end = static_cast<u64>(LVPACK_HEADER_SIZE) + static_cast<u64>(count) * LVPACK_INDEX_ENTRY_SIZE;
    if (index_end > size)
    {
      return fail("lvpack: truncated index ({} entries)", count);
    }

    BundlePack pack;
    pack.entries_.reserve(count);
    for (u32 i = 0; i < count; ++i)
    {
      const u8 *rec = data + LVPACK_HEADER_SIZE + static_cast<usize>(i) * LVPACK_INDEX_ENTRY_SIZE;
      const u32 path_off = read_u32_le(rec + 0);
      const u32 path_len = read_u32_le(rec + 4);
      const u32 mime_off = read_u32_le(rec + 8);
      const u32 mime_len = read_u32_le(rec + 12);
      const u32 data_off = read_u32_le(rec + 16);
      const u32 data_len = read_u32_le(rec + 20);

      // Every referenced range must lie within the image (64-bit to avoid wrap).
      const u64 path_end = static_cast<u64>(path_off) + path_len;
      const u64 mime_end = static_cast<u64>(mime_off) + mime_len;
      const u64 data_end = static_cast<u64>(data_off) + data_len;
      if (path_end > size || mime_end > size || data_end > size)
      {
        return fail("lvpack: entry {} range out of bounds", i);
      }

      String key;
      key.assign(StringView(reinterpret_cast<const char *>(data + path_off), path_len));
      BundlePackEntry entry;
      entry.data = data + data_off;
      entry.len = data_len;
      entry.mime = reinterpret_cast<const char *>(data + mime_off);
      entry.mime_len = mime_len;
      pack.entries_.insert_if_absent(std::move(key), entry);
    }
    return pack;
  }

  auto BundlePack::lookup(StringView path) const -> const BundlePackEntry *
  {
    // au HashMap::find returns a pointer to the value (nullptr if absent).
    return entries_.find(String(path));
  }
} // namespace LaVista::_internal
