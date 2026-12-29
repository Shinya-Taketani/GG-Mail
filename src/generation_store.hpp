#pragma once
#include "adapters/registry_io.hpp"
#include <QJsonArray>
#include <QMap>
#include <QStringList>

namespace gg::generation {
namespace fs = std::filesystem;
using Object=QJsonObject;
using Checkpoint=registry::Checkpoint;
struct Stream {
    fs::path path, checks; // series root, Y2/checks
    QString profileId, installationId, name;
};
struct Snapshot {
    qsizetype entries=0;
    QMap<QString,Object> commits, refs; // generation id -> record and Ref
    QStringList heads, pending, uncertain;
    Object head() const;
    Object values() const;
    Object ref(bool cross=false) const;
    bool empty() const {return commits.isEmpty()&&pending.isEmpty()&&uncertain.isEmpty();}
};
struct Change {
    Object objects; // changed key -> body; unchanged references inherited
    QString id, groupId;
    QJsonArray dependencies;
    QString kind; // auto init/update when empty
    QString chosen;
    Object restoredFrom, evidence;
    Checkpoint checkpoint; // before/after-{object,intent,commit,outcome}-link, after-*-sync
    std::function<void()> validate; // check original selection/dependencies, including after link
};
enum class Capacity { Normal, Warn, Stop };
Capacity capacity(quint64,quint64,quint64,quint64,qsizetype,bool recovery=false);
Capacity space(const fs::path&,quint64,qsizetype,bool recovery=false);
Object parse(const QByteArray&,qsizetype limit=1024*1024);
Object fileRef(const fs::path&,const QString& id,qsizetype limit=128*1024*1024);
Object appendNew(const fs::path& file,const Object& data,const QString& id,const Checkpoint& hook={});
Object readObject(const Stream&,const Object& ref);
Object body(const Stream&,const Snapshot&,const QString& key); // null => {}
QStringList headsOf(const Snapshot&);
Snapshot inspect(const Stream&,bool sync=false);
Snapshot commit(const Stream&,const Snapshot& expected,Change change);
enum class Result { Current, Historical, NotSaved, Pending, Uncertain, Conflict };
Result verify(const Stream&,const QString& id,bool complete=false,bool abort=false,
              const std::function<void()>& validate={},
              const std::function<void(const Snapshot&)>& validateHistory={});
void syncFile(const fs::path&);
void syncDirectory(const fs::path&);
}
