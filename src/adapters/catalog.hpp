#pragma once
#include "generation_store.hpp"
#include <map>

namespace gg::registry {
// Explicit creation only. Neither listing nor opening a profile calls these.
void prepareDevice(const fs::path& config,const Checkpoint& hook={});
QString deviceId(const fs::path& config);
// Called by migration with D2/write.lock and X2/write.lock held, before ready.
// origins maps every legacy K and managed A to its initial B commit reference.
QJsonObject initializeCatalog(const fs::path& root,const fs::path& config,
    const QJsonObject& manifest,const QString& groupId,
    const std::map<QString,QJsonObject>& origins,const std::function<void()>& buildManaged,
    const Checkpoint& hook={});

namespace catalog {
using Object=QJsonObject;
using Stream=generation::Stream;
using Snapshot=generation::Snapshot;
QString key(const std::string& name);
bool validName(const std::string&);
bool present(const fs::path&);
Object identity(const fs::path&);
Mailbox mailbox(const fs::path& root,const QString& p,const QString& a,const std::optional<std::string>& name);
std::vector<Mailbox> decode(const fs::path& root,const Object& manifest);
struct Session {
    fs::path root,config,d,y;
    QString profile,installation,group;
    Stream ledger,terminal;
    Snapshot shared,binding;
    Object manifest,table,baseEvidence;
    std::map<QString,QJsonObject> origins;
    std::vector<Mailbox> boxes;
    explicit Session(const fs::path& root,const fs::path& config,bool sync=false,Object* branches=nullptr);
    void readDevice(bool sync=false,bool allowNew=false,bool compare=false);
    Object compareDevice(const QString& name,bool sync=false);
    void resolveDevice(const Object& approved,const QString& chosen,const Checkpoint& hook);
    Stream stream(const QString& name) const;
    Object evidence(const Mailbox&,bool sync=false) const;
    Object approval(const Mailbox&) const;
    void registerSelected(const Mailbox&,bool existing,const Checkpoint&,const QString& groupId);
};
}
}
