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

#include <cstring>
#include <string_view>

import auxid;
import auxid.test;
import lavista.internal;

using namespace au;

namespace
{
  using LaVista::_internal::BundlePack;
  using LaVista::_internal::BundlePackEntry;

  struct PackSpec
  {
    std::string_view path;
    std::string_view mime;
    std::string_view data;
  };

  auto append_u32_le(Vec<u8> &out, u32 v) -> void
  {
    out.push_back(static_cast<u8>(v & 0xFFu));
    out.push_back(static_cast<u8>((v >> 8) & 0xFFu));
    out.push_back(static_cast<u8>((v >> 16) & 0xFFu));
    out.push_back(static_cast<u8>((v >> 24) & 0xFFu));
  }

  auto write_u32_le(Vec<u8> &out, usize offset, u32 v) -> void
  {
    out[offset + 0] = static_cast<u8>(v & 0xFFu);
    out[offset + 1] = static_cast<u8>((v >> 8) & 0xFFu);
    out[offset + 2] = static_cast<u8>((v >> 16) & 0xFFu);
    out[offset + 3] = static_cast<u8>((v >> 24) & 0xFFu);
  }

  auto append_bytes(Vec<u8> &out, std::string_view bytes) -> void
  {
    for (const char ch : bytes)
    {
      out.push_back(static_cast<u8>(ch));
    }
  }

  auto build_lvpack(const Vec<PackSpec> &specs) -> Vec<u8>
  {
    constexpr usize header_size = 12;
    constexpr usize entry_size = 24;
    const usize index_size = specs.size() * entry_size;

    Vec<u8> string_blob;
    Vec<u8> data_blob;

    struct Offsets
    {
      u32 path_off;
      u32 path_len;
      u32 mime_off;
      u32 mime_len;
      u32 data_off_rel;
      u32 data_len;
    };
    Vec<Offsets> offsets;
    offsets.reserve(specs.size());

    for (const PackSpec &s : specs)
    {
      const u32 path_off = static_cast<u32>(header_size + index_size + string_blob.size());
      const u32 path_len = static_cast<u32>(s.path.size());
      append_bytes(string_blob, s.path);

      const u32 mime_off = static_cast<u32>(header_size + index_size + string_blob.size());
      const u32 mime_len = static_cast<u32>(s.mime.size());
      append_bytes(string_blob, s.mime);

      const u32 data_off_rel = static_cast<u32>(data_blob.size());
      const u32 data_len = static_cast<u32>(s.data.size());
      append_bytes(data_blob, s.data);

      offsets.push_back(Offsets{path_off, path_len, mime_off, mime_len, data_off_rel, data_len});
    }

    const u32 data_base = static_cast<u32>(header_size + index_size + string_blob.size());

    Vec<u8> out;
    out.reserve(data_base + data_blob.size());
    append_bytes(out, "LVPK");
    append_u32_le(out, 1);
    append_u32_le(out, static_cast<u32>(specs.size()));

    for (const Offsets &o : offsets)
    {
      append_u32_le(out, o.path_off);
      append_u32_le(out, o.path_len);
      append_u32_le(out, o.mime_off);
      append_u32_le(out, o.mime_len);
      append_u32_le(out, data_base + o.data_off_rel);
      append_u32_le(out, o.data_len);
    }

    for (const u8 b : string_blob)
      out.push_back(b);
    for (const u8 b : data_blob)
      out.push_back(b);
    return out;
  }

  struct BundlePackBlock final : test::Block
  {
    [[nodiscard]] auto get_name() const -> const char * override
    {
      return "bundle_pack";
    }

    auto declare_tests() -> void override
    {
      add_test("valid_two_files_round_trip", [this] { return valid_two_files_round_trip(); });
      add_test("valid_zero_entries_and_empty_file", [this] { return valid_zero_entries_and_empty_file(); });
      add_test("zero_length_and_null_buffers", [this] { return zero_length_and_null_buffers(); });
      add_test("truncated_buffers", [this] { return truncated_buffers(); });
      add_test("bad_magic_and_version", [this] { return bad_magic_and_version(); });
      add_test("entry_offsets_and_lengths_past_end", [this] { return entry_offsets_and_lengths_past_end(); });
    }

    auto valid_two_files_round_trip() -> bool
    {
      const std::string_view html_bytes = "<!doctype html><html><body>Hi</body></html>";
      const char js_raw[] = {'c', 'o', 'n', 's', 't', ' ', 'x', '=', '1', ';', '\0', '\x7f'};
      const std::string_view js_bytes(js_raw, sizeof(js_raw));

      const Vec<u8> blob = build_lvpack({
          {"index.html", "text/html", html_bytes},
          {"assets/app-BbizzebX.js", "text/javascript", js_bytes},
      });

      auto parsed = BundlePack::parse(blob.data(), blob.size());
      if (!check(parsed.is_ok(), "parse valid 2-file pack succeeds"))
      {
        return false;
      }

      const BundlePack &pack = parsed.unwrap();
      if (!check_eq(pack.size(), static_cast<usize>(2), "pack size is 2"))
      {
        return false;
      }

      const BundlePackEntry *e1 = pack.lookup("index.html");
      if (!check(e1 != nullptr, "lookup finds index.html") ||
          !check_eq(static_cast<usize>(e1->len), html_bytes.size(), "index.html len") ||
          !check(std::memcmp(e1->data, html_bytes.data(), html_bytes.size()) == 0, "index.html data") ||
          !check_eq(static_cast<usize>(e1->mime_len), static_cast<usize>(9), "index.html mime_len") ||
          !check(std::memcmp(e1->mime, "text/html", 9) == 0, "index.html mime"))
      {
        return false;
      }

      const BundlePackEntry *e2 = pack.lookup("assets/app-BbizzebX.js");
      if (!check(e2 != nullptr, "lookup finds assets/app-BbizzebX.js") ||
          !check_eq(static_cast<usize>(e2->len), js_bytes.size(), "js len") ||
          !check(std::memcmp(e2->data, js_bytes.data(), js_bytes.size()) == 0, "js data") ||
          !check_eq(static_cast<usize>(e2->mime_len), static_cast<usize>(15), "js mime_len") ||
          !check(std::memcmp(e2->mime, "text/javascript", 15) == 0, "js mime"))
      {
        return false;
      }

      return check(pack.lookup("missing.txt") == nullptr, "missing path returns nullptr") &&
             check(pack.lookup("Index.html") == nullptr, "wrong case returns nullptr") &&
             check(pack.lookup("/index.html") == nullptr, "leading slash returns nullptr") &&
             check(pack.lookup("") == nullptr, "empty path returns nullptr");
    }

