#pragma once

#include "mygit/object_store.hpp"

#include <filesystem>
#include <map>
#include <string>
#include <vector>

namespace mygit {

class Repository {
public:
    Repository();

    int init();
    int add(const std::vector<std::string> &paths);
    int commit(const std::string &message, bool allowEmpty = false);
    int log() const;
    int status() const;
    int diff(bool cached) const;
    int catFile(const std::string &option, const std::string &name) const;
    int hashObject(const std::string &file, bool write);
    int configSet(const std::string &key, const std::string &value);
    int configGet(const std::string &key) const;
    int configList() const;

private:
    std::filesystem::path root_;
    std::filesystem::path gitDir_;
    ObjectStore store_;
    bool initialized_;

    bool requireRepo() const;

    std::string headCommit() const;
    std::string currentBranch() const;
    std::filesystem::path refPath() const;

    std::map<std::string, std::string> readIndex() const;
    void writeIndex(const std::map<std::string, std::string> &index) const;

    std::map<std::string, std::string> readHeadTree() const;
    std::map<std::string, std::string> scanWorkingTree() const;
    std::string buildTreeFromIndex(const std::map<std::string, std::string> &index);
    std::map<std::string, std::string> flattenTree(const std::string &treeHash,
                                                   const std::string &prefix) const;

    std::map<std::string, std::string> readConfig() const;
    void writeConfig(const std::map<std::string, std::string> &values) const;

    std::string objectContent(const std::string &hash) const;
};

} // namespace mygit
