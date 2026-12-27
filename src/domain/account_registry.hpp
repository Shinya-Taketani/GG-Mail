#pragma once
#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <filesystem>
#include <functional>
#include <optional>
#include <stdexcept>

namespace gg::registry {
namespace fs = std::filesystem;
enum class Code { Invalid, Permission, Conflict, Reconfirm, Busy, Interrupted, Io, Uncertain, Resource };
class Error : public std::runtime_error {
public:
    Code code;
    explicit Error(Code c):std::runtime_error("account registry operation failed"),code(c) {}
};
inline void require(bool ok, Code code=Code::Invalid) { if(!ok) throw Error(code); }
using IdSource = std::function<QString()>;
using Checkpoint = std::function<void(const char*)>;
struct Identity {
    QString device, inode;
    bool operator==(const Identity&) const = default;
};
struct Mailbox {
    QString token, profileId, accountId, owner;
    std::optional<std::string> legacyName;
    fs::path account, base, drafts;
    bool registered=false, writable=false, needsReview=false;
    bool managed() const { return !legacyName.has_value(); }
};
// A value captured while the caller explicitly confirms the present target.
// It owns neither a descriptor nor a lock; callers cannot replace its evidence.
class MailboxConfirmation {
    friend class StorageLocator;
    fs::path root_,config_;
    Identity rootIdentity_,configIdentity_;
    QString token_,profileId_,accountId_,installationId_;
    int revision_=0;
    QByteArray manifest_;
    std::optional<std::string> legacyName_;
    std::optional<Identity> accountIdentity_,baseIdentity_,draftsIdentity_;
    MailboxConfirmation()=default;
public:
    MailboxConfirmation(const MailboxConfirmation&)=default;
    MailboxConfirmation& operator=(const MailboxConfirmation&)=default;
};
struct RegistryView {
    int revision=0;
    QString profileId;
    bool needsReview=false;
};
bool uuid4(const QString&);
QString newId();
QJsonObject strictObject(const QByteArray&);
}
