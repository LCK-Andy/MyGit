#include "mygit/object_store.hpp"

#include "mygit/util.hpp"

#include <algorithm>
#include <cctype>
#include <set>
#include <stdexcept>
#include <utility>

namespace mygit {

namespace {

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

// Git sorts tree entries by name, treating directories as "name/".
std::string sortKey(const TreeEntry &entry) {
    return entry.name + (isTreeMode(entry.mode) ? "/" : "");
}

void validateEntry(const TreeEntry &entry) {
    if (entry.name.empty() || entry.name.find('/') != std::string::npos ||
        entry.name.find('\0') != std::string::npos) {
        throw std::runtime_error("invalid tree entry name: " + entry.name);
    }
    if (entry.hash.size() != 40) {
        throw std::runtime_error("invalid tree entry hash: " + entry.hash);
    }
}

} // namespace

bool isTreeMode(const std::string &mode) {
    return mode == "40000" || mode == "040000";
}

ObjectStore::ObjectStore(std::filesystem::path objectsDir)
    : objectsDir_(std::move(objectsDir)) {}

std::string ObjectStore::hashObject(const std::string &type, const std::string &data) {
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

    const std::string sizeText = header.substr(space + 1);
    std::size_t expected = 0;
    try {
        expected = static_cast<std::size_t>(std::stoull(sizeText));
    } catch (const std::exception &) {
        throw std::runtime_error("corrupt object " + hash + ": bad size");
    }
    if (expected != object.data.size()) {
        throw std::runtime_error("corrupt object " + hash + ": size mismatch");
    }
    return object;
}

std::optional<std::string> ObjectStore::resolve(const std::string &prefix) const {
    const std::string needle = [&] {
        std::string lowered = prefix;
        std::transform(lowered.begin(), lowered.end(), lowered.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        return lowered;
    }();

    if (needle.size() < 4 || needle.size() > 40) {
        return std::nullopt;
    }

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
            if (startsWith(candidate, needle)) {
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
    throw std::runtime_error("ambiguous argument '" + prefix + "': multiple objects match");
}

std::string serializeTree(std::vector<TreeEntry> entries) {
    for (const auto &entry : entries) {
        validateEntry(entry);
    }

    std::sort(entries.begin(), entries.end(), [](const TreeEntry &a, const TreeEntry &b) {
        return sortKey(a) < sortKey(b);
    });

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
        entry.hash = hexEncode(
            reinterpret_cast<const unsigned char *>(data.data() + nul + 1), 20);

        entries.push_back(std::move(entry));
        offset = nul + 21;
    }
    return entries;
}

std::string formatTree(const std::vector<TreeEntry> &entries) {
    std::string out;
    for (const auto &entry : entries) {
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