    auto valid_zero_entries_and_empty_file() -> bool
    {
      const Vec<u8> empty_pack = build_lvpack({});
      auto empty_res = BundlePack::parse(empty_pack.data(), empty_pack.size());
      if (!check(empty_res.is_ok(), "0-entry pack parses") ||
          !check_eq(empty_res.unwrap().size(), static_cast<usize>(0), "0-entry pack size == 0") ||
          !check(empty_res.unwrap().lookup("index.html") == nullptr, "0-entry lookup returns nullptr"))
      {
        return false;
      }

      const Vec<u8> zero_file_pack = build_lvpack({{"empty.txt", "text/plain", ""}});
      auto zero_res = BundlePack::parse(zero_file_pack.data(), zero_file_pack.size());
      if (!check(zero_res.is_ok(), "pack with 0-byte file parses"))
      {
        return false;
      }
      const BundlePackEntry *entry = zero_res.unwrap().lookup("empty.txt");
      return check(entry != nullptr, "0-byte file entry found") &&
             check_eq(entry->len, static_cast<u32>(0), "0-byte file len == 0");
    }

    auto zero_length_and_null_buffers() -> bool
    {
      const u8 dummy = 0;
      return check(BundlePack::parse(nullptr, 0).is_err(), "nullptr, 0 fails") &&
             check(BundlePack::parse(nullptr, 64).is_err(), "nullptr, 64 fails") &&
             check(BundlePack::parse(&dummy, 0).is_err(), "non-null, 0 fails");
    }

    auto truncated_buffers() -> bool
    {
      const Vec<u8> full = build_lvpack({
          {"index.html", "text/html", "<html></html>"},
          {"a.js", "text/javascript", "1;"},
      });

      const usize trunc_sizes[] = {1, 4, 8, 11, 12, 12 + 24, 12 + 48 - 1, full.size() - 1};
      for (const usize sz : trunc_sizes)
      {
        if (!check(BundlePack::parse(full.data(), sz).is_err(), "truncated buffer fails"))
        {
          return false;
        }
      }
      return true;
    }

    auto bad_magic_and_version() -> bool
    {
      const Vec<u8> valid = build_lvpack({{"index.html", "text/html", "ok"}});

      {
        Vec<u8> bad = valid;
        bad[0] = 'N';
        bad[1] = 'O';
        bad[2] = 'P';
        bad[3] = 'E';
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "bad magic NOPE fails"))
        {
          return false;
        }
      }
      {
        Vec<u8> bad = valid;
        bad[0] = 'l'; // lowercase
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "lowercase magic fails"))
        {
          return false;
        }
      }
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 4, 0);
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "version 0 fails"))
        {
          return false;
        }
      }
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 4, 2);
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "version 2 fails"))
        {
          return false;
        }
      }
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 4, 0xFFFFFFFFu);
        return check(BundlePack::parse(bad.data(), bad.size()).is_err(), "version 0xFFFFFFFF fails");
      }
    }

    auto entry_offsets_and_lengths_past_end() -> bool
    {
      const Vec<u8> valid = build_lvpack({{"index.html", "text/html", "hello"}});
      const u32 sz = static_cast<u32>(valid.size());

      // path_off + path_len > size
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 12 + 0, sz - 2);
        write_u32_le(bad, 12 + 4, 3);
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "path past end fails"))
          return false;
      }
      // mime_off + mime_len > size
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 12 + 8, sz);
        write_u32_le(bad, 12 + 12, 1);
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "mime past end fails"))
          return false;
      }
      // data_off + data_len > size
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 12 + 16, sz - 1);
        write_u32_le(bad, 12 + 20, 2);
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "data past end fails"))
          return false;
      }
      // data_off past end with zero length
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 12 + 16, sz + 1);
        write_u32_le(bad, 12 + 20, 0);
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "zero-len data_off past end fails"))
          return false;
      }
      // 32-bit addition wrap check (off + len wraps u32)
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 12 + 16, 0xFFFFFFF0u);
        write_u32_le(bad, 12 + 20, 0x20u);
        if (!check(BundlePack::parse(bad.data(), bad.size()).is_err(), "u32 wrap in data range fails"))
          return false;
      }
      // Huge count that would overflow 32-bit count * 24
      {
        Vec<u8> bad = valid;
        write_u32_le(bad, 8, 0x10000000u);
        return check(BundlePack::parse(bad.data(), bad.size()).is_err(), "overflowing entry count fails");
      }
    }
  };

  const test::AutoRegister<BundlePackBlock> _registered;
} // namespace
