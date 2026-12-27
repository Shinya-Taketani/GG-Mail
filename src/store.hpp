#pragma once
#include "native.hpp"
#include "draft.hpp"
#include <fstream>
#include <iterator>

namespace mail {
inline const std::vector<std::string> topNames = {
    "受信", "送信済み", "草稿", "未送信", "ゴミ箱", "User"
};
inline bool realDir(const fs::path& path) {
    return fs::is_directory(fs::symlink_status(path));
}
inline void ensure(bool ok) {
    if (!ok) throw std::runtime_error("Invalid mail directory");
}

inline bool plainPath(const fs::path& path) {
    if (!path.is_absolute() || path == path.root_path()) return false;
    for (auto p = path; p != p.root_path(); p = p.parent_path()) {
        if (p.filename() == "." || p.filename() == ".." || !realDir(p)) return false;
    }
    return true;
}
inline void makeFolder(const fs::path& path) {
    ensure(plainPath(path.parent_path()) && path.has_filename());
    if (::mkdir(path.c_str(), 0700) != 0) ensure(errno == EEXIST);
    ensure(plainPath(path));
}
inline bool managed(const fs::path& root) {
    const auto marker = root / ".mailfiles-v1";
    if (!plainPath(root) || !fs::is_regular_file(fs::symlink_status(marker))
        || fs::file_size(marker) != 13) return false;
    std::ifstream in(marker, std::ios::binary);
    std::string line;
    return std::getline(in, line) && line == "mailfiles-v1" && !in.eof();
}
// Only an empty directory may be initialized. Unmarked data stays read-only.
inline void initialize(const fs::path& root) {
    makeFolder(root);
    if (!fs::is_empty(root)) return;
    const auto marker = root / ".mailfiles-v1";
    int fd = ::open(marker.c_str(), O_CREAT | O_WRONLY | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600);
    ensure(fd >= 0);
    auto n = ::write(fd, "mailfiles-v1\n", 13);
    ensure(::close(fd) == 0 && n == 13);
    const auto local = root / "Local";
    makeFolder(local);
    for (auto name : topNames) if (name != "User") makeFolder(local / name);
}
inline std::vector<fs::path> children(const fs::path& parent, bool dirs) {
    std::vector<fs::path> out;
    for (const auto& e : fs::directory_iterator(parent)) {
        const auto st = e.symlink_status();
        if (dirs ? fs::is_directory(st) : fs::is_regular_file(st))
            out.push_back(e.path());
    }
    std::sort(out.begin(), out.end());
    return out;
}
struct Folder {
    fs::path account, path;
};
inline void collect(const fs::path& account, const fs::path& dir,
                    std::vector<Folder>& folders, int depth) {
    ensure(depth <= 64 && folders.size() < 100000);
    folders.push_back({account, dir});
    for (const auto& child : children(dir, true))
        collect(account, child, folders, depth + 1);
}
inline std::vector<Folder> folders(const fs::path& root) {
    ensure(plainPath(root));
    std::vector<Folder> out;
    for (const auto& account : children(root, true)) {
        if (account.filename() == ".ggmail") continue;
        for (const auto& name : topNames) {
            auto path = account / name;
            if (realDir(path)) collect(account, path, out, 1);
        }
    }
    return out;
}
inline fs::path createDraft(const fs::path& root, const fs::path& account, const Message& m) {
    ensure(managed(root) && account.parent_path() == root && plainPath(account));
    const auto target = account / "草稿";
    makeFolder(target);
    return saveDraft(target, m);
}
struct Batch {
    std::vector<Message> messages;
    std::size_t errors = 0;
    std::size_t files = 0;
};
inline Batch readFolder(const Folder& f) {
    Batch batch;
    ensure(plainPath(f.path));
    for (const auto& file : children(f.path, false)) {
        try {
            if (native_detail::lower(file.extension().string()) == ".txt") {
                auto items = readNative(f.account, file);
                batch.messages.insert(batch.messages.end(),
                    std::make_move_iterator(items.begin()), std::make_move_iterator(items.end()));
            } else if (f.path == f.account / "草稿" && file.filename().string().starts_with("draft-")
                       && file.extension() == ".eml") {
                batch.messages.push_back(readDraft(file));
            } else continue;
            ++batch.files;
        } catch (const std::exception&) {
            ++batch.errors;
        }
    }
    return batch;
}
}
