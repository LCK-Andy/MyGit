#include "mygit/object_store.hpp"

#include "mygit/util.hpp"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <set>
#include <stdexcept>
#include <string_view>
#include <system_error>
#include <utility>

namespace mygit {

namespace {

// Tree objects store hashes as 20 raw bytes, not as 40 hex characters. This
// converts the hex form used everywhere else into the binary form used inside
// a tree (and back again in parseTree).
std::string hexToBytes(const std::string &hex) {
    if (hex.size() % 2 != 0) {
        throw std::runtime_error("invalid object hash");
    }

    auto nibble = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        throw std::runtime_error("invalid object hash");
    };

    std::string out;
    out.reserve(hex.size() / 2);
    for (std::size_t i = 0; i < hex.size(); i += 2) {
        out.push_back(static_cast<char>((nibble(hex[i]) << 4) | nibble(hex[i + 1])));
    }
    return out;
}

// Git sorts tree entries by name, but treats a directory as if its name ended
// with "/". That is why "foo/" sorts before "foo.txt" in a real Git tree.
std::string sortKey(const TreeEntry &entry) {
    return entry.name + (isTreeMode(entry.mode) ? "/" : "");
}

void validateEntry(const TreeEntry &entry) {
    // A name cannot contain a slash (that would mean nested directories, which
    // are separate tree objects) or a NUL (the entry separator).
    if (entry.name.empty() || entry.name.find('/') != std::string::npos ||
        entry.name.find('\0') != std::string::npos) {
        throw std::runtime_error("invalid tree entry name: " + entry.name);
    }
    if (entry.hash.size() != 40) {
        throw std::runtime_error("invalid tree entry hash: " + entry.hash);
    }
}

} // namespace

bool isTreeMode(std::string_view mode) {
    // Git writes "40000" (no leading zero) but displays "040000".
    return mode == "40000" || mode == "040000";
}

ObjectStore::ObjectStore(std::filesystem::path objectsDir)
    : objectsDir_(std::move(objectsDir)) {}

std::string ObjectStore::hashObject(const std::string &type, const std::string &data) {
    // The header is essential. Git hashes "<type> <size>\0<data>", not just
    // the file contents; that is why a blob's hash differs from `sha1sum`.
    // The size is the number of bytes in data, not the number of characters.
    std::string full;
    full.reserve(type.size() + 1 + std::to_string(data.size()).size() + 1 + data.size());
    full += type;
    full.push_back(' ');
    full += std::to_string(data.size());
    full.push_back('\0');
    full += data;
    return sha1Hex(full);
}

std::filesystem::path ObjectStore::pathFor(const std::string &hash) const {
    if (hash.size() != 40) {
        throw std::runtime_error("invalid object hash: " + hash);
    }
    // Git fans objects out into 256 directories (one per first byte) so a
    // repository with many objects does not put everything in one directory.
    return objectsDir_ / hash.substr(0, 2) / hash.substr(2);
}

bool ObjectStore::exists(const std::string &hash) const {
    return std::filesystem::exists(pathFor(hash));
}

std::string ObjectStore::write(const std::string &type, const std::string &data) {
    std::string full;
    full.reserve(type.size() + 1 + std::to_string(data.size()).size() + 1 + data.size());
    full += type;
    full.push_back(' ');
    full += std::to_string(data.size());
    full.push_back('\0');
    full += data;

    const std::string hash = sha1Hex(full);
    const auto path = pathFor(hash);

    // Content addressing means the same content has the same name. If the file
    // already exists, there is nothing to do: blobs are immutable.
    if (!std::filesystem::exists(path)) {
        writeFile(path, zlibCompress(full));
    }
    return hash;
}

std::optional<GitObject> ObjectStore::read(const std::string &hash) const {
    const auto path = pathFor(hash);
    if (!std::filesystem::exists(path)) {
        return std::nullopt;
    }

    // Undo the two steps performed by write(): zlib-decompress, then split the
    // header from the payload at the first NUL byte.
    const std::string full = zlibDecompress(readFile(path));
    const auto nul = full.find('\0');
    if (nul == std::string::npos) {
        throw std::runtime_error("corrupt object " + hash + ": missing header");
    }

    const std::string header = full.substr(0, nul);
    const auto space = header.find(' ');
    if (space == std::string::npos) {
        throw std::runtime_error("corrupt object " + hash + ": bad header");
    }

    GitObject object;
    object.type = header.substr(0, space);
    object.data = full.substr(nul + 1);

    // The size in the header must match the payload. A mismatch usually means
    // the object file was corrupted or written by an incompatible tool.
    const std::string sizeText = header.substr(space + 1);
    std::size_t expected = 0;
    const auto *begin = sizeText.data();
    const auto *end = begin + sizeText.size();
    const auto parsed = std::from_chars(begin, end, expected);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
        throw std::runtime_error("corrupt object " + hash + ": bad size");
    }
    if (expected != object.data.size()) {
        throw std::runtime_error("corrupt object " + hash + ": size mismatch");
    }
    return object;
}

