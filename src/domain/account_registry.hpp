#pragma once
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
struct RegistryView {
    int revision=0;
    QString profileId;
    bool needsReview=false;
};
bool uuid4(const QString&);
QString newId();
QJsonObject strictObject(const QByteArray&);
}
