#include "mygit/repository.hpp"

#include "mygit/util.hpp"

#include <algorithm>
#include <charconv>
#include <ctime>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace mygit {

// ---------------------------------------------------------------------------
// Filesystem and formatting helpers
// ---------------------------------------------------------------------------

namespace {

// Walk up from `start` until a directory containing `.mygit` is found. Git
// does the same, which is why commands work from any subdirectory.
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
            break; // reached the filesystem root
        }
        current = parent;
    }
    return {};
}

// Git stores commit timestamps as "<unix seconds> <offset>", for example
// "1796031224 +0800". strftime("%z") gives the current local offset.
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

// `git log` prints dates like "Mon Nov 30 17:33:44 2026 +0800". A commit only
// stores UTC seconds plus an offset, so shift by the offset and format the
// result as UTC; appending the original offset then reproduces Git's output.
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

// A commit signature line looks like:
//   Andy <andy@example.com> 1796031224 +0800
// This splits it into the pieces `log` needs to display.
struct Signature {
    std::string name;
    std::string email;
    long long epoch = 0;
    std::string tz;
};

Signature parseSignature(std::string_view text) {
    Signature signature;
    const auto lt = text.find('<');
    const auto gt = text.find('>');
    if (lt == std::string_view::npos || gt == std::string_view::npos || gt <= lt) {
        signature.name = trim(text);
        return signature;
    }

    signature.name = trim(text.substr(0, lt));
    signature.email = std::string(text.substr(lt + 1, gt - lt - 1));

    // The remainder is "<unix seconds> <timezone>", for example
    // "1796031224 +0800". std::from_chars parses the number without the
    // locale and allocation overhead of a stream.
    const std::string rest = trim(text.substr(gt + 1));
    const auto space = rest.find(' ');
    if (space != std::string::npos) {
        std::from_chars(rest.data(), rest.data() + space, signature.epoch);
        signature.tz = rest.substr(space + 1);
    }
    return signature;
}

std::string firstLine(const std::string &text) {
    const auto eol = text.find('\n');
    return eol == std::string::npos ? text : text.substr(0, eol);
}

std::string shortHash(const std::string &hash) {
    return hash.substr(0, 7);
}

// A tiny trie that turns flat index paths into nested trees. For example,
// "src/main.cpp" becomes a file entry inside a "src" directory node.
struct TreeNode {
    std::map<std::string, TreeNode> dirs;
    std::map<std::string, std::string> files;
};

std::vector<std::string> splitPath(const std::string &path) {
    std::vector<std::string> parts;
    std::string current;

    // Git always uses '/' in tree paths, even on Windows, so split on '/' and
    // ignore repeated or trailing separators.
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
        // Last component: this is a file, not a directory.
        node.files[parts[index]] = hash;
        return;
    }
    insertIndexEntry(node.dirs[parts[index]], parts, index + 1, hash);
}

} // namespace

// ---------------------------------------------------------------------------
// Construction and repository layout
// ---------------------------------------------------------------------------

Repository::Repository()
    : root_(fs::current_path()),
      gitDir_(root_ / ".mygit"),
      store_(gitDir_ / "objects"),
      initialized_(false) {
    // Look upwards first so "mygit status" works inside a subdirectory.
    const fs::path found = findRepoRoot(root_);
    if (!found.empty()) {
        root_ = found;
        gitDir_ = found / ".mygit";
        store_ = ObjectStore(gitDir_ / "objects");
        initialized_ = true;
    }
}

