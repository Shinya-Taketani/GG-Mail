#pragma once
#include "domain/account_registry.hpp"
#include <map>
#include <memory>
#include <vector>

namespace gg::registry {
// Read operations never create a manifest, installation, binding, or lock file.
class StorageLocator {
    struct Impl;
    std::shared_ptr<Impl> impl_;
    Mailbox registerConfirmed(const QString&,int,const MailboxConfirmation*) const;
public:
    explicit StorageLocator(fs::path root, fs::path config={}, IdSource ids=newId,
                            Checkpoint checkpoint={});
    static fs::path configurationRoot();
    RegistryView view() const;
    std::vector<Mailbox> list() const;
    Mailbox newMailbox() const;
    Mailbox resolve(const fs::path& account) const;
    // The legacy boolean does not authorize incomplete recovery. New and
    // completed idempotent registrations keep their existing entry point.
    // Recovery requires evidence captured when the target is confirmed.
    Mailbox registerMailbox(const QString& token,int manifestRev,bool reconfirm=false) const;
    MailboxConfirmation confirmMailbox(const QString& token,int manifestRev) const;
    Mailbox registerMailbox(const MailboxConfirmation&) const;
    const fs::path& root() const;
    const fs::path& config() const;
    bool format2() const;
    QString installationId() const;
    QJsonObject compareCatalog() const;
    void mergeCatalog(const QJsonObject& approved) const;
    QJsonObject compareDevice(const QString& stream) const;
    void resolveDevice(const QJsonObject& approved,const QString& chosen) const;
    // The caller owns D2 and X2 for a write. Compare this evidence again
    // immediately before publication to reject changes during confirmation.
    QJsonObject validateWrite(const Mailbox&,bool sync=true) const;
};
}
