#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <vector>

extern "C" int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

namespace {

void RunCorpusDir(const std::filesystem::path &dir) {
  std::error_code ec;
  if (!std::filesystem::is_directory(dir, ec))
    return;

  std::vector<std::filesystem::path> files;
  for (const auto &entry : std::filesystem::directory_iterator(dir, ec)) {
    std::error_code file_ec;
    if (entry.is_regular_file(file_ec))
      files.push_back(entry.path());
  }
  std::sort(files.begin(), files.end());

  std::vector<std::uint8_t> buf;
  for (const auto &path : files) {
    std::ifstream ifs(path, std::ios::binary | std::ios::ate);
    if (!ifs.is_open())
      continue;
    const std::streampos end = ifs.tellg();
    if (end < 0)
      continue;
    const auto size = static_cast<std::size_t>(end);
    buf.resize(size);
    if (size > 0u) {
      ifs.seekg(0, std::ios::beg);
      ifs.read(reinterpret_cast<char *>(buf.data()), static_cast<std::streamsize>(size));
      if (!ifs.good())
        continue;
    }
    const std::uint8_t empty = 0u;
    (void)LLVMFuzzerTestOneInput(buf.empty() ? &empty : buf.data(), buf.size());
  }
}

} /* namespace */

int main(int argc, char **argv) {
  const std::uint8_t empty = 0u;
  const std::uint8_t sample[] = {'{', '}', '\n'};
  (void)LLVMFuzzerTestOneInput(&empty, 0u);
  (void)LLVMFuzzerTestOneInput(sample, sizeof(sample));
  for (int i = 1; i < argc; ++i) {
    if (argv[i] != nullptr && argv[i][0] != '\0')
      RunCorpusDir(std::filesystem::path(argv[i]));
  }
  return 0;
}
