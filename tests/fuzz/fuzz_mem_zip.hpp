#pragma once

/* Minimal in-memory PKZIP Store archive builder for tests and fuzz harnesses. */

#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include <vector>

namespace mosaic::fuzz {

struct MemZipEntry {
  std::string_view name;
  std::span<const std::uint8_t> data;
};

inline void AppendLe16(std::vector<std::uint8_t> &out, std::uint16_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
}

inline void AppendLe32(std::vector<std::uint8_t> &out, std::uint32_t v) {
  out.push_back(static_cast<std::uint8_t>(v & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 8u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 16u) & 0xFFu));
  out.push_back(static_cast<std::uint8_t>((v >> 24u) & 0xFFu));
}

inline std::uint32_t Crc32Ieee(std::span<const std::uint8_t> bytes) noexcept {
  std::uint32_t crc = 0xFFFFFFFFu;
  for (const std::uint8_t b : bytes) {
    crc ^= static_cast<std::uint32_t>(b);
    for (int bit = 0; bit < 8; ++bit) {
      const std::uint32_t mask = (crc & 1u) ? 0xEDB88320u : 0u;
      crc = (crc >> 1u) ^ mask;
    }
  }
  return ~crc;
}

inline std::vector<std::uint8_t> MakeStoredZip(std::span<const MemZipEntry> entries) {
  struct Record {
    std::string_view name;
    std::uint32_t crc = 0u;
    std::uint32_t size = 0u;
    std::uint32_t offset = 0u;
  };

  std::vector<std::uint8_t> out;
  std::vector<Record> records;
  records.reserve(entries.size());

  for (const MemZipEntry &entry : entries) {
    Record rec{};
    rec.name = entry.name;
    rec.crc = Crc32Ieee(entry.data);
    rec.size = static_cast<std::uint32_t>(entry.data.size());
    rec.offset = static_cast<std::uint32_t>(out.size());
    const auto name_len = static_cast<std::uint16_t>(entry.name.size());

    /* Local file header */
    AppendLe32(out, 0x04034B50u);
    AppendLe16(out, 20u); /* version needed */
    AppendLe16(out, 0u);  /* flags */
    AppendLe16(out, 0u);  /* compression: store */
    AppendLe16(out, 0u);  /* mod time */
    AppendLe16(out, 0u);  /* mod date */
    AppendLe32(out, rec.crc);
    AppendLe32(out, rec.size);
    AppendLe32(out, rec.size);
    AppendLe16(out, name_len);
    AppendLe16(out, 0u); /* extra length */
    out.insert(out.end(), entry.name.begin(), entry.name.end());
    out.insert(out.end(), entry.data.begin(), entry.data.end());
    records.push_back(rec);
  }

  const auto cd_offset = static_cast<std::uint32_t>(out.size());
  for (const Record &rec : records) {
    const auto name_len = static_cast<std::uint16_t>(rec.name.size());
    /* Central directory file header */
    AppendLe32(out, 0x02014B50u);
    AppendLe16(out, 20u); /* version made by */
    AppendLe16(out, 20u); /* version needed */
    AppendLe16(out, 0u);  /* flags */
    AppendLe16(out, 0u);  /* compression: store */
    AppendLe16(out, 0u);  /* mod time */
    AppendLe16(out, 0u);  /* mod date */
    AppendLe32(out, rec.crc);
    AppendLe32(out, rec.size);
    AppendLe32(out, rec.size);
    AppendLe16(out, name_len);
    AppendLe16(out, 0u); /* extra length */
    AppendLe16(out, 0u); /* comment length */
    AppendLe16(out, 0u); /* disk number */
    AppendLe16(out, 0u); /* internal attrs */
    AppendLe32(out, 0u); /* external attrs */
    AppendLe32(out, rec.offset);
    out.insert(out.end(), rec.name.begin(), rec.name.end());
  }

  const auto cd_size = static_cast<std::uint32_t>(out.size()) - cd_offset;
  const auto count = static_cast<std::uint16_t>(records.size());
  /* End of central directory record */
  AppendLe32(out, 0x06054B50u);
  AppendLe16(out, 0u); /* disk number */
  AppendLe16(out, 0u); /* cd start disk */
  AppendLe16(out, count);
  AppendLe16(out, count);
  AppendLe32(out, cd_size);
  AppendLe32(out, cd_offset);
  AppendLe16(out, 0u); /* comment length */
  return out;
}

} /* namespace mosaic::fuzz */
