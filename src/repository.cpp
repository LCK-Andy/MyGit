#include "mygit/repository.hpp"

#include "mygit/util.hpp"

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <fstream>
#include <functional>
#include <iostream>
#include <set>
#include <sstream>
#include <stdexcept>
#include <utility>

namespace mygit {

namespace {

fs::path findRepoRoot(const fs::path &start) {
    std::error_code ec;
    fs::path current = fs::absolute(start, ec);
    if (ec) {
        current = start;
    }

    while (!current.empty()) {
        if (fs::exists(current / ".mygit", ec)) {
            return current;
        }
        const fs::path parent = current.parent_path();
        if (parent == current) {
            break;
        }
        current = parent;
    }
    return {};
}

std::string currentTimezone() {
    const std::time_t now = std::time(nullptr);
    std::tm local{};
#if defined(_WIN32)
    localtime_s(&local, &now);
#else
    localtime_r(&now, &local);
#endif
    char buffer[16] = {0};
    std::strftime(buffer, sizeof(buffer), "%z", &local);
    const std::string tz(buffer);
    return tz.size() == 5 ? tz : "+0000";
}

std::string formatGitDate(long long epoch, const std::string &tz) {
    int sign = 1;
    int hours = 0;
    int minutes = 0;
    const std::string zone = tz.empty() ? "+0000" : tz;

    if (zone.size() >= 5 && (zone[0] == '+' || zone[0] == '-')) {
        sign = zone[0] == '-' ? -1 : 1;
        hours = (zone[1] - '0') * 10 + (zone[2] - '0');
        minutes = (zone[3] - '0') * 10 + (zone[4] - '0');
    }

    const long long offset = sign * (hours * 3600LL + minutes * 60LL);
    const std::time_t local = static_cast<std::time_t>(epoch + offset);
    std::tm tm{};
#if defined(_WIN32)
    gmtime_s(&tm, &local);
#else
    gmtime_r(&local, &tm);
#endif

    char buffer[64] = {0};
    std::strftime(buffer, sizeof(buffer), "%a %b %e %H:%M:%S %Y", &tm);
    return std::string(buffer) + " " + zone;
}

struct Signature {
    std::string name;
    std::string email;
    long long epoch = 0;
    std::string tz;
};

Signature parseSignature(const std::string &text) {
    Signature signature;
    const auto lt = text.find('<');
    const auto gt = text.find('>');
    if (lt == std::string::npos || gt == std::string::npos || gt <= lt) {
        signature.name = trim(text);
        return signature;
    }

    signature.name = trim(text.substr(0, lt));
    signature.email = text.substr(lt + 1, gt - lt - 1);

    std::istringstream rest(text.substr(gt + 1));
    rest >> signature.epoch >> signature.tz;
    return signature;
}

std::string firstLine(const std::string &text) {
    const auto eol = text.find('\n');
    return eol == std::string::npos ? text : text.substr(0, eol);
}

std::string shortHash(const std::string &hash) {
    return hash.substr(0, 7);
}

struct TreeNode {
    std::map<std::string, TreeNode> dirs;
    std::map<std::string, std::string> files;
};

std::vector<std::string> splitPath(const std::string &path) {
    std::vector<std::string> parts;
    std::string current;
    for (const char c : path) {
        if (c == '/') {
            if (!current.empty()) {
                parts.push_back(current);
                current.clear();
            }
        } else {
            current.push_back(c);
        }
    }
    if (!current.empty()) {
        parts.push_back(current);
    }
    return parts;
}

void insertIndexEntry(TreeNode &node, const std::vector<std::string> &parts,
                      std::size_t index, const std::string &hash) {
    if (index + 1 == parts.size()) {
        node.files[parts[index]] = hash;
        return;
    }
    insertIndexEntry(node.dirs[parts[index]], parts, index + 1, hash);
}

} // namespace

Repository::Repository()
    : root_(fs::current_path()),
      gitDir_(root_ / ".mygit"),
      store_(gitDir_ / "objects"),
      initialized_(false) {
    const fs::path found = findRepoRoot(root_);
    if (!found.empty()) {
        root_ = found;
        gitDir_ = found / ".mygit";
        store_ = ObjectStore(gitDir_ / "objects");
        initialized_ = true;
    }
}

int Repository::init() {
    const fs::path cwd = fs::current_path();
    const fs::path gitDir = cwd / ".mygit";

    if (fs::exists(gitDir)) {
        std::cout << "Reinitialized existing MyGit repository in " << gitDir.string() << "\n";
        root_ = cwd;
        gitDir_ = gitDir;
        store_ = ObjectStore(gitDir_ / "objects");
        initialized_ = true;
        return 0;
    }

    fs::create_directories(gitDir / "objects");
    fs::create_directories(gitDir / "refs" / "heads");
    fs::create_directories(gitDir / "refs" / "tags");

    writeFile(gitDir / "HEAD", "ref: refs/heads/main\n");
    writeFile(gitDir / "config",
              "[core]\n"
              "    repositoryformatversion = 0\n"
              "    filemode = true\n"
              "    bare = false\n"
              "[user]\n"
              "    name = Unknown\n"
              "    email = unknown@example.com\n");

    root_ = cwd;
    gitDir_ = gitDir;
    store_ = ObjectStore(gitDir / "objects");
    initialized_ = true;

    std::cout << "Initialized empty MyGit repository in " << gitDir.string() << "\n";
    return 0;
}

bool Repository::requireRepo() const {
    if (!initialized_ || !fs::exists(gitDir_)) {
        std::cerr << "fatal: not a mygit repository (or any parent directory)\n";
        return false;
    }
    return true;
}

std::string Repository::headCommit() const {
    const fs::path headPath = gitDir_ / "HEAD";
    if (!fs::exists(headPath)) {
        return "";
    }

    const std::string head = trim(readFile(headPath));
    if (startsWith(head, "ref: ")) {
        const fs::path ref = gitDir_ / head.substr(5);
        if (!fs::exists(ref)) {
            return "";
        }
        return trim(readFile(ref));
    }
    return head;
}

std::string Repository::currentBranch() const {
    const fs::path headPath = gitDir_ / "HEAD";
    if (!fs::exists(headPath)) {
        return "main";
    }

    const std::string head = trim(readFile(headPath));
    const std::string prefix = "ref: refs/heads/";
    if (startsWith(head, prefix)) {
        return head.substr(prefix.size());
    }
    return "(detached)";
}

fs::path Repository::refPath() const {
    return gitDir_ / "refs" / "heads" / currentBranch();
}

std::map<std::string, std::string> Repository::readIndex() const {
    std::map<std::string, std::string> index;
    std::ifstream in(gitDir_ / "index");
    std::string line;

    while (std::getline(in, line)) {
        // "<40 hex hash> <path>"; the path is stored last so spaces are safe.
        if (line.size() < 42) {
            continue;
        }
        const auto space = line.find(' ');
        if (space != 40) {
            continue;
        }
        const std::string path = line.substr(41);
        if (!path.empty()) {
            index[path] = line.substr(0, 40);
        }
    }
    return index;
}

void Repository::writeIndex(const std::map<std::string, std::string> &index) const {
    std::string out;
    for (const auto &[path, hash] : index) {
        out += hash;
        out.push_back(' ');
        out += path;
        out.push_back('\n');
    }
    writeFile(gitDir_ / "index", out);
}

int Repository::add(const std::vector<std::string> &paths) {
    if (!requireRepo()) {
        return 1;
    }
    if (paths.empty()) {
        std::cerr << "usage: mygit add <path>...\n";
        return 1;
    }

    auto index = readIndex();
    bool ok = true;
    std::size_t staged = 0;

    auto stageFile = [&](const fs::path &path) {
        std::error_code ec;
        const fs::path rel = fs::relative(path, root_, ec);
        if (ec) {
            std::cerr << "error: cannot resolve path " << path.string() << ": " << ec.message() << "\n";
            ok = false;
            return;
        }

        const std::string relString = rel.generic_string();
        if (relString.empty() || relString == ".." || startsWith(relString, "../") ||
            relString.front() == ' ' || relString.find('\n') != std::string::npos) {
            std::cerr << "error: refusing to stage unsupported path: " << path.string() << "\n";
            ok = false;
            return;
        }

        const std::string content = readFile(path);
        const std::string hash = store_.write("blob", content);
        index[relString] = hash;
        ++staged;
        std::cout << "staged " << relString << " (blob " << shortHash(hash) << ")\n";
    };

    for (const auto &arg : paths) {
        std::error_code ec;
        const fs::path input(arg);

        if (!fs::exists(input, ec)) {
            std::cerr << "error: pathspec '" << arg << "' did not match any files\n";
            ok = false;
            continue;
        }

        if (fs::is_directory(input, ec)) {
            try {
                for (auto it = fs::recursive_directory_iterator(
                         input, fs::directory_options::skip_permission_denied);
                     it != fs::recursive_directory_iterator(); ++it) {
                    const std::string name = it->path().filename().string();
                    if (it->is_directory() && (name == ".mygit" || name == ".git")) {
                        it.disable_recursion_pending();
                        continue;
                    }
                    if (!it->is_regular_file()) {
                        continue;
                    }
                    stageFile(it->path());
                }
            } catch (const fs::filesystem_error &error) {
                std::cerr << "error: " << error.what() << "\n";
                ok = false;
            }
        } else if (fs::is_regular_file(input, ec)) {
            stageFile(input);
        } else {
            std::cerr << "error: unsupported file type: " << arg << "\n";
            ok = false;
        }
    }

    writeIndex(index);
    if (staged == 0 && ok) {
        std::cout << "nothing to add\n";
    }
    return ok ? 0 : 1;
}

std::string Repository::buildTreeFromIndex(const std::map<std::string, std::string> &index) {
    TreeNode root;

    for (const auto &[path, hash] : index) {
        const auto parts = splitPath(path);
        if (parts.empty()) {
            continue;
        }
        insertIndexEntry(root, parts, 0, hash);
    }

    std::function<std::string(const TreeNode &)> writeNode = [&](const TreeNode &node) {
        std::vector<TreeEntry> entries;
        for (const auto &[name, child] : node.dirs) {
            entries.push_back({"40000", name, writeNode(child)});
        }
        for (const auto &[name, hash] : node.files) {
            entries.push_back({"100644", name, hash});
        }
        return store_.write("tree", serializeTree(entries));
    };

    return writeNode(root);
}

int Repository::commit(const std::string &message, bool allowEmpty) {
    if (!requireRepo()) {
        return 1;
    }
    if (message.empty()) {
        std::cerr << "usage: mygit commit -m <message>\n";
        return 1;
    }

    const auto index = readIndex();
    if (index.empty()) {
        std::cerr << "nothing to commit (create/copy files and use \"mygit add\" to track)\n";
        return 1;
    }

    const std::string treeHash = buildTreeFromIndex(index);
    const std::string parent = headCommit();

    if (!parent.empty() && !allowEmpty) {
        const auto parentObject = store_.read(parent);
        if (parentObject && parentObject->type == "commit" &&
            startsWith(parentObject->data, "tree ")) {
            const auto eol = parentObject->data.find('\n');
            if (eol != std::string::npos) {
                const std::string parentTree = parentObject->data.substr(5, eol - 5);
                if (parentTree == treeHash) {
                    std::cout << "nothing to commit (stage changes with \"mygit add\")\n";
                    return 0;
                }
            }
        }
    }

    const auto config = readConfig();
    const std::string name = config.count("user.name") ? config.at("user.name") : "Unknown";
    const std::string email =
        config.count("user.email") ? config.at("user.email") : "unknown@example.com";

    const std::time_t now = std::time(nullptr);
    const std::string timezone = currentTimezone();

    std::ostringstream buffer;
    buffer << "tree " << treeHash << "\n";
    if (!parent.empty()) {
        buffer << "parent " << parent << "\n";
    }
    buffer << "author " << name << " <" << email << "> " << now << " " << timezone << "\n";
    buffer << "committer " << name << " <" << email << "> " << now << " " << timezone << "\n\n";
    buffer << message;
    if (message.back() != '\n') {
        buffer << "\n";
    }

    const std::string commitHash = store_.write("commit", buffer.str());
    writeFile(refPath(), commitHash + "\n");

    std::cout << "[" << currentBranch() << " " << shortHash(commitHash) << "] "
              << firstLine(message) << "\n";
    return 0;
}

int Repository::log() const {
    if (!requireRepo()) {
        return 1;
    }

    std::string hash = headCommit();
    if (hash.empty()) {
        std::cerr << "fatal: your current branch '" << currentBranch()
                  << "' does not have any commits yet\n";
        return 1;
    }

    while (!hash.empty()) {
        const auto object = store_.read(hash);
        if (!object || object->type != "commit") {
            std::cerr << "fatal: bad commit object " << hash << "\n";
            return 1;
        }

        std::string parent;
        std::string authorLine;
        std::string message;

        std::size_t position = 0;
        const std::string &content = object->data;
        while (position < content.size()) {
            auto eol = content.find('\n', position);
            if (eol == std::string::npos) {
                eol = content.size();
            }
            const std::string line = content.substr(position, eol - position);
            position = eol + 1;

            if (line.empty()) {
                message = content.substr(position);
                break;
            }
            if (startsWith(line, "parent ")) {
                parent = line.substr(7);
            } else if (startsWith(line, "author ")) {
                authorLine = line.substr(7);
            }
        }

        const Signature signature = parseSignature(authorLine);

        std::cout << "commit " << hash << "\n";
        if (!authorLine.empty()) {
            std::cout << "Author: " << signature.name;
            if (!signature.email.empty()) {
                std::cout << " <" << signature.email << ">";
            }
            std::cout << "\n";
            std::cout << "Date:   " << formatGitDate(signature.epoch, signature.tz) << "\n";
        }
        std::cout << "\n";
        for (const auto &line : splitLines(message)) {
            std::cout << "    " << line << "\n";
        }
        std::cout << "\n";

        hash = parent;
    }
    return 0;
}

std::map<std::string, std::string> Repository::flattenTree(const std::string &treeHash,
                                                           const std::string &prefix) const {
    std::map<std::string, std::string> result;
    const auto object = store_.read(treeHash);
    if (!object || object->type != "tree") {
        return result;
    }

    for (const auto &entry : parseTree(object->data)) {
        const std::string path = prefix.empty() ? entry.name : prefix + "/" + entry.name;
        if (isTreeMode(entry.mode)) {
            const auto nested = flattenTree(entry.hash, path);
            result.insert(nested.begin(), nested.end());
        } else {
            result[path] = entry.hash;
        }
    }
    return result;
}

std::map<std::string, std::string> Repository::readHeadTree() const {
    const std::string head = headCommit();
    if (head.empty()) {
        return {};
    }

    const auto commit = store_.read(head);
    if (!commit || commit->type != "commit" || !startsWith(commit->data, "tree ")) {
        return {};
    }

    const auto eol = commit->data.find('\n');
    if (eol == std::string::npos) {
        return {};
    }

    return flattenTree(commit->data.substr(5, eol - 5), "");
}

std::map<std::string, std::string> Repository::scanWorkingTree() const {
    std::map<std::string, std::string> files;

    try {
        for (auto it = fs::recursive_directory_iterator(
                 root_, fs::directory_options::skip_permission_denied);
             it != fs::recursive_directory_iterator(); ++it) {
            const std::string name = it->path().filename().string();
            if (it->is_directory() && (name == ".mygit" || name == ".git")) {
                it.disable_recursion_pending();
                continue;
            }
            if (!it->is_regular_file()) {
                continue;
            }

            std::error_code ec;
            const fs::path rel = fs::relative(it->path(), root_, ec);
            if (ec) {
                continue;
            }

            const std::string content = readFile(it->path());
            files[rel.generic_string()] = ObjectStore::hashObject("blob", content);
        }
    } catch (const fs::filesystem_error &error) {
        std::cerr << "warning: " << error.what() << "\n";
    }

    return files;
}

int Repository::status() const {
    if (!requireRepo()) {
        return 1;
    }

    const auto headTree = readHeadTree();
    const auto index = readIndex();
    const auto workingTree = scanWorkingTree();

    struct Change {
        std::string label;
        std::string path;
    };

    std::vector<Change> stagedChanges;
    std::vector<Change> unstagedChanges;
    std::vector<Change> untrackedFiles;

    for (const auto &[path, hash] : index) {
        const auto committed = headTree.find(path);
        if (committed == headTree.end()) {
            stagedChanges.push_back({"new file:", path});
        } else if (committed->second != hash) {
            stagedChanges.push_back({"modified:", path});
        }
    }

    for (const auto &[path, hash] : index) {
        const auto working = workingTree.find(path);
        if (working == workingTree.end()) {
            unstagedChanges.push_back({"deleted:", path});
        } else if (working->second != hash) {
            unstagedChanges.push_back({"modified:", path});
        }
    }

    for (const auto &[path, hash] : workingTree) {
        (void)hash;
        if (index.find(path) == index.end()) {
            untrackedFiles.push_back({"", path});
        }
    }

    std::cout << "On branch " << currentBranch() << "\n\n";

    auto printSection = [](const std::string &title, const std::vector<Change> &changes) {
        std::cout << title << "\n";
        for (const auto &change : changes) {
            std::cout << "\t";
            if (change.label.empty()) {
                std::cout << change.path;
            } else {
                std::cout << change.label << std::string(3, ' ') << change.path;
            }
            std::cout << "\n";
        }
        std::cout << "\n";
    };

    if (!stagedChanges.empty()) {
        printSection("Changes to be committed:", stagedChanges);
    }
    if (!unstagedChanges.empty()) {
        printSection("Changes not staged for commit:", unstagedChanges);
    }
    if (!untrackedFiles.empty()) {
        printSection("Untracked files:", untrackedFiles);
    }
    if (stagedChanges.empty() && unstagedChanges.empty() && untrackedFiles.empty()) {
        std::cout << "nothing to commit, working tree clean\n";
    }
    return 0;
}

std::string Repository::objectContent(const std::string &hash) const {
    const auto object = store_.read(hash);
    if (!object) {
        throw std::runtime_error("missing object " + hash);
    }
    return object->data;
}

int Repository::diff(bool cached) const {
    if (!requireRepo()) {
        return 1;
    }

    const auto index = readIndex();
    const auto workingTree = scanWorkingTree();

    std::map<std::string, std::string> oldSide;
    std::map<std::string, std::string> newSide;

    if (cached) {
        oldSide = readHeadTree();
        newSide = index;
    } else {
        oldSide = index;
        // Untracked files are not part of a worktree diff, just like in Git.
        for (const auto &[path, hash] : workingTree) {
            if (index.count(path) != 0) {
                newSide[path] = hash;
            }
        }
    }

    std::set<std::string> paths;
    for (const auto &[path, hash] : oldSide) {
        (void)hash;
        paths.insert(path);
    }
    for (const auto &[path, hash] : newSide) {
        (void)hash;
        paths.insert(path);
    }

    for (const auto &path : paths) {
        const auto oldIt = oldSide.find(path);
        const auto newIt = newSide.find(path);
        const bool hasOld = oldIt != oldSide.end();
        const bool hasNew = newIt != newSide.end();

        if (hasOld && hasNew && oldIt->second == newIt->second) {
            continue;
        }

        const std::string oldContent = hasOld ? objectContent(oldIt->second) : "";
        std::string newContent;
        if (hasNew) {
            newContent = cached ? objectContent(newIt->second) : readFile(root_ / path);
        }

        std::cout << "diff --mygit a/" << path << " b/" << path << "\n";
        std::cout << "--- " << (hasOld ? "a/" + path : "/dev/null") << "\n";
        std::cout << "+++ " << (hasNew ? "b/" + path : "/dev/null") << "\n";

        if (oldContent.find('\0') != std::string::npos ||
            newContent.find('\0') != std::string::npos) {
            std::cout << "Binary files a/" << path << " and b/" << path << " differ\n";
            continue;
        }

        const auto oldLines = splitLines(oldContent);
        const auto newLines = splitLines(newContent);
        const std::size_t oldCount = oldLines.size();
        const std::size_t newCount = newLines.size();

        std::cout << "@@ -" << (oldCount == 0 ? 0 : 1) << "," << oldCount
                  << " +" << (newCount == 0 ? 0 : 1) << "," << newCount << " @@\n";

        if (oldCount * newCount > 4000000) {
            std::cout << "  (diff too large to display line by line)\n";
            continue;
        }

        std::vector<std::vector<std::uint32_t>> lcs(
            oldCount + 1, std::vector<std::uint32_t>(newCount + 1, 0));

        for (std::size_t i = oldCount; i-- > 0;) {
            for (std::size_t j = newCount; j-- > 0;) {
                if (oldLines[i] == newLines[j]) {
                    lcs[i][j] = lcs[i + 1][j + 1] + 1;
                } else {
                    lcs[i][j] = std::max(lcs[i + 1][j], lcs[i][j + 1]);
                }
            }
        }

        std::size_t i = 0;
        std::size_t j = 0;
        while (i < oldCount && j < newCount) {
            if (oldLines[i] == newLines[j]) {
                std::cout << " " << oldLines[i] << "\n";
                ++i;
                ++j;
            } else if (lcs[i + 1][j] >= lcs[i][j + 1]) {
                std::cout << "-" << oldLines[i] << "\n";
                ++i;
            } else {
                std::cout << "+" << newLines[j] << "\n";
                ++j;
            }
        }
        while (i < oldCount) {
            std::cout << "-" << oldLines[i] << "\n";
            ++i;
        }
        while (j < newCount) {
            std::cout << "+" << newLines[j] << "\n";
            ++j;
        }
    }
    return 0;
}

int Repository::catFile(const std::string &option, const std::string &name) const {
    if (!requireRepo()) {
        return 1;
    }

    std::string requested = name;
    if (name == "HEAD" || name == "@") {
        requested = headCommit();
        if (requested.empty()) {
            std::cerr << "fatal: HEAD does not point to a commit yet\n";
            return 1;
        }
    } else {
        const fs::path branchRef = gitDir_ / "refs" / "heads" / name;
        if (fs::exists(branchRef)) {
            requested = trim(readFile(branchRef));
        }
    }

    std::string hash;
    try {
        const auto resolved = store_.resolve(requested);
        if (!resolved) {
            std::cerr << "fatal: not a valid object name " << name << "\n";
            return 1;
        }
        hash = *resolved;
    } catch (const std::exception &error) {
        std::cerr << "fatal: " << error.what() << "\n";
        return 1;
    }

    const auto object = store_.read(hash);
    if (!object) {
        std::cerr << "fatal: unable to read object " << hash << "\n";
        return 1;
    }

    if (option == "-t") {
        std::cout << object->type << "\n";
        return 0;
    }
    if (option == "-s") {
        std::cout << object->data.size() << "\n";
        return 0;
    }
    if (option == "-p") {
        if (object->type == "tree") {
            std::cout << formatTree(parseTree(object->data));
        } else {
            std::cout.write(object->data.data(), static_cast<std::streamsize>(object->data.size()));
        }
        return 0;
    }

    std::cerr << "usage: mygit cat-file (-p|-t|-s) <hash>\n";
    return 1;
}

int Repository::hashObject(const std::string &file, bool write) {
    std::error_code ec;
    if (!fs::exists(file, ec)) {
        std::cerr << "fatal: could not open '" << file << "'\n";
        return 1;
    }

    const std::string content = readFile(file);
    const std::string hash = ObjectStore::hashObject("blob", content);

    if (write) {
        if (!requireRepo()) {
            return 1;
        }
        store_.write("blob", content);
    }

    std::cout << hash << "\n";
    return 0;
}

std::map<std::string, std::string> Repository::readConfig() const {
    std::map<std::string, std::string> values;
    std::ifstream in(gitDir_ / "config");
    if (!in) {
        return values;
    }

    std::string section;
    std::string line;
    while (std::getline(in, line)) {
        line = trim(line);
        if (line.empty() || line.front() == '#' || line.front() == ';') {
            continue;
        }
        if (line.front() == '[' && line.back() == ']') {
            section = line.substr(1, line.size() - 2);
            continue;
        }

        const auto equals = line.find('=');
        if (equals == std::string::npos || section.empty()) {
            continue;
        }

        const std::string key = trim(line.substr(0, equals));
        const std::string value = trim(line.substr(equals + 1));
        values[section + "." + key] = value;
    }
    return values;
}

void Repository::writeConfig(const std::map<std::string, std::string> &values) const {
    auto get = [&values](const std::string &key, const std::string &fallback) {
        const auto it = values.find(key);
        return it == values.end() ? fallback : it->second;
    };

    std::string content;
    content += "[core]\n";
    content += "    repositoryformatversion = 0\n";
    content += "    filemode = true\n";
    content += "    bare = false\n";
    content += "[user]\n";
    content += "    name = " + get("user.name", "Unknown") + "\n";
    content += "    email = " + get("user.email", "unknown@example.com") + "\n";

    writeFile(gitDir_ / "config", content);
}

int Repository::configSet(const std::string &key, const std::string &value) {
    if (!requireRepo()) {
        return 1;
    }
    if (key != "user.name" && key != "user.email") {
        std::cerr << "error: unsupported config key '" << key << "'\n";
        return 1;
    }

    auto values = readConfig();
    values[key] = value;
    writeConfig(values);
    return 0;
}

int Repository::configGet(const std::string &key) const {
    if (!requireRepo()) {
        return 1;
    }

    const auto values = readConfig();
    const auto it = values.find(key);
    if (it == values.end()) {
        std::cerr << "error: key '" << key << "' does not exist\n";
        return 1;
    }

    std::cout << it->second << "\n";
    return 0;
}

int Repository::configList() const {
    if (!requireRepo()) {
        return 1;
    }

    for (const auto &[key, value] : readConfig()) {
        std::cout << key << "=" << value << "\n";
    }
    return 0;
}

} // namespace mygit
