#pragma once

#include <filesystem>
#include <string>
#include <vector>

// Small helpers shared by the object store and the repository layer.
//
// Git's "magic" is mostly two unglamorous operations: content hashing (SHA-1)
// and compression (zlib). Keeping both here makes it easy to see that the
// object database is just files named after their own contents.

namespace mygit {

namespace fs = std::filesystem;

// SHA-1 of an arbitrary byte string, returned as 40 lowercase hex characters.
// This is the same hash Git uses for every loose object.
std::string sha1Hex(const std::string &data);

// Lowercase hex encoding of raw bytes.
std::string hexEncode(const unsigned char *data, std::size_t len);

// zlib (DEFLATE) helpers. Git compresses loose objects with zlib before
// writing them under .git/objects, and MyGit does the same.
std::string zlibCompress(const std::string &data);
std::string zlibDecompress(const std::string &data);

// Binary-safe file helpers. Using std::ios::binary matters: text mode would
// translate line endings on some platforms and silently change every hash.
std::string readFile(const fs::path &path);
void writeFile(const fs::path &path, const std::string &data);

// Remove leading/trailing spaces, tabs, and newlines.
std::string trim(const std::string &s);

// Split a blob into lines for diff output. A trailing newline does not create
// an extra empty line, and Windows CRLF files lose the '\r'.
std::vector<std::string> splitLines(const std::string &s);

bool startsWith(const std::string &s, const std::string &prefix);

} // namespace mygit
