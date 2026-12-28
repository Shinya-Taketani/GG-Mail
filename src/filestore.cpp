#include "filestore.hpp"
#include "adapters/registry_io.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QHash>
#include <sys/file.h>
#include <map>
#include <mutex>
#include <set>
namespace gg {
using mail::ensure;
using mail::draft_detail::Fd;
using mail::draft_detail::directory;
using mail::draft_detail::readFile;

QString hash(QByteArrayView b) {
    return QString::fromLatin1(QCryptographicHash::hash(b,QCryptographicHash::Sha256).toHex());
}
QString pathString(const fs::path& p){return QString::fromStdString(p.native());}
QString key(const Obj& doc){return hash(QJsonDocument(doc).toJson(QJsonDocument::Compact));}

bool AccountReference::operator==(const AccountReference& other) const {
    const auto& a=storage;const auto& b=other.storage;
    return root==other.root&&rootIdentity==other.rootIdentity&&legacyIdentity==other.legacyIdentity&&
        baseIdentity==other.baseIdentity&&draftIdentity==other.draftIdentity&&
        a.token==b.token&&a.profileId==b.profileId&&a.accountId==b.accountId&&a.owner==b.owner&&
        a.legacyName==b.legacyName&&a.account==b.account&&a.base==b.base&&a.drafts==b.drafts&&
        a.registered==b.registered;
}
struct Account::Selection {
    registry::io::Directory root;
    std::unique_ptr<registry::io::Directory> legacy,sidecars,drafts;
    std::optional<registry::Identity> ownedBase,ownedDrafts;
    mutable std::mutex mutex;
    Selection(const fs::path& rootPath,const registry::Mailbox& storage):root(rootPath) {
        if(!storage.managed())legacy=std::make_unique<registry::io::Directory>(storage.account);
        if(fs::symlink_status(storage.base).type()!=fs::file_type::not_found)
            sidecars=std::make_unique<registry::io::Directory>(storage.base,false,true);
        if(storage.managed())drafts=std::make_unique<registry::io::Directory>(storage.drafts,false,true);
        else {
            struct stat named{};
            if(!::fstatat(legacy->fd(),"草稿",&named,AT_SYMLINK_NOFOLLOW))
                drafts=std::make_unique<registry::io::Directory>(storage.account/"草稿");
            else registry::require(errno==ENOENT,registry::Code::Permission);
        }
    }
    void check() const {
        std::lock_guard guard(mutex);root.check();if(legacy)legacy->check();if(sidecars)sidecars->check();
        if(drafts)drafts->check();
        else if(legacy) {
            struct stat named{};
            const auto found=::fstatat(legacy->fd(),"草稿",&named,AT_SYMLINK_NOFOLLOW);
            registry::require(found&&errno==ENOENT,registry::Code::Reconfirm);
        }
    }
    void bindBase(const registry::io::Directory& base,bool owned=false) {
        std::lock_guard guard(mutex);
        if(!sidecars){
            sidecars=std::make_unique<registry::io::Directory>(base.duplicate());
            if(owned)ownedBase=base.identity();
        }
        sidecars->check();registry::require(sidecars->identity()==base.identity(),registry::Code::Reconfirm);
    }
    void bindDrafts(registry::io::Directory directory) {
        std::lock_guard guard(mutex);
        registry::require(!drafts,registry::Code::Conflict);directory.check();
        ownedDrafts=directory.identity();
        drafts=std::make_unique<registry::io::Directory>(std::move(directory));
    }
    AccountReference reference(const registry::Mailbox& storage) const {
        std::lock_guard guard(mutex);
        return {storage,root.path(),root.identity(),legacy?std::optional(legacy->identity()):std::nullopt,
            sidecars?std::optional(sidecars->identity()):std::nullopt,
            drafts?std::optional(drafts->identity()):std::nullopt};
    }
    bool ownedUpdate(AccountReference before,const AccountReference& current) const {
        std::lock_guard guard(mutex);
        if(before.baseIdentity!=current.baseIdentity){
            if(before.baseIdentity||!ownedBase||current.baseIdentity!=ownedBase)return false;
            before.baseIdentity=current.baseIdentity;
        }
        if(before.draftIdentity!=current.draftIdentity){
            if(before.draftIdentity||!ownedDrafts||current.draftIdentity!=ownedDrafts)return false;
            before.draftIdentity=current.draftIdentity;
        }
        return before==current;
    }
};
struct AccountLock {
    using Created=std::function<void(const registry::io::Directory&,const registry::io::Directory&)>;
    struct Lease {
        int fd;
        explicit Lease(int value):fd(value) {
            registry::require(!::flock(fd,LOCK_EX|LOCK_NB),registry::Code::Busy);
        }
        ~Lease(){::flock(fd,LOCK_UN);}
        Lease(const Lease&)=delete;
        Lease& operator=(const Lease&)=delete;
    };
    const Account& account;
    Created created;
    registry::io::Directory profile;
    registry::io::WriteLock write;
    registry::io::Directory base;
    Lease lease;
    static void syncPreparation(const registry::io::Directory& parent,const registry::io::Directory& child,const Created& observer) {
        // Recheck every link before a write, including links left visible
        // after a previous preparation failed. No receipt or process-local flag
        // is used as evidence that a parent directory was made durable.
        if(observer)observer(parent,child);
        parent.check();child.check();
        registry::require(!::fsync(child.fd())&&!::fsync(parent.fd()),registry::Code::Io);
        parent.check();child.check();
    }
    static registry::io::Directory child(const registry::io::Directory& parent,const std::string& name,const Created& observer) {
        auto result=parent.child(name,true,[&](const auto& value){if(observer)observer(parent,value);});
        syncPreparation(parent,result,observer);
        return result;
    }
    static registry::io::Directory profileDirectory(const Account& a,const Created& observer) {
        registry::require(a.writable(),registry::Code::Reconfirm);
        auto metadata=child(a.selection_->root,".ggmail",observer);
        auto profiles=child(metadata,"profiles",observer);
        auto result=child(profiles,"default",observer);
        // The lock file may require a parent sync even in an existing profile.
        if(observer)observer(result,result);
        return result;
    }
    static registry::io::Directory baseDirectory(const Account& a,const registry::io::Directory& profile,const Created& observer) {
        auto accounts=child(profile,"accounts",observer);
        const auto expected=a.selection_->reference(a.storage).baseIdentity;
        auto result=expected?accounts.child(a.base.filename().native()):
            accounts.exclusiveChild(a.base.filename().native(),[&](const auto& value){
                // Pin our inode before a parent fsync can fail. A pre-existing
                // name is never admitted through this callback.
                a.selection_->bindBase(value,true);
                if(observer)observer(accounts,value);
            });
        if(expected)registry::require(result.identity()==*expected,registry::Code::Reconfirm);
        syncPreparation(accounts,result,observer);
        return result;
    }
    AccountLock(const Account& a,Created observer={}):account(a),created(std::move(observer)),
        profile(profileDirectory(a,created)),write(profile),base(baseDirectory(a,profile,created)),lease(base.fd()) {
        a.selection_->bindBase(base);
        check("after-lock");
    }
    void check(const char* stage) const {
        if(account.checkpoint_)account.checkpoint_(stage);
        registry::require(account.writable(),registry::Code::Reconfirm);
        profile.check();base.check();
    }
    int legacyFd() const {return account.selection_->legacy->fd();}
    int draftFd() const {return account.selection_->drafts->fd();}
    bool hasDrafts() const {return bool(account.selection_->drafts);}
    void syncDraftPreparation() const {
        registry::require(hasDrafts(),registry::Code::Reconfirm);
        if(account.storage.managed())syncPreparation(base,*account.selection_->drafts,created);
        else{
            if(account.checkpoint_)account.checkpoint_("before-draft-directory-sync");
            syncPreparation(*account.selection_->legacy,*account.selection_->drafts,created);
        }
    }
    void createLegacyDrafts() const {
        registry::require(!account.storage.managed()&&!hasDrafts(),registry::Code::Reconfirm);
        check("before-draft-directory");
        // Keep our newly created inode pinned before publishing the conventional
        // name. An EEXIST race never adopts another creator's directory.
        const auto temporary=".drafts-"+registry::newId().toStdString()+".tmp";
        auto staged=account.selection_->legacy->exclusiveChild(temporary,[&](const auto& value){if(created)created(*account.selection_->legacy,value);});
        const auto expected=staged.identity();bool published=false;
        try {
            check("before-draft-publish");staged.check();
            registry::require(!::renameat2(legacyFd(),temporary.c_str(),legacyFd(),"草稿",RENAME_NOREPLACE),registry::Code::Reconfirm);
            published=true;
            auto named=account.selection_->legacy->child("草稿");
            registry::require(named.identity()==expected,registry::Code::Uncertain);
            account.selection_->bindDrafts(std::move(named));
            if(created)created(*account.selection_->legacy,*account.selection_->drafts);
            if(account.checkpoint_)account.checkpoint_("before-draft-directory-sync");
            registry::require(!::fsync(legacyFd()),registry::Code::Uncertain);
        }catch(...) {
            if(published)throw registry::Error(registry::Code::Uncertain);
            // An unconfirmed name is never removed on an exception. A leftover
            // private preparation area is preferable to deleting another inode.
            throw;
        }
    }
};
struct DraftReceipt::State {
    AccountReference target;
    fs::path folder;
    std::string name;
    QByteArray digest;
    std::size_t size=0;
    registry::Identity fileIdentity;
    bool renamed=false;
    bool preparationFailed=false;
    std::vector<std::pair<registry::io::Directory,registry::io::Directory>> preparations;
};
bool DraftReceipt::preparationPending() const {return state_&&state_->preparationFailed&&!state_->renamed;}
bool DraftReceipt::commitPossible() const {return state_&&state_->renamed;}

namespace {
constexpr std::size_t maxFile=128u*1024*1024;
std::string str(const QString& s) {return s.toStdString();}
bool safeRelative(const QString& s) {
    const auto parts=s.split('/');
    if (parts.size()>64 || s.toUtf8().size()>4095 ||
        std::find(mail::topNames.begin(),mail::topNames.end(),str(parts.front()))==mail::topNames.end()) return false;
    for(const auto& p:parts) if(!mail::native_detail::safePart(str(p))) return false;
    return true;
}
// A decision keeps its original read, including absence. Taking a new baseline
// inside publish would silently adopt an update made since that decision.
struct JsonSnapshot {
    fs::path path;
    std::optional<struct stat> identity;
    QByteArray bytes;
    Obj object;
};
bool unchanged(const struct stat& a,const struct stat& b) {
    return a.st_dev==b.st_dev&&a.st_ino==b.st_ino&&a.st_mode==b.st_mode&&a.st_uid==b.st_uid&&
        a.st_nlink==b.st_nlink&&a.st_size==b.st_size&&a.st_mtim.tv_sec==b.st_mtim.tv_sec&&
        a.st_mtim.tv_nsec==b.st_mtim.tv_nsec&&a.st_ctim.tv_sec==b.st_ctim.tv_sec&&a.st_ctim.tv_nsec==b.st_ctim.tv_nsec;
}
void privateFile(const struct stat& value) {
    registry::require(S_ISREG(value.st_mode)&&value.st_uid==::geteuid()&&value.st_nlink==1&&
        !(value.st_mode&0077)&&value.st_size>=0&&std::size_t(value.st_size)<=maxFile,registry::Code::Permission);
}
JsonSnapshot snapshot(const registry::io::Directory& parent,const std::string& name,bool optional=false) {
    parent.check();JsonSnapshot result{parent.path()/name};struct stat named{};
    if(::fstatat(parent.fd(),name.c_str(),&named,AT_SYMLINK_NOFOLLOW)) {
        registry::require(errno==ENOENT,registry::Code::Permission);registry::require(optional);return result;
    }
    privateFile(named);
    Fd file(registry::io::checkedDescriptor(::openat(parent.fd(),name.c_str(),O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC)));
    struct stat opened{};registry::require(!::fstat(file.value,&opened)&&unchanged(named,opened),registry::Code::Conflict);
    result.bytes.reserve(qsizetype(opened.st_size));char buffer[32768];
    for(;;){auto n=::read(file.value,buffer,sizeof buffer);if(n<0&&errno==EINTR)continue;
        registry::require(n>=0,registry::Code::Io);registry::require(result.bytes.size()+n<=qsizetype(maxFile));
        if(!n)break;result.bytes.append(buffer,n);}
    struct stat after{},finalName{};registry::require(!::fstat(file.value,&after)&&
        !::fstatat(parent.fd(),name.c_str(),&finalName,AT_SYMLINK_NOFOLLOW)&&unchanged(opened,after)&&
        unchanged(opened,finalName)&&result.bytes.size()==opened.st_size,registry::Code::Conflict);
    privateFile(after);parent.check();result.identity=opened;
    QJsonParseError error;const auto doc=QJsonDocument::fromJson(result.bytes,&error);
    ensure(error.error==QJsonParseError::NoError&&doc.isObject()&&!doc.object().isEmpty());result.object=doc.object();return result;
}
JsonSnapshot snapshot(const fs::path& file,bool optional=false) {
    struct stat named{};
    if(::lstat(file.c_str(),&named)) {
        registry::require(errno==ENOENT,registry::Code::Permission);registry::require(optional);return {file};
    }
    registry::io::Directory parent(file.parent_path(),false,true);return snapshot(parent,file.filename().native(),optional);
}
Obj json(const fs::path& file,bool optional=false) {return snapshot(file,optional).object;}
void matchSnapshot(const registry::io::Directory& parent,const std::string& name,const JsonSnapshot& expected) {
    registry::require(expected.path==parent.path()/name,registry::Code::Invalid);
    const auto current=snapshot(parent,name,true);
    registry::require(bool(current.identity)==bool(expected.identity),registry::Code::Conflict);
    if(expected.identity)registry::require(unchanged(*expected.identity,*current.identity)&&expected.bytes==current.bytes,registry::Code::Conflict);
}
void publish(const registry::io::Directory& parent,const std::string& name,const Obj& data,const AccountLock& lock,const JsonSnapshot& expected) {
    auto b=QJsonDocument(data).toJson(QJsonDocument::Compact);
    ensure(b.size()<=qsizetype(maxFile));
    const auto bytes=std::string_view(b.constData(),std::size_t(b.size()));
    lock.check("before-write");parent.check();
    matchSnapshot(parent,name,expected);
    Fd fd(registry::io::checkedDescriptor(mail::draft_detail::anonymousFile(parent.fd())));
    bool renamed=false;
    auto confirmed=[&]{registry::require(mail::draft_detail::sameFileAt(parent.fd(),name,fd.value)&&
        mail::draft_detail::equalFileBytes(fd.value,bytes),registry::Code::Uncertain);};
    auto publication=[&](int result,registry::Code failure){if(result){if(errno==EIO){renamed=true;throw registry::Error(registry::Code::Uncertain);}throw registry::Error(failure);}};
    try {
        ensure(!::fchmod(fd.value,0600));
        qsizetype written=0;
        while(written<b.size()) {
            auto n=::write(fd.value,b.constData()+written,b.size()-written);
            if(n<0&&errno==EINTR)continue;ensure(n>0);written+=n;
        }
        lock.check("before-file-sync");ensure(!::fsync(fd.value));
        lock.check("before-rename");parent.check();
        matchSnapshot(parent,name,expected);
        struct stat staged{};registry::require(!::fstat(fd.value,&staged)&&staged.st_nlink==0&&
            mail::draft_detail::equalFileBytes(fd.value,bytes),registry::Code::Conflict);
        if(expected.identity){
            // The write lock covers participating processes. Linux cannot
            // atomically replace an existing name directly from an FD, so an
            // uncooperative same-UID actor may still race link versus rename.
            const auto temporary="."+str(uuid())+".tmp";
            registry::require(!mail::draft_detail::linkFileAt(fd.value,parent.fd(),temporary),registry::Code::Conflict);
            registry::require(mail::draft_detail::sameFileAt(parent.fd(),temporary,fd.value)&&
                mail::draft_detail::equalFileBytes(fd.value,bytes),registry::Code::Conflict);
            // Recheck the decision's destination after exposing the source too.
            // This narrows the unprotected interval; it is not an atomic CAS.
            matchSnapshot(parent,name,expected);
            publication(::renameat(parent.fd(),temporary.c_str(),parent.fd(),name.c_str()),registry::Code::Io);
        }else publication(mail::draft_detail::linkFileAt(fd.value,parent.fd(),name),registry::Code::Conflict);
        renamed=true;
        lock.check("after-rename");confirmed();lock.check("before-dir-sync");parent.check();confirmed();
        registry::require(!::fsync(parent.fd()),registry::Code::Uncertain);
        lock.check("after-dir-sync");parent.check();confirmed();
    }catch(...){
        // Never remove another actor's file by an uncertain staging name. An
        // anonymous inode is released automatically; an exposed source link
        // left by a failed replacement is retained for manual review.
        if(renamed)throw registry::Error(registry::Code::Uncertain);
        throw;
    }
}
void publishGeneration(const registry::io::Directory& rules,const std::string& id,const Obj& data,const AccountLock& lock) {
    const auto bytes=QJsonDocument(data).toJson(QJsonDocument::Compact);ensure(bytes.size()<=qsizetype(maxFile));
    const auto view=std::string_view(bytes.constData(),std::size_t(bytes.size()));
    lock.check("before-write");rules.check();
    Fd file(registry::io::checkedDescriptor(mail::draft_detail::anonymousFile(rules.fd())));
    bool renamed=false;
    try{
        registry::require(!::fchmod(file.value,0600),registry::Code::Permission);
        qsizetype offset=0;
        while(offset<bytes.size()){auto n=::write(file.value,bytes.constData()+offset,bytes.size()-offset);
            if(n<0&&errno==EINTR)continue;registry::require(n>0,registry::Code::Io);offset+=n;}
        lock.check("before-file-sync");registry::require(!::fsync(file.value),registry::Code::Io);
        lock.check("before-rename");rules.check();
        struct stat prepared{};registry::require(!::fstat(file.value,&prepared)&&prepared.st_nlink==0&&
            mail::draft_detail::equalFileBytes(file.value,view),registry::Code::Conflict);
        // No generation directory exists until preparation and target checks
        // succeed. Pre-commit selection failures therefore need no unsafe
        // stat-then-unlink cleanup to leave the existing sidecars unchanged.
        auto generation=rules.exclusiveChild(id);
        if(mail::draft_detail::linkFileAt(file.value,generation.fd(),"rules.json")){
            if(errno==EIO){renamed=true;throw registry::Error(registry::Code::Uncertain);}
            throw registry::Error(registry::Code::Conflict);
        }
        renamed=true;
        auto confirmed=[&]{generation.check();registry::require(mail::draft_detail::sameFileAt(generation.fd(),"rules.json",file.value)&&
            mail::draft_detail::equalFileBytes(file.value,view),registry::Code::Uncertain);};
        lock.check("after-rename");confirmed();lock.check("before-dir-sync");confirmed();
        registry::require(!::fsync(generation.fd()),registry::Code::Uncertain);
        lock.check("after-dir-sync");confirmed();
    }catch(...){if(renamed)throw registry::Error(registry::Code::Uncertain);throw;}
}

QString version(const Obj& data) {return data.value("version").toString();}
bool validId(const QString& s){ return s.size()==36 && QUuid(s).toString(QUuid::WithoutBraces)==s && !QUuid(s).isNull(); }
QString stamp(const fs::path& p) {
    struct stat st{};
    ensure(!::lstat(p.c_str(),&st) && S_ISDIR(st.st_mode));
    return QString::number(st.st_dev)+"-"+QString::number(st.st_ino);
}
Obj targets(const Obj& book,const Obj& folders){
    Obj bindings;
    for(auto v:book["rules"].toArray()) {
        auto rule=v.toObject();
        if(!rule["error"].toString().isEmpty() || rule["excluded"].toBool()) continue;
        for(auto a:rule["actions"].toArray()){
            auto action=a.toObject();
            if(action["type"]=="move"||action["type"]=="copy"){
                auto dest=action["value"].toString();
                ensure(folders.contains(dest));
                bindings[dest]=folders[dest];
            }
        }
    }
    return bindings;
}
}
Account::Account(const fs::path& a,std::shared_ptr<registry::StorageLocator> l,registry::Checkpoint checkpoint)
    :checkpoint_(std::move(checkpoint)),account(a),locator(std::move(l)) {
    if(!locator)locator=std::make_shared<registry::StorageLocator>(a.parent_path());
    storage=locator->resolve(a);base=storage.base;
    registry::require(!storage.needsReview,registry::Code::Reconfirm);
    selection_=std::make_shared<Selection>(locator->root(),storage);
    selection_->check();
    registry::require(locator->resolve(a).token==storage.token,registry::Code::Reconfirm);
}
Account::Account(const AccountReference& expected,std::shared_ptr<registry::StorageLocator> l,
                 registry::Checkpoint checkpoint)
    :Account(expected.storage.account,std::move(l),std::move(checkpoint)) {
    registry::require(reference()==expected,registry::Code::Reconfirm);
}
Account::Account(const registry::Mailbox& listed,std::shared_ptr<registry::StorageLocator> l,Listed)
    :account(listed.account),base(listed.base),locator(std::move(l)),storage(listed) {
    registry::require(locator&&!storage.needsReview&&account.parent_path()==locator->root(),registry::Code::Reconfirm);
    const auto accounts=locator->root()/".ggmail/profiles/default/accounts";
    if(storage.legacyName) {
        const auto& name=*storage.legacyName;
        registry::require(mail::native_detail::safePart(name)&&account.filename()==fs::path(name),registry::Code::Reconfirm);
        registry::require(base==accounts/str(hash(QByteArrayView(name.data(),qsizetype(name.size())))),registry::Code::Reconfirm);
    }else registry::require(registry::uuid4(storage.accountId)&&account.filename()==fs::path(str(storage.accountId))&&
        base==accounts/str(storage.accountId),registry::Code::Reconfirm);
    registry::require(storage.registered?registry::uuid4(storage.accountId)&&storage.drafts==accounts/str(storage.accountId)/"drafts":
        storage.accountId.isEmpty()&&storage.drafts.empty(),registry::Code::Reconfirm);
    selection_=std::make_shared<Selection>(locator->root(),storage);selection_->check();
}
Account Account::forListing(const registry::Mailbox& listed,std::shared_ptr<registry::StorageLocator> locator) {
    return Account(listed,std::move(locator),Listed{});
}
AccountReference Account::reference() const {
    registry::require(sameTarget(),registry::Code::Reconfirm);
    return selection_->reference(storage);
}
std::optional<AccountReference> Account::ownedReference(const AccountReference& before) const {
    try{
        const auto current=reference();
        if(selection_->ownedUpdate(before,current)&&reference()==current)return current;
    }catch(const registry::Error& error){if(error.code==registry::Code::Resource)throw;}
    return {};
}
bool Account::sameTarget() const {
    try {
        selection_->check();const auto current=locator->resolve(account);
        return !current.needsReview&&current.token==storage.token&&current.profileId==storage.profileId&&
               current.accountId==storage.accountId&&current.base==base;
    }catch(const registry::Error& error){if(error.code==registry::Code::Resource)throw;return false;}
}
bool Account::writable() const {
    try{return sameTarget()&&locator->resolve(account).writable;}
    catch(const registry::Error& error){if(error.code==registry::Code::Resource)throw;return false;}
}
fs::path Account::source(const QString& relative) const {
    ensure(safeRelative(relative));
    if(storage.managed()&&relative.startsWith("草稿/"))return storage.drafts/str(relative.sliced(3));
    return account/str(relative);
}
fs::path Account::createDraft(const mail::Message& message,DraftReceipt* receipt) const {
    if(receipt)receipt->state_.reset();
    // Validation and attachment loading happen once, before any directory or
    // lock-file creation. Invalid input has no persistent side effects.
    const auto prepared=mail::prepareDraft(message);
    if(receipt){receipt->state_=std::make_shared<DraftReceipt::State>();receipt->state_->target=reference();}
    mail::DraftSaveRecord record;
    auto observe=[&](const registry::io::Directory& parent,const registry::io::Directory& child){
        if(child.path()==base)selection_->bindBase(child);
        if(receipt){
            auto& state=*receipt->state_;
            // A staged legacy draft directory can acquire its final name. Keep
            // its original inode pinned, replacing only the checked path value.
            auto found=std::find_if(state.preparations.begin(),state.preparations.end(),[&](const auto& entry){return entry.second.identity()==child.identity();});
            auto proof=std::pair(parent.duplicate(),child.duplicate());
            if(found==state.preparations.end())state.preparations.push_back(std::move(proof));else *found=std::move(proof);
            state.target=selection_->reference(storage);
        }
        if(child.path()==base&&checkpoint_)checkpoint_("before-preparation-sync");
    };
    auto prepareEvidence=[&] {
        if(!receipt||!record.created)return;
        auto& state=*receipt->state_;state.target=reference();state.folder=storage.managed()?storage.drafts:account/"草稿";
        state.name=record.name;state.size=record.bytes.size();state.renamed=record.renamed;
        state.digest=QCryptographicHash::hash(QByteArrayView(record.bytes.data(),qsizetype(record.bytes.size())),QCryptographicHash::Sha256);
        state.fileIdentity={QString::number(qulonglong(record.device)),QString::number(qulonglong(record.inode))};
    };
    // All receipt allocations occur before the first byte is written. After
    // rename, preserving the result needs only a non-allocating flag update.
    auto completed=[&] {if(receipt&&receipt->state_){receipt->state_->renamed=record.renamed;if(record.renamed)receipt->state_->preparations.clear();}};
    auto failedPreparation=[&] {if(receipt&&receipt->state_&&!record.renamed)receipt->state_->preparationFailed=true;};
    try {
        AccountLock lock(*this,observe);
        if(!lock.hasDrafts())lock.createLegacyDrafts();
        lock.syncDraftPreparation();
        const auto folder=storage.managed()?storage.drafts:account/"草稿";
        auto saved=mail::savePreparedDraftAt(lock.draftFd(),folder,prepared,[&](const char* stage){
            if(std::string_view(stage)=="after-temp-open")prepareEvidence();
            lock.check(stage);
        },&record);
        completed();return saved;
    }catch(const mail::DraftSaveUncertain&){completed();if(record.renamed)throw registry::Error(registry::Code::Uncertain);failedPreparation();throw registry::Error(registry::Code::Io);}
    catch(const registry::Error& error){completed();if(record.renamed)throw registry::Error(registry::Code::Uncertain);
        if(error.code==registry::Code::Uncertain||error.code==registry::Code::Io)failedPreparation();throw;}
    catch(const mail::DraftResourceUnavailable&){completed();throw registry::Error(registry::Code::Resource);}
    catch(...){completed();if(record.renamed)throw registry::Error(registry::Code::Uncertain);failedPreparation();throw;}
}
std::optional<AccountReference> Account::draftReference(const DraftReceipt& receipt) const {
    if(!receipt.state_)return {};
    try {const auto current=reference();if(current==receipt.state_->target)return current;}
    catch(const registry::Error& error){if(error.code==registry::Code::Resource)throw;}
    return {};
}
void Account::recoverDraftPreparation(DraftReceipt& receipt) const {
    registry::require(receipt.preparationPending()&&!receipt.commitPossible(),registry::Code::Reconfirm);
    auto& state=*receipt.state_;registry::require(reference()==state.target,registry::Code::Reconfirm);
    for(const auto& [parent,child]:state.preparations){
        parent.check();child.check();
        if(checkpoint_)checkpoint_("before-preparation-resync");
        registry::require(!::fsync(child.fd())&&!::fsync(parent.fd()),registry::Code::Io);
        parent.check();child.check();
    }
    registry::require(reference()==state.target,registry::Code::Reconfirm);
    state.preparations.clear();state.preparationFailed=false;
}
std::optional<fs::path> Account::confirmDraft(const DraftReceipt& receipt) const {
    registry::require(receipt.available(),registry::Code::Uncertain);
    const auto& proof=*receipt.state_;
    registry::require(!proof.name.empty(),registry::Code::Uncertain);
    registry::require(reference()==proof.target&&writable(),registry::Code::Reconfirm);
    registry::require(selection_->drafts&&selection_->drafts->path()==proof.folder,registry::Code::Reconfirm);
    auto& drafts=*selection_->drafts;drafts.check();
    struct stat named{};
    if(::fstatat(drafts.fd(),proof.name.c_str(),&named,AT_SYMLINK_NOFOLLOW)) {
        registry::require(errno==ENOENT,registry::Code::Permission);
        registry::require(!proof.renamed,registry::Code::Uncertain);
        return {};
    }
    registry::require(proof.renamed,registry::Code::Uncertain);
    const registry::Identity identity{QString::number(qulonglong(named.st_dev)),QString::number(qulonglong(named.st_ino))};
    registry::require(identity==proof.fileIdentity&&S_ISREG(named.st_mode)&&named.st_uid==::geteuid()&&
        named.st_nlink==1&&!(named.st_mode&0077)&&named.st_size>=0&&std::size_t(named.st_size)==proof.size,registry::Code::Uncertain);
    Fd file(registry::io::checkedDescriptor(::openat(drafts.fd(),proof.name.c_str(),O_RDONLY|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK)));
    struct stat opened{};registry::require(!::fstat(file.value,&opened)&&opened.st_dev==named.st_dev&&opened.st_ino==named.st_ino,registry::Code::Uncertain);
    QCryptographicHash digest(QCryptographicHash::Sha256);std::size_t size=0;char buffer[32768];
    for(;;){auto n=::read(file.value,buffer,sizeof buffer);if(n<0&&errno==EINTR)continue;
        registry::require(n>=0,registry::Code::Io);if(!n)break;size+=std::size_t(n);
        registry::require(size<=proof.size,registry::Code::Uncertain);digest.addData(QByteArrayView(buffer,n));}
    struct stat after{};registry::require(!::fstat(file.value,&after)&&opened.st_size==after.st_size&&
        opened.st_mtim.tv_sec==after.st_mtim.tv_sec&&opened.st_mtim.tv_nsec==after.st_mtim.tv_nsec&&
        opened.st_ctim.tv_sec==after.st_ctim.tv_sec&&opened.st_ctim.tv_nsec==after.st_ctim.tv_nsec&&
        after.st_nlink==1&&!(after.st_mode&0077)&&size==proof.size&&digest.result()==proof.digest,registry::Code::Uncertain);
    drafts.check();registry::require(reference()==proof.target,registry::Code::Reconfirm);
    registry::require(!::fsync(file.value)&&!::fsync(drafts.fd()),registry::Code::Uncertain);
    drafts.check();registry::require(reference()==proof.target,registry::Code::Reconfirm);
    struct stat finalOpened{},finalName{};
    auto unchanged=[&](const struct stat& value) {
        return value.st_dev==opened.st_dev&&value.st_ino==opened.st_ino&&value.st_nlink==1&&
            value.st_uid==::geteuid()&&!(value.st_mode&0077)&&S_ISREG(value.st_mode)&&value.st_size==after.st_size&&
            value.st_mtim.tv_sec==after.st_mtim.tv_sec&&value.st_mtim.tv_nsec==after.st_mtim.tv_nsec&&
            value.st_ctim.tv_sec==after.st_ctim.tv_sec&&value.st_ctim.tv_nsec==after.st_ctim.tv_nsec;
    };
    registry::require(!::fstat(file.value,&finalOpened)&&
        !::fstatat(drafts.fd(),proof.name.c_str(),&finalName,AT_SYMLINK_NOFOLLOW)&&
        unchanged(finalOpened)&&unchanged(finalName),registry::Code::Uncertain);
    return proof.folder/proof.name;
}

namespace {
Obj readBook(const Account& account,QString id,JsonSnapshot* current=nullptr) {
    if(id.isEmpty()){
        auto observed=snapshot(account.base/"rules/current.json",true);auto ptr=observed.object;
        if(current)*current=std::move(observed);
        if(ptr.isEmpty())return {{"rules",Arr{}},{"autoIn",false},{"autoOut",false}};
        id=version(ptr);
    }
    ensure(validId(id));
    auto data=json(account.base/"rules"/str(id)/"rules.json");
    ensure(version(data)==id && data["format"]==1 && data["rules"].isArray() &&
           data["owner"]==pathString(account.account.filename()));
    return data;
}
}
Obj Account::book(QString id) const {
    registry::require(sameTarget(),registry::Code::Reconfirm);return readBook(*this,std::move(id));
}
QStringList Account::history() const {
    QStringList out;
    auto cur=book();
    while(!version(cur).isEmpty()) {
        const auto id=version(cur);
        ensure(!out.contains(id) && out.size()<10000);
        out<<id;
        auto prev=cur["previous"].toString();
        if(prev.isEmpty())break;
        cur=book(prev);
    }
    return out;
}
bool pending(const Obj& book){
    for(auto v:book["rules"].toArray()){
        const auto r=v.toObject();
        if(!r["error"].toString().isEmpty()&&!r["excluded"].toBool())return true;
    }
    return false;
}
void Account::save(Obj data) const {
    AccountLock lock(*this);
    JsonSnapshot current;const auto previous=version(readBook(*this,{},&current));
    ensure(version(data)==previous && data["rules"].isArray());
    const auto registry=folders();
    const auto names=registry.keys();
    ensure(!(pending(data)&&(data["autoIn"].toBool()||data["autoOut"].toBool())));
    QSet<QString> ids;
    for(auto v:data["rules"].toArray()) {
        const auto r=v.toObject();
        const auto id=r["id"].toString();
        ensure(!id.isEmpty()&&!ids.contains(id));ids.insert(id);
        if(r["error"].toString().isEmpty()&&!r["excluded"].toBool())
            ensure(validate(r,names).isEmpty());
    }
    const auto id=uuid();
    data["format"]=1;data["owner"]=pathString(account.filename());
    data["bindings"]=targets(data,registry);
    data["previous"]=previous;data["version"]=id;
    const auto injected=mail::runtime::injectedTime();
    data["time"]=(injected?QDateTime::fromSecsSinceEpoch(*injected).toUTC():QDateTime::currentDateTimeUtc()).toString(Qt::ISODateWithMs);
    lock.check("before-rules-directory");
    auto rules=lock.base.child("rules",true);
    // A failed generation is retained. A stat followed by name-based removal
    // cannot prove that the same directory still occupies that name.
    publishGeneration(rules,str(id),data,lock);
    publish(rules,"current.json",{{"version",id}},lock,current);
}
namespace {
Obj readFolders(const Account& selected,const JsonSnapshot& observed) {
    const auto& account=selected.account;const auto& storage=selected.storage;
    Obj result;
    std::vector<mail::Folder> all;
    for(const auto& n:mail::topNames){
        if(storage.managed()){if(n!="User")result[pathString(n)]="managed:"+storage.accountId+":"+pathString(n);}
        else if(mail::realDir(account/n))mail::collect(account,account/n,all,1);
    }
    for(auto& f:all){
        auto name=pathString(f.path.lexically_relative(account));
        if(safeRelative(name))result[name]=stamp(f.path);
    }
    const auto& extra=observed.object;
    for(auto it=extra.begin();it!=extra.end();++it) {
        ensure(safeRelative(it.key()) && validId(it.value().toString()));
        if(!result.contains(it.key()) && result.contains(it.key().section('/',0,-2)))
            result[it.key()]=it.value();
    }
    return result;
}
JsonSnapshot readState(const Account& account) {
    auto result=snapshot(account.base/"state.json",true);const auto& o=result.object;
    ensure(o.isEmpty() || (o["format"]==1 && o["items"].isObject() && validId(version(o)) &&
           o["owner"]==pathString(account.account.filename())));return result;
}
}
Obj Account::folders() const {
    registry::require(sameTarget(),registry::Code::Reconfirm);return readFolders(*this,snapshot(base/"folders.json",true));
}
void Account::createFolder(QString relative) const {
    AccountLock lock(*this);
    const auto observed=snapshot(lock.base,"folders.json",true);const auto existing=readFolders(*this,observed);
    ensure(safeRelative(relative) && relative.contains('/') &&
           existing.contains(relative.section('/',0,-2)) && !existing.contains(relative));
    auto extra=observed.object;
    extra[relative]=uuid();
    publish(lock.base,"folders.json",extra,lock,observed);
}
Obj Account::state() const{
    registry::require(sameTarget(),registry::Code::Reconfirm);
    return readState(*this).object;
}
namespace {
bool contains(const Query& q,const QString& folder) {
    return folder==q.folder || (q.recursive&&folder.startsWith(q.folder+"/"));
}
// IDs include the source relative path and occurrence number among byte-identical
// records. An appended record cannot renumber older messages in the same .txt.
void scan(const Account& account,const Query& q,const Obj& state,const Obj& registry,int& errors,
          Job& job,const std::function<void(Row)>& visit) {
    ensure(registry.contains(q.folder));
    const auto items=state["items"].toObject();
    std::set<fs::path> files;
    for(auto it=registry.begin();it!=registry.end();++it){
        if(!contains(q,it.key()))continue;
        const auto folder=account.storage.managed()&&it.key()=="草稿"?account.storage.drafts:account.account/str(it.key());
        if(!mail::realDir(folder))continue;
        for(auto& f:mail::children(folder,false)){
            auto ext=mail::native_detail::lower(f.extension().native());
            if(ext==".txt" || (it.key()=="草稿"&&ext==".eml"&&f.filename().native().starts_with("draft-")))
                files.insert(f);
        }
    }
    QMultiMap<QString,QString> copies;
    for(auto it=items.begin();it!=items.end();++it) {
        auto s=it.value().toObject();
        auto src=s["source"].toString();
        ensure(safeRelative(src) && src.contains('/'));
        if(!contains(q,s["folder"].toString()))continue;
        files.insert(account.source(src));
        if(it.key()!=s["origin"].toString())copies.insert(s["origin"].toString(),it.key());
    }
    job.total=int(files.size());
    for(auto& file:files) {
        if(job.cancel)break;
        const auto rel=account.storage.managed()?"草稿/"+pathString(file.filename()):pathString(file.lexically_relative(account.account));
        const auto original=rel.section('/',0,-2);
        const auto prefix=rel.toUtf8()+'\0';
        std::vector<mail::Message> records;
        try {
            if(file.extension()==".eml"){
                ensure(original=="草稿" && file.filename().native().starts_with("draft-"));
                auto bytes=readFile(file,20*1024*1024);
                auto m=mail::draft_detail::parse(bytes);m.file=file;
                m.digest=str(hash(bytes));m.bytes=bytes.size();m.outgoing=true;
                m.headers={{"from",m.from},{"to",m.to},{"date",m.date},{"subject",m.subject}};
                records.push_back(std::move(m));
            } else {
                records=mail::readTagged(account.account,file,[](mail::Message& m,std::string_view raw){
                    m.digest=str(hash(QByteArrayView(raw.data(),raw.size())));
                });
            }
        } catch(const std::exception&) { ++errors;++job.count;continue; }
        QHash<QString,int> index;
        for(auto& msg:records) {
            if(job.cancel)break;
            const auto digest=QString::fromStdString(msg.digest);
            const auto origin=hash(prefix+digest.toUtf8()+":"+QByteArray::number(index[digest]++));
            auto ids=copies.values(origin);
            ids.prepend(origin);
            for(const auto& id:ids) {
                if(!q.ids.isEmpty()&&!q.ids.contains(id))continue;
                auto s=items.value(id).toObject();
                if(s.isEmpty())s={{"folder",original},{"origin",origin},{"source",rel}};
                if(!registry.contains(s["folder"].toString())) s["folder"]=original;
                if(!contains(q,s["folder"].toString()))continue;
                if(id==ids.last())visit({id,s,std::move(msg)});
                else visit({id,s,msg});
            }
        }
        ++job.count;
    }
}
}
QList<Row> Account::rows(const Query& q,int& errors) const {
    Job job;
    QList<Row> out;
    scan(*this,q,state(),folders(),errors,job,[&](Row r){out.append(std::move(r));});
    return out;
}
bool changed(const Change& c){
    return c.plan.hold.isEmpty()&&!c.plan.hits.isEmpty()&&
           (c.before!=c.plan.after||!c.plan.copies.empty());
}
Preview Account::trial(const Query& q,const Obj& rules,Job& job,bool automatic) const {
    auto registry=folders();
    auto names=registry.keys();
    const auto data=state();
    if(rules.contains("bindings"))ensure(targets(rules,registry)==rules["bindings"].toObject());
    Preview out;
    out.query=q;out.automatic=automatic;
    out.registry=key(registry);out.rulesVersion=key(rules);out.stateVersion=key(data);
    int errors=0;
    scan(*this,q,data,registry,errors,job,[&](Row r) {
        auto plan=evaluate(r.msg,r.state,rules,names,r.msg.outgoing,automatic,true);
        if(!plan.hold.isEmpty())++out.held;
        else if(!plan.hits.isEmpty())++out.matched;
        Change c{r.id,QString::fromStdString(r.msg.subject),r.state,std::move(plan)};
        if(changed(c))++out.changed;
        out.items<<std::move(c);
    });
    out.cancelled=job.cancel.load();
    if(!out.cancelled)ensure(!errors && (q.ids.isEmpty() || q.ids.size()==out.items.size()));
    return out;
}
Result Account::apply(const Preview& preview,Job& job) const {
    ensure(!preview.cancelled && (preview.automatic==!preview.event.isEmpty()));
    AccountLock lock(*this);
    const auto observed=readState(*this);auto prev=observed.object;
    const auto rules=book();
    ensure(preview.rulesVersion==key(rules)&&preview.stateVersion==key(prev));
    // Re-read the exact scope before committing. Detect additions, edits, changed
    // subfolders or externally modified attachments. Never trust a caller's plan.
    auto check=trial(preview.query,rules,job,preview.automatic);
    if(check.cancelled)return {0,true};
    registry::require(check.stateVersion==key(prev),registry::Code::Conflict);
    ensure(check.registry==preview.registry&&check.items.size()==preview.items.size());
    for(qsizetype i=0;i<check.items.size();++i) {
        const auto& a=check.items[i];const auto& b=preview.items[i];
        ensure(a.id==b.id && a.before==b.before && a.plan.after==b.plan.after &&
               a.plan.copies==b.plan.copies && a.plan.hold==b.plan.hold && a.plan.hits==b.plan.hits);
    }
    Obj items=prev.value("items").toObject(), before,after;
    const auto runId=uuid();
    int committed=0;
    for(const auto& c:check.items) {
        if(job.cancel)break;
        if(!changed(c))continue;
        if(c.before!=c.plan.after){
            before[c.id]=items.contains(c.id)?items.value(c.id):QJsonValue(QJsonValue::Null);
            items[c.id]=c.plan.after; after[c.id]=c.plan.after;
        }
        for(auto copy:c.plan.copies){
            const auto id=uuid();
            before[id]=QJsonValue::Null;
            items[id]=copy; after[id]=copy;
        }
        ++committed;
    }
    if(job.cancel&&!committed)return {0,true};
    if(!committed&&preview.event.isEmpty())return {};
    if(!preview.event.isEmpty()){
        auto seen=prev["seen"].toObject();
        ensure(!seen.contains(preview.event));
        seen[preview.event]=runId; prev["seen"]=seen;
    }
    if(committed) {
        // Journal and current state share one atomic rename, so neither can be
        // published without the other. Keep the last reversible batch.
        prev["undo"]=Obj{{"run",runId},{"rules",version(rules)},{"before",before},{"after",after}};
    }
    prev["format"]=1;prev["owner"]=pathString(account.filename());prev["version"]=runId;
    prev["items"]=items;
    ensure(key(folders())==preview.registry);
    publish(lock.base,"state.json",prev,lock,observed);
    return {committed,job.cancel.load()};
}
int Account::undo() const {
    AccountLock lock(*this);
    const auto observed=readState(*this);auto data=observed.object;
    auto undo=data["undo"].toObject();
    auto items=data["items"].toObject(),after=undo["after"].toObject(),before=undo["before"].toObject();
    ensure(!after.isEmpty()&&before.keys()==after.keys());
    for(auto it=before.begin();it!=before.end();++it){
        ensure(items[it.key()]==after[it.key()]);
        if(it.value().isNull())items.remove(it.key());
        else items[it.key()]=it.value();
    }
    data.remove("undo");data["items"]=items;data["version"]=uuid();
    publish(lock.base,"state.json",data,lock,observed);
    return before.size();
}
Result Account::onCommit(Event type,const QString& id,const QString& eventId) const {
    const bool send=type==Event::AcceptedSent;
    if((!send&&type!=Event::NewInbox)||eventId.isEmpty())return {};
    const QString folder=send?"送信済み":"受信";
    const auto token=hash((folder+":"+eventId+":"+id).toUtf8());
    const auto prev=state();
    if(prev["seen"].toObject().contains(token))return {};
    const auto rules=book();
    if(!rules[send?"autoOut":"autoIn"].toBool())return {};
    Query query{folder,false,{id}};
    int errors=0;
    auto row=rows(query,errors);
    ensure(!errors&&row.size()==1&&row[0].msg.outgoing==send&&row[0].state["origin"]==id &&
           row[0].state["source"].toString().section('/',0,-2)==folder);
    Job job;
    auto p=trial(query,rules,job,true);
    ensure(!p.held);
    p.event=token;
    return apply(p,job);
}
} // namespace gg