std::optional<std::string> ObjectStore::resolve(const std::string &prefix) const {
    // Object names are lowercase hex. Normalise the input so an uppercase
    // abbreviation still works.
    const std::string needle = [&] {
        std::string lowered = prefix;
        std::ranges::transform(lowered, lowered.begin(), [](unsigned char c) {
            return static_cast<char>(std::tolower(c));
        });
        return lowered;
    }();

    // Four characters is Git's minimum abbreviation; fewer would match too
    // many objects to be useful.
    if (needle.size() < 4 || needle.size() > 40) {
        return std::nullopt;
    }

    // There is no index of object names, so scan the two-character fan-out
    // directories and collect every object whose name starts with the prefix.
    std::set<std::string> matches;
    std::error_code ec;
    for (const auto &dir : std::filesystem::directory_iterator(objectsDir_, ec)) {
        if (ec) break;
        if (!dir.is_directory(ec)) continue;

        const std::string dirName = dir.path().filename().string();
        if (dirName.size() != 2) continue;

        for (const auto &file : std::filesystem::directory_iterator(dir.path(), ec)) {
            if (ec) break;
            if (!file.is_regular_file(ec)) continue;

            const std::string candidate = dirName + file.path().filename().string();
            if (candidate.starts_with(needle)) {
                matches.insert(candidate);
            }
        }
    }

    if (matches.size() == 1) {
        return *matches.begin();
    }
    if (matches.empty()) {
        return std::nullopt;
    }
    // More than one match is ambiguous; the caller must supply more characters.
    throw std::runtime_error("ambiguous argument '" + prefix + "': multiple objects match");
}

std::string serializeTree(std::vector<TreeEntry> entries) {
    for (const auto &entry : entries) {
        validateEntry(entry);
    }

    // Git requires tree entries to be sorted. Sorting here means callers can
    // build a tree as a plain list without worrying about ordering.
    std::ranges::sort(entries, {}, sortKey);

    // The separators are: space after the mode, NUL after the name, then
    // exactly 20 raw bytes of hash. There are no newlines in a tree object.
    std::string out;
    for (const auto &entry : entries) {
        out += entry.mode;
        out.push_back(' ');
        out += entry.name;
        out.push_back('\0');
        out += hexToBytes(entry.hash);
    }
    return out;
}

std::vector<TreeEntry> parseTree(const std::string &data) {
    std::vector<TreeEntry> entries;
    std::size_t offset = 0;

    // Walk: mode until ' ', name until NUL, then 20 raw hash bytes.
    while (offset < data.size()) {
        const auto space = data.find(' ', offset);
        if (space == std::string::npos) {
            throw std::runtime_error("corrupt tree: missing mode");
        }
        const auto nul = data.find('\0', space + 1);
        if (nul == std::string::npos || nul + 21 > data.size()) {
            throw std::runtime_error("corrupt tree: truncated entry");
        }

        TreeEntry entry;
        entry.mode = data.substr(offset, space - offset);
        entry.name = data.substr(space + 1, nul - space - 1);
        entry.hash = hexEncode(std::span<const unsigned char>(
            reinterpret_cast<const unsigned char *>(data.data() + nul + 1), 20));

        entries.push_back(std::move(entry));
        offset = nul + 21;
    }
    return entries;
}

std::string formatTree(const std::vector<TreeEntry> &entries) {
    std::string out;
    for (const auto &entry : entries) {
        // Git's display format pads modes to six digits, so the directory mode
        // "40000" appears as "040000", the same as `git ls-tree`.
        std::string mode = entry.mode;
        while (mode.size() < 6) {
            mode.insert(mode.begin(), '0');
        }
        out += mode;
        out.push_back(' ');
        out += isTreeMode(entry.mode) ? "tree" : "blob";
        out.push_back(' ');
        out += entry.hash;
        out.push_back('\t');
        out += entry.name;
        out.push_back('\n');
    }
    return out;
}

} // namespace mygit