int Repository::init() {
    // `init` always creates a repository in the current directory, even if a
    // parent directory already contains one (that is also Git's behaviour).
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

    // The same directory skeleton as a real repository. `refs/tags` is created
    // for future use even though tags are not implemented yet.
    fs::create_directories(gitDir / "objects");
    fs::create_directories(gitDir / "refs" / "heads");
    fs::create_directories(gitDir / "refs" / "tags");

    // HEAD is a symbolic ref: it names the branch that is currently checked
    // out, rather than storing a commit hash directly.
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

// ---------------------------------------------------------------------------
// Refs
// ---------------------------------------------------------------------------

std::string Repository::headCommit() const {
    const fs::path headPath = gitDir_ / "HEAD";
    if (!fs::exists(headPath)) {
        return "";
    }

    const std::string head = trim(readFile(headPath));
    if (head.starts_with("ref: ")) {
        // Symbolic ref: resolve "ref: refs/heads/main" to the ref file.
        // A missing ref file simply means the branch has no commits yet.
        const fs::path ref = gitDir_ / head.substr(5);
        if (!fs::exists(ref)) {
            return "";
        }
        return trim(readFile(ref));
    }
    // Detached HEAD: the file contains a commit hash directly. MyGit never
    // creates this state, but it can read it.
    return head;
}

std::string Repository::currentBranch() const {
    const fs::path headPath = gitDir_ / "HEAD";
    if (!fs::exists(headPath)) {
        return "main";
    }

    const std::string head = trim(readFile(headPath));
    const std::string prefix = "ref: refs/heads/";
    if (head.starts_with(prefix)) {
        return head.substr(prefix.size());
    }
    return "(detached)";
}

fs::path Repository::refPath() const {
    return gitDir_ / "refs" / "heads" / currentBranch();
}

// ---------------------------------------------------------------------------
// Index (the staging area)
// ---------------------------------------------------------------------------

std::map<std::string, std::string> Repository::readIndex() const {
    std::map<std::string, std::string> index;
    std::ifstream in(gitDir_ / "index");
    std::string line;

    while (std::getline(in, line)) {
        // Format: "<40 hex hash> <path>". The path comes last so filenames
        // containing spaces still round-trip. A later duplicate replaces the
        // earlier entry, which makes `add` idempotent.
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
    // std::map keeps paths sorted, so the file is stable and easy to diff.
    std::string out;
    for (const auto &[path, hash] : index) {
        out += hash;
        out.push_back(' ');
        out += path;
        out.push_back('\n');
    }
    writeFile(gitDir_ / "index", out);
}

// ---------------------------------------------------------------------------
// add
// ---------------------------------------------------------------------------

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
        // Paths in the index are relative to the repository root, not to the
        // directory the command was run from.
        std::error_code ec;
        const fs::path rel = fs::relative(path, root_, ec);
        if (ec) {
            std::cerr << "error: cannot resolve path " << path.string() << ": " << ec.message() << "\n";
            ok = false;
            return;
        }

        const std::string relString = rel.generic_string();
        if (relString.empty() || relString == ".." || relString.starts_with("../") ||
            relString.front() == ' ' || relString.find('\n') != std::string::npos) {
            // The text index format cannot represent these safely.
            std::cerr << "error: refusing to stage unsupported path: " << path.string() << "\n";
            ok = false;
            return;
        }

        // Staging is exactly two steps: store the file contents as a blob and
        // remember "path -> blob hash" in the index. The file name is not part
        // of the blob, so renaming a file does not change its hash.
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
            // Adding a directory means adding every file below it. Skip the
            // repository's own metadata and a nested real Git repository.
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

    // Write once at the end so a partially failed `add` still records the
    // files that were staged successfully.
    writeIndex(index);
    if (staged == 0 && ok) {
        std::cout << "nothing to add\n";
    }
    return ok ? 0 : 1;
}

// ---------------------------------------------------------------------------
// Trees and commits
// ---------------------------------------------------------------------------

std::string Repository::buildTreeFromIndex(const std::map<std::string, std::string> &index) {
    TreeNode root;

    for (const auto &[path, hash] : index) {
        const auto parts = splitPath(path);
        if (parts.empty()) {
            continue;
        }
        insertIndexEntry(root, parts, 0, hash);
    }

    // Write children before parents: a directory entry needs the hash of the
    // subtree it points at, so the recursion is bottom-up.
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

    // A commit is a pointer to a snapshot, so first freeze the staged index
    // into a root tree object.
    const std::string treeHash = buildTreeFromIndex(index);
    const std::string parent = headCommit();

    // Refuse no-op commits: Git also reports "nothing to commit" when the new
    // tree is identical to the parent's tree.
    if (!parent.empty() && !allowEmpty) {
        const auto parentObject = store_.read(parent);
        if (parentObject && parentObject->type == "commit" &&
            parentObject->data.starts_with("tree ")) {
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

    // Commit objects are plain text with a header block, a blank line, and the
    // message. "author" and "committer" are normally identical here; real Git
    // distinguishes them when you amend, rebase, or cherry-pick.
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

    // Moving the branch ref is the entire "commit succeeds" step. Note that
    // the index is intentionally kept: it still describes the tracked files,
    // and Git behaves the same way.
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

    // There is no commit list stored anywhere: history is a linked list
    // discovered by following "parent" lines in each commit object.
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
                // The header ends at the blank line; everything after it is
                // the commit message.
                message = content.substr(position);
                break;
            }
            if (line.starts_with("parent ")) {
                parent = line.substr(7);
            } else if (line.starts_with("author ")) {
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

    // A tree can point to blobs or to other trees. Recurse into subtrees so
    // callers get a simple "path -> blob hash" map regardless of depth.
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
    if (!commit || commit->type != "commit" || !commit->data.starts_with("tree ")) {
        return {};
    }

    // The commit header starts with "tree <hash>".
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
                // Never treat repository metadata as project content.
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

            // Hash the file without writing a blob. status and diff are
            // read-only commands and should not grow the object store.
            const std::string content = readFile(it->path());
            files[rel.generic_string()] = ObjectStore::hashObject("blob", content);
        }
    } catch (const fs::filesystem_error &error) {
        std::cerr << "warning: " << error.what() << "\n";
    }

    return files;
}

// ---------------------------------------------------------------------------
// status
// ---------------------------------------------------------------------------

int Repository::status() const {
    if (!requireRepo()) {
        return 1;
    }

    // Three snapshots are enough to describe every state:
    //   HEAD tree  = last commit
    //   index      = what will go into the next commit
    //   working    = what is on disk right now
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

    // Staged = index differs from the last commit.
    for (const auto &[path, hash] : index) {
        const auto committed = headTree.find(path);
        if (committed == headTree.end()) {
            stagedChanges.push_back({"new file:", path});
        } else if (committed->second != hash) {
            stagedChanges.push_back({"modified:", path});
        }
    }

    // Unstaged = working tree differs from the index.
    for (const auto &[path, hash] : index) {
        const auto working = workingTree.find(path);
        if (working == workingTree.end()) {
            unstagedChanges.push_back({"deleted:", path});
        } else if (working->second != hash) {
            unstagedChanges.push_back({"modified:", path});
        }
    }

    // Untracked = on disk but never added to the index.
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

// ---------------------------------------------------------------------------
// diff
// ---------------------------------------------------------------------------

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
        // --cached: show what the next commit would change relative to HEAD.
        oldSide = readHeadTree();
        newSide = index;
    } else {
        // Default: compare the index (last staged state) with the files on
        // disk. Untracked files are deliberately excluded, like `git diff`.
        oldSide = index;
        for (const auto &[path, hash] : workingTree) {
            if (index.count(path) != 0) {
                newSide[path] = hash;
            }
        }
    }

    // Union of both sides so additions and deletions are reported too.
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
            continue; // unchanged
        }

        // Old content always comes from the object store. New content comes
        // from the index for --cached, or straight from disk otherwise.
        const std::string oldContent = hasOld ? objectContent(oldIt->second) : "";
        std::string newContent;
        if (hasNew) {
            newContent = cached ? objectContent(newIt->second) : readFile(root_ / path);
        }

        // A Git-style header. The "/dev/null" side marks a new or deleted file.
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

        // Let the standard library find where the two versions diverge. The
        // common prefix comes from std::mismatch; the common suffix is scanned
        // from the back. Everything between them is printed as one replaced
        // block. This is not a minimal diff, but it is simple and avoids
        // hand-rolling a longest-common-subsequence algorithm.
        const auto firstDifference =
            std::mismatch(oldLines.begin(), oldLines.end(), newLines.begin(), newLines.end());
        const std::size_t prefix =
            static_cast<std::size_t>(std::distance(oldLines.begin(), firstDifference.first));

        std::size_t suffix = 0;
        while (suffix < oldCount - prefix && suffix < newCount - prefix &&
               oldLines[oldCount - 1 - suffix] == newLines[newCount - 1 - suffix]) {
            ++suffix;
        }

        for (std::size_t i = 0; i < prefix; ++i) {
            std::cout << " " << oldLines[i] << "\n";
        }
        for (std::size_t i = prefix; i < oldCount - suffix; ++i) {
            std::cout << "-" << oldLines[i] << "\n";
        }
        for (std::size_t i = prefix; i < newCount - suffix; ++i) {
            std::cout << "+" << newLines[i] << "\n";
        }
        for (std::size_t i = oldCount - suffix; i < oldCount; ++i) {
            std::cout << " " << oldLines[i] << "\n";
        }
    }
    return 0;
}

// ---------------------------------------------------------------------------
// cat-file and hash-object
// ---------------------------------------------------------------------------

int Repository::catFile(const std::string &option, const std::string &name) const {
    if (!requireRepo()) {
        return 1;
    }

    // Accept the conveniences people expect from Git: HEAD, a branch name, or
    // an abbreviated hash.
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
            // Trees are binary on disk; show them in `ls-tree` format.
            std::cout << formatTree(parseTree(object->data));
        } else {
            // Blobs and commits are already human-readable.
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

    // Hash first. Without -w this works even outside a repository, just like
    // `git hash-object`.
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

// ---------------------------------------------------------------------------
// config
// ---------------------------------------------------------------------------

std::map<std::string, std::string> Repository::readConfig() const {
    // The config file is INI-like. Flatten it to "section.key" values so the
    // rest of the code can ask for "user.name" directly.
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

    // Only user.* is writable today, so rewrite the fixed core section and the
    // two values we care about.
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

    // std::map keeps the output deterministic (core.* before user.*).
    for (const auto &[key, value] : readConfig()) {
        std::cout << key << "=" << value << "\n";
    }
    return 0;
}

} // namespace mygit
