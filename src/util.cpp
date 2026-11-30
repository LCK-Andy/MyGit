#include "mygit/util.hpp"

#include <openssl/evp.h>
#include <zlib.h>

#include <algorithm>
#include <fstream>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace mygit {

std::string hexEncode(std::span<const unsigned char> bytes) {
    static constexpr char digits[] = "0123456789abcdef";

    // One byte becomes two hex characters, so a 20-byte SHA-1 digest becomes
    // the familiar 40-character object name.
    std::string out(bytes.size() * 2, '\0');
    std::size_t position = 0;

    for (const unsigned char byte : bytes) {
        out[position++] = digits[byte >> 4];
        out[position++] = digits[byte & 0x0f];
    }
    return out;
}

std::string sha1Hex(std::string_view data) {
    unsigned char digest[EVP_MAX_MD_SIZE];
    unsigned int digestLen = 0;

    // Use the EVP interface instead of the old SHA1() function: it is the
    // supported API in OpenSSL 3+ and does not trigger deprecation warnings.
    EVP_MD_CTX *ctx = EVP_MD_CTX_new();
    if (ctx == nullptr) {
        throw std::runtime_error("failed to allocate SHA-1 context");
    }

    const bool ok = EVP_DigestInit_ex(ctx, EVP_sha1(), nullptr) == 1 &&
                    EVP_DigestUpdate(ctx, data.data(), data.size()) == 1 &&
                    EVP_DigestFinal_ex(ctx, digest, &digestLen) == 1;
    EVP_MD_CTX_free(ctx);

    if (!ok) {
        throw std::runtime_error("SHA-1 computation failed");
    }
    return hexEncode({digest, digestLen});
}

std::string zlibCompress(const std::string &data) {
    // compressBound() is zlib's upper bound for the compressed size, so one
    // allocation is enough. Git uses the default compression level too.
    uLongf capacity = compressBound(static_cast<uLong>(data.size()));
    std::string out(capacity, '\0');

    const int rc = compress2(
        reinterpret_cast<Bytef *>(out.data()), &capacity,
        reinterpret_cast<const Bytef *>(data.data()),
        static_cast<uLong>(data.size()), Z_DEFAULT_COMPRESSION);

    if (rc != Z_OK) {
        throw std::runtime_error("zlib compression failed");
    }
    out.resize(capacity);
    return out;
}

std::string zlibDecompress(const std::string &data) {
    // A zlib stream does not record the decompressed size, so we start with a
    // guess and double the buffer whenever zlib reports "output too small".
    uLongf capacity = static_cast<uLongf>(std::max<std::size_t>(data.size() * 4, 256));

    for (;;) {
        std::string out(capacity, '\0');
        uLongf destLen = capacity;

        const int rc = uncompress(
            reinterpret_cast<Bytef *>(out.data()), &destLen,
            reinterpret_cast<const Bytef *>(data.data()),
            static_cast<uLong>(data.size()));

        if (rc == Z_OK) {
            out.resize(destLen);
            return out;
        }
        if (rc != Z_BUF_ERROR) {
            throw std::runtime_error("zlib decompression failed");
        }
        capacity *= 2;
    }
}

std::string readFile(const fs::path &path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        throw std::runtime_error("cannot open file: " + path.string());
    }

    // Stream the whole file into memory. Loose objects in a learning project
    // are small enough that this keeps the code simple.
    std::ostringstream buffer;
    buffer << in.rdbuf();
    return buffer.str();
}

void writeFile(const fs::path &path, const std::string &data) {
    const fs::path parent = path.parent_path();
    if (!parent.empty()) {
        fs::create_directories(parent);
    }

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out) {
        throw std::runtime_error("cannot write file: " + path.string());
    }
    out.write(data.data(), static_cast<std::streamsize>(data.size()));
    if (!out) {
        throw std::runtime_error("failed to write file: " + path.string());
    }
}

std::string trim(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
        return {};
    }
    const auto last = s.find_last_not_of(" \t\r\n");
    return std::string(s.substr(first, last - first + 1));
}

std::vector<std::string> splitLines(std::string_view s) {
    std::vector<std::string> lines;
    std::istringstream in{std::string(s)};
    std::string line;

    // std::getline already drops the trailing '\n'; strip '\r' so files saved
    // on Windows diff cleanly against LF files.
    while (std::getline(in, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(std::move(line));
    }
    return lines;
}

} // namespace mygit
