#pragma once
#include "store.hpp"

// Format 1 writers are restricted to synthetic test fixtures.
namespace mail {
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
inline fs::path createDraft(const fs::path& root, const fs::path& account, const Message& m) {
    ensure(managed(root) && account.parent_path() == root && plainPath(account));
    const auto target = account / "草稿";
    makeFolder(target);
    return saveDraft(target, m);
}
}
