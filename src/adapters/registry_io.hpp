#pragma once
#include "domain/account_registry.hpp"
#include <memory>

namespace gg::registry::io {
// Resource exhaustion is transient, not evidence of an unsafe mailbox.
int checkedDescriptor(int descriptor);
// All names are single components. Descriptors pin every traversed directory.
class Directory {
    int fd_=-1;
    fs::path path_;
    bool privateLeaf_=false;
    bool created_=false;
    Directory(int fd,fs::path path,bool privateLeaf):fd_(fd),path_(std::move(path)),privateLeaf_(privateLeaf) {}
public:
    explicit Directory(const fs::path&, bool create=false, bool privateLeaf=false);
    Directory(Directory&&) noexcept;
    Directory& operator=(Directory&&) noexcept;
    Directory(const Directory&)=delete;
    ~Directory();
    int fd() const { return fd_; }
    const fs::path& path() const { return path_; }
    bool created() const { return created_; }
    Directory duplicate() const;
    Identity identity() const;
    void check() const;
    Directory child(const std::string&,bool create=false,
                    const std::function<void(const Directory&)>& onCreated={}) const;
    Directory exclusiveChild(const std::string&,
                    const std::function<void(const Directory&)>& onCreated={}) const;
    void publishChild(const Directory& staged,const std::string& finalName,
                      const Checkpoint& checkpoint={}) const;
    std::optional<QByteArray> read(const std::string&) const;
    void write(const std::string&, const QJsonObject&, const std::optional<QByteArray>& expected,
               const Checkpoint& checkpoint={}) const;
};
class ReadLock {
    int fd_=-1;
    fs::path path_;
public:
    explicit ReadLock(const Directory&);
    void check() const;
    ReadLock(const ReadLock&)=delete;
    ~ReadLock();
};
class WriteLock {
    fs::path path_;
    int fd_=-1;
public:
    explicit WriteLock(const Directory&);
    WriteLock(const WriteLock&)=delete;
    void check() const;
    ~WriteLock();
};
}
