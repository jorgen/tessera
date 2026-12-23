#pragma once

#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <string>
#include <vector>

namespace tessera::convert
{
// A file in a zip archive, or one that lies by itself.
struct packed_file_t
{
  std::filesystem::path in; // the archive, or the file
  std::string name;
  std::uint64_t offset = 0; // of its header in the archive
  std::uint64_t packed = 0;
  std::uint64_t size = 0;
  std::uint32_t sum = 0;
  std::uint16_t method = 0;
  bool alone = false;
};

// What an archive holds, those of more than 4 GB too.
[[nodiscard]] std::expected<std::vector<packed_file_t>, std::string> list_zip(const std::filesystem::path &path);
[[nodiscard]] std::expected<packed_file_t, std::string> lone_file(const std::filesystem::path &path);
// May run on several threads at once.
[[nodiscard]] std::expected<std::vector<std::byte>, std::string> read_file(const packed_file_t &file);
} // namespace tessera::convert
