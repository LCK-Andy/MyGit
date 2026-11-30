#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace mygit {

// A loose object: the object type ("blob", "tree", "commit") plus its raw data.
struct GitObject {
    std::string type;
    std::string data;
};

// One line of a tree object.
struct TreeEntry {
    std::string mode; // "100644" for files, "40000" for directories
    std::string name;
    std::string hash; // 40 hex characters
};

// Content-addressed object store rooted at .mygit/objects.
//
// Every object is serialized exactly like Git's loose object format:
//
//     "<type> <size>\0<data>"
//
// The SHA-1 of that byte string is the object's name. The bytes are then
// zlib-compressed and written to objects/<first 2 hex chars>/<remaining 38>.
// Because the format matches Git, `git hash-object` and `git cat-file` can be
// used to cross-check this implementation.
class ObjectStore {
public:
    explicit ObjectStore(std::filesystem::path objectsDir);

    // Hashes, compresses and writes an object. Returns its 40-char hex hash.
    std::string write(const std::string &type, const std::string &data);

    // Reads and decompresses an object. std::nullopt if it does not exist.
    std::optional<GitObject> read(const std::string &hash) const;

    // Resolves a shortened hash (at least 4 chars) to a full hash.
    // Returns std::nullopt when nothing matches and throws on ambiguity.
    std::optional<std::string> resolve(const std::string &prefix) const;

    bool exists(const std::string &hash) const;
    std::filesystem::path pathFor(const std::string &hash) const;

    // Computes the object hash without writing anything.
    static std::string hashObject(const std::string &type, const std::string &data);

private:
    std::filesystem::path objectsDir_;
};

// Binary tree serialization: "<mode> <name>\0<20 raw hash bytes>", sorted the
// same way Git sorts tree entries (directories as if their name ended in "/").
std::string serializeTree(std::vector<TreeEntry> entries);
std::vector<TreeEntry> parseTree(const std::string &data);

// Human-readable tree, matching `git cat-file -p <tree>`.
std::string formatTree(const std::vector<TreeEntry> &entries);

bool isTreeMode(const std::string &mode);

} // namespace mygit
