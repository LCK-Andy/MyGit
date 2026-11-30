#pragma once

#include <filesystem>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace mygit {

// A loose object: the object type ("blob", "tree", "commit") plus its raw data.
struct GitObject {
    std::string type;
    std::string data;
};

// One line of a tree object. A tree is Git's representation of a directory;
// each entry points at either a blob (file) or another tree (subdirectory).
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
//
// Content addressing gives two useful properties for free:
//   * identical files are stored once (the second write is a no-op), and
//   * any corruption changes the hash, so the name no longer matches the data.
class ObjectStore {
public:
    explicit ObjectStore(std::filesystem::path objectsDir);

    // Hashes, compresses and writes an object. Returns its 40-char hex hash.
    // Writing the same (type, data) twice is safe: the file already exists.
    std::string write(const std::string &type, const std::string &data);

    // Reads and decompresses an object. std::nullopt if it does not exist.
    std::optional<GitObject> read(const std::string &hash) const;

    // Resolves a shortened hash (at least 4 chars) to a full hash, the same
    // convenience Git offers for typing fewer characters.
    // Returns std::nullopt when nothing matches and throws on ambiguity.
    std::optional<std::string> resolve(const std::string &prefix) const;

    bool exists(const std::string &hash) const;

    // .mygit/objects/ab/cdef... for a hash "abcdef...".
    std::filesystem::path pathFor(const std::string &hash) const;

    // Computes the object hash without writing anything. Useful for status and
    // diff, which must compare contents without polluting the object store.
    static std::string hashObject(const std::string &type, const std::string &data);

private:
    std::filesystem::path objectsDir_;
};

// Binary tree serialization, matching Git:
//
//     "<mode> <name>\0<20 raw hash bytes>"  (repeated)
//
// Entries are sorted the way Git sorts them: by name, but directories compare
// as if their name ended in "/". serializeTree() takes entries by value because
// it sorts a copy.
std::string serializeTree(std::vector<TreeEntry> entries);
std::vector<TreeEntry> parseTree(const std::string &data);

// Human-readable tree, matching `git cat-file -p <tree>`.
std::string formatTree(const std::vector<TreeEntry> &entries);

bool isTreeMode(std::string_view mode);

} // namespace mygit
