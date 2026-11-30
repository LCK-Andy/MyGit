#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace mygit {

namespace fs = std::filesystem;

// SHA-1 of an arbitrary byte string, as 40 lowercase hex characters.
std::string sha1Hex(const std::string &data);

// Lowercase hex encoding of raw bytes.
std::string hexEncode(const unsigned char *data, std::size_t len);

// zlib (DEFLATE) helpers, the same compression Git uses for loose objects.
std::string zlibCompress(const std::string &data);
std::string zlibDecompress(const std::string &data);

// Binary-safe file helpers.
std::string readFile(const fs::path &path);
void writeFile(const fs::path &path, const std::string &data);

std::string trim(const std::string &s);
std::vector<std::string> splitLines(const std::string &s);
bool startsWith(const std::string &s, const std::string &prefix);

} // namespace mygit
