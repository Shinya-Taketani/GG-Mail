#pragma once
#include "filters.hpp"
#include "generation_store.hpp"
#include "store.hpp"
#include "application/storage_locator.hpp"
#include <QSet>
#include <atomic>

namespace gg {
namespace fs=std::filesystem;
QString hash(QByteArrayView bytes);
QString pathString(const fs::path& p);
QString key(const Obj& doc);
// B を読み取り・結果確認・退避で採用する際の、所有者と履歴を含む照合。
void validateRuleRestores(const fs::path& root,const QString& owner,const generation::Stream&,
                          const generation::Snapshot&);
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
struct Approval;
struct Preview {
    QString operationId;
    std::shared_ptr<const Approval> approval;
    QString rulesVersion,stateVersion,registry;
    Query query;
    QList<Change> items;
    int matched=0,held=0,changed=0;
    QString event; // trusted automatic commit only
    bool automatic=false;
    bool cancelled=false;
};
struct Result { int committed=0; bool cancelled=false; QString operationId; };

// Listing entries carry identities, never directory descriptors. Opening an
// entry revalidates all of them before an editor or worker owns an Account.
struct AccountReference {
    registry::Mailbox storage;
    fs::path root;
    registry::Identity rootIdentity;
    std::optional<registry::Identity> legacyIdentity,baseIdentity,draftIdentity;
    bool operator==(const AccountReference&) const;
};
// Keeps the approved run and exact B references across the modal question.
// Confirmation does not own a write lock or keep any descriptor open.
class UndoConfirmation {
    std::shared_ptr<const Approval> approval_;
    Obj journal_;
    QString version_;
    friend class Account;
public:
    bool available() const {return !journal_.isEmpty();}
};
class DraftReceipt {
    struct State;
    std::shared_ptr<State> state_;
    friend class Account;
public:
    bool available() const {return bool(state_);}
    explicit operator bool() const {return available();}
    bool preparationPending() const;
    bool commitPossible() const;
};

// Per-account, database-free sidecars. Reading or simulating never initializes storage.
class Account {
    struct Selection;
    struct Listed {};
    std::shared_ptr<Selection> selection_;
    registry::Checkpoint checkpoint_;
    bool sameTarget() const;
    friend struct AccountLock;
    Account(const registry::Mailbox&,std::shared_ptr<registry::StorageLocator>,Listed);
public:
    fs::path account,base;
    std::shared_ptr<registry::StorageLocator> locator;
    registry::Mailbox storage;
    explicit Account(const fs::path& account,std::shared_ptr<registry::StorageLocator> locator={},
                     registry::Checkpoint checkpoint={});
    explicit Account(const AccountReference&,std::shared_ptr<registry::StorageLocator>,
                     registry::Checkpoint checkpoint={});
    // Only for a temporary listing row obtained from locator->list(). Reads,
    // reference capture and every operation still validate the full registry.
    static Account forListing(const registry::Mailbox&,std::shared_ptr<registry::StorageLocator>);
    // Display-only metadata for a single row from locator->list(). The
    // selected Account must still be opened with the validated constructor.
    static std::pair<AccountReference,QStringList> listEntry(const registry::Mailbox&,
                                                            std::shared_ptr<registry::StorageLocator>);
    AccountReference reference() const;
    // Accept only identity additions pinned by this Account's exclusive
    // creation. The returned reference does not assert that a write succeeded.
    std::optional<AccountReference> ownedReference(const AccountReference& before) const;
    bool writable() const;
    fs::path source(const QString& relative) const;
    fs::path createDraft(const mail::Message&,DraftReceipt* receipt=nullptr) const;
    // A missing file after an observed rename is uncertain, never permission to
    // retry. Only an operation known not to have renamed may return nullopt.
    std::optional<fs::path> confirmDraft(const DraftReceipt&) const;
    void recoverDraftPreparation(DraftReceipt&) const;
    std::optional<AccountReference> draftReference(const DraftReceipt&) const;
    Obj book(QString version={}) const;
    QStringList history() const;
    struct RuleVersion { QString id,time;qsizetype count=0; };
    QList<RuleVersion> ruleVersions() const;
    std::shared_ptr<const Approval> confirmChange() const;
    void save(Obj book,QString restoredVersion={},std::shared_ptr<const Approval> approval={}) const;
    Obj folders() const;
    void createFolder(QString relative) const;
    Obj state() const;
    QList<Row> rows(const Query&,int& errors) const;
    Preview trial(const Query&,const Obj& rules,Job& job,bool simulateAuto=false) const;
    Result apply(const Preview&,Job& job) const;
    UndoConfirmation confirmUndo() const;
    int undo(const UndoConfirmation&) const;
    std::shared_ptr<const Approval> confirmResolution(const generation::Snapshot& expected) const;
    generation::Snapshot resolveBranch(const generation::Snapshot& expected,const QString& chosen,
                                       std::shared_ptr<const Approval> approval) const;
    generation::Result verifyOperation(const QString& id,bool complete=false,bool abort=false) const;
    // Called by local delivery AFTER durable storage. Only a fresh INBOX arrival
    // or an accepted and filed submission is eligible; never called by reload().
    enum class Event { NewInbox, AcceptedSent, InitialSync, Resync, Draft, Copy, Pending };
    Result onCommit(Event type,const QString& id,const QString& eventId) const;
};
bool pending(const Obj& book);
bool changed(const Change& c);
}
