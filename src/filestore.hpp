#pragma once
#include "filters.hpp"
#include "store.hpp"
#include "application/storage_locator.hpp"
#include <QSet>
#include <atomic>

namespace gg {
namespace fs=std::filesystem;
QString hash(QByteArrayView bytes);
QString pathString(const fs::path& p);
QString key(const Obj& doc);
struct Row {
    QString id;
    Obj state;
    mail::Message msg;
};
struct Job {
    std::atomic_bool cancel{false};
    std::atomic_int count{0};
    std::atomic_int total{0};
};
struct Query {
    QString folder;
    bool recursive=false;
    QSet<QString> ids{};  // empty = whole scope
};
struct Change {
    QString id,subject;
    Obj before;
    Plan plan;
};
struct Preview {
    QString rulesVersion,stateVersion,registry;
    Query query;
    QList<Change> items;
    int matched=0,held=0,changed=0;
    QString event; // trusted automatic commit only
    bool automatic=false;
    bool cancelled=false;
};
struct Result { int committed=0; bool cancelled=false; };

// Per-account, database-free sidecars. Reading or simulating never initializes storage.
class Account {
    struct Selection;
    std::shared_ptr<Selection> selection_;
    registry::Checkpoint checkpoint_;
    bool sameTarget() const;
    friend struct AccountLock;
public:
    fs::path account,base;
    std::shared_ptr<registry::StorageLocator> locator;
    registry::Mailbox storage;
    explicit Account(const fs::path& account,std::shared_ptr<registry::StorageLocator> locator={},
                     registry::Checkpoint checkpoint={});
    bool writable() const;
    fs::path source(const QString& relative) const;
    fs::path createDraft(const mail::Message&) const;
    Obj book(QString version={}) const;
    QStringList history() const;
    void save(Obj book) const;
    Obj folders() const;
    void createFolder(QString relative) const;
    Obj state() const;
    QList<Row> rows(const Query&,int& errors) const;
    Preview trial(const Query&,const Obj& rules,Job& job,bool simulateAuto=false) const;
    Result apply(const Preview&,Job& job) const;
    int undo() const;
    // Called by local delivery AFTER durable storage. Only a fresh INBOX arrival
    // or an accepted and filed submission is eligible; never called by reload().
    enum class Event { NewInbox, AcceptedSent, InitialSync, Resync, Draft, Copy, Pending };
    Result onCommit(Event type,const QString& id,const QString& eventId) const;
};
bool pending(const Obj& book);
bool changed(const Change& c);
}
