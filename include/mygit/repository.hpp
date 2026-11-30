#pragma once

#include "mygit/object_store.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace mygit {

// The "porcelain" layer: human-facing commands built on top of the object
// store. It owns the repository layout and the rules that connect the working
// tree, the index, refs, and commits.
//
// Two invariants keep the rest of the code simple:
//
//   1. `.mygit/index` always holds the staged snapshot as a map of
//      "repository-relative path" -> blob hash. It is *not* cleared after a
//      commit, because it still describes what is tracked.
//   2. `.mygit/HEAD` points at a branch ref (for example
//      "ref: refs/heads/main"), and the ref file holds the latest commit hash.
//      A branch is therefore just a movable pointer, not a container of
//      commits.
//
// All public methods return a process exit code: 0 for success, 1 for an
// expected failure (missing file, bad arguments, nothing to commit, ...).
// Unexpected I/O and parsing errors are thrown and reported by main().
class Repository {
public:
    // Finds the repository root by walking up from the current directory,
    // exactly like Git does when you run a command in a subdirectory.
    Repository();

    int init();
    int add(const std::vector<std::string> &paths);

    // Records the index as a tree and a commit, then moves the current branch.
    // Refuses to create a commit when the tree is identical to the parent's
    // unless allowEmpty is true.
    int commit(const std::string &message, bool allowEmpty = false);

    int log() const;

    // Compares three snapshots: HEAD tree (last commit), index (staged), and
    // working tree (files on disk).
    int status() const;

    // cached == false: index vs working tree (unstaged changes).
    // cached == true:  HEAD tree vs index  (changes staged for commit).
    int diff(bool cached) const;

    // Inspects any object. The name may be a full hash, a short hash, HEAD, or
    // a local branch name.
    int catFile(const std::string &option, const std::string &name) const;

    // Implements `hash-object`: computes a blob hash, optionally storing it.
    int hashObject(const std::string &file, bool write);

    int configSet(const std::string &key, const std::string &value);
    int configGet(const std::string &key) const;
    int configList() const;

private:
    std::filesystem::path root_;    // working tree root (parent of .mygit)
    std::filesystem::path gitDir_;  // usually <root>/.mygit
    ObjectStore store_;
    bool initialized_;

    bool requireRepo() const;

    std::string headCommit() const;     // empty until the first commit
    std::string currentBranch() const;  // "main", normally
    std::filesystem::path refPath() const;

    // The index is a text file because that keeps the format inspectable:
    //   <40-char blob hash> <path relative to the repository root>
    std::map<std::string, std::string> readIndex() const;
    void writeIndex(const std::map<std::string, std::string> &index) const;

    // Expands the tree referenced by HEAD into a flat path -> blob map.
    std::map<std::string, std::string> readHeadTree() const;
    // Hashes every regular file under the root. Nothing is written to the
    // object store, so status/diff never change the repository.
    std::map<std::string, std::string> scanWorkingTree() const;

    // Builds nested tree objects from the flat index paths and returns the
    // root tree hash. Empty directories do not exist in Git, and are skipped.
    std::string buildTreeFromIndex(const std::map<std::string, std::string> &index);
    std::map<std::string, std::string> flattenTree(const std::string &treeHash,
                                                   const std::string &prefix) const;

    std::map<std::string, std::string> readConfig() const;
    void writeConfig(const std::map<std::string, std::string> &values) const;

    // Reads the payload of any object; used by diff to fetch old versions.
    std::string objectContent(const std::string &hash) const;
};

} // namespace mygit
