#include "filestore.hpp"
#include "generation_migration.hpp"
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
    std::optional<registry::Identity> ownedDrafts;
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
    void bindBase(const registry::io::Directory& base) {
        std::lock_guard guard(mutex);
        registry::require(bool(sidecars),registry::Code::Reconfirm);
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
        if(before.draftIdentity!=current.draftIdentity){
            if(before.draftIdentity||!ownedDrafts||current.draftIdentity!=ownedDrafts)return false;
            before.draftIdentity=current.draftIdentity;
        }
        return before==current;
    }
};
namespace {
generation::Stream boxStream(const Account&);
void checkBox(const Account&);
}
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
    registry::io::Directory config;
    registry::io::WriteLock terminalWrite;
    registry::io::Directory base;
    Lease lease;
    Obj dependencies;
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
        auto result=parent.child(name);
        syncPreparation(parent,result,observer);
        return result;
    }
    static registry::io::Directory profileDirectory(const Account& a,const Created& observer) {
        registry::require(a.locator->format2()&&a.sameTarget()&&a.storage.writable,registry::Code::Reconfirm);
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
        registry::require(expected.has_value(),registry::Code::Reconfirm);
        auto result=accounts.child(a.base.filename().native());
        registry::require(result.identity()==*expected,registry::Code::Reconfirm);
        syncPreparation(accounts,result,observer);
        return result;
    }
    AccountLock(const Account& a,Created observer={},bool verifying=false):account(a),created(std::move(observer)),
        profile(profileDirectory(a,created)),write(profile),
        config(a.locator->config(),false,true),terminalWrite(config),
        base(baseDirectory(a,profile,created)),lease(base.fd()),dependencies(a.locator->validateWrite(a.storage)) {
        a.selection_->bindBase(base);
        check("after-lock");
        if(!verifying)checkBox(a);
    }
    void check(const char* stage) const {
        if(account.checkpoint_)account.checkpoint_(stage);
        write.check();terminalWrite.check();profile.check();config.check();base.check();
        account.selection_->check();
        registry::require(account.locator->validateWrite(account.storage,false)==dependencies,registry::Code::Reconfirm);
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
// Format 1 is read-only. No format 2 operation consults these file names.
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
    result.object=generation::parse(result.bytes,maxFile);
    ensure(!result.object.isEmpty());return result;
}
JsonSnapshot snapshot(const fs::path& file,bool optional=false) {
    struct stat named{};
    if(::lstat(file.c_str(),&named)) {
        registry::require(errno==ENOENT,registry::Code::Permission);registry::require(optional);return {file};
    }
    registry::io::Directory parent(file.parent_path(),false,true);return snapshot(parent,file.filename().native(),optional);
}
Obj json(const fs::path& file,bool optional=false) {return snapshot(file,optional).object;}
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
    try{
        if(!locator->format2()||!sameTarget()||!locator->resolve(account).writable)return false;
        checkBox(*this);
        return true;
    }
    catch(const registry::Error& error){if(error.code==registry::Code::Resource)throw;return false;}
    catch(const mail::DraftResourceUnavailable&){throw registry::Error(registry::Code::Resource);}
    catch(const fs::filesystem_error& error){
        // mail::collect の列挙失敗も、FD 不足と対象の検証失敗を区別する。
        if(error.code()==std::errc::too_many_files_open||error.code()==std::errc::too_many_files_open_in_system)
            throw registry::Error(registry::Code::Resource);
        return false;
    }
    catch(const std::runtime_error&){
        // readFolders の実親欠落・仮想名の衝突等で mail::ensure が失敗した。
        return false;
    }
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

struct Approval {
    AccountReference target;
    Obj dependencies,head,values,folders,branches,scope;
    QString operationId,decision;
};
namespace {
generation::Stream boxStream(const Account& a) {
    const auto p=a.storage.profileId;
    return {a.base/"meta",a.locator->config()/"profiles"/str(p)/"checks",p,
        a.locator->installationId(),"box/"+pathString(a.base.filename())};
}

void knownFields(const Obj& object,std::initializer_list<const char*> allowed) {
    for(auto it=object.begin();it!=object.end();++it)
        registry::require(std::any_of(allowed.begin(),allowed.end(),[&](auto name){return it.key()==name;}));
}
void checkState(const Obj& o,const QString& owner) {
    knownFields(o,{"format","owner","version","items","undo","seen"});
    registry::require(o["format"]==1&&o["owner"]==owner&&validId(version(o))&&o["items"].isObject());
    auto rows=[](const Obj& items,bool before){
        for(auto it=items.begin();it!=items.end();++it){
            if(before&&it.value().isNull())continue;
            const auto row=it.value().toObject();
            knownFields(row,{"source","origin","folder","read","mark","color","memo"});
            const auto origin=row["origin"].toString(),source=row["source"].toString();
            registry::require((it.key()==origin||validId(it.key()))&&origin.size()==64&&
                safeRelative(source)&&source.contains('/')&&safeRelative(row["folder"].toString()));
            for(auto flag:{"read","mark"})registry::require(!row.contains(flag)||row[flag].isBool());
            for(auto text:{"color","memo"})registry::require(!row.contains(text)||row[text].isString());
        }
    };
    const auto items=o["items"].toObject();
    rows(items,false);
    if(o.contains("seen")){
        registry::require(o["seen"].isObject());
        for(auto id:o["seen"].toObject())registry::require(validId(id.toString()));
    }
    if(!o.contains("undo"))return;
    const auto journal=o["undo"].toObject();
    const auto before=journal["before"].toObject(),after=journal["after"].toObject();
    registry::require(journal.size()==4&&validId(journal["run"].toString())&&journal["rules"].isString()&&
                      before.keys()==after.keys()&&!after.isEmpty()&&before!=after);
    rows(before,true);rows(after,false);
    for(auto it=after.begin();it!=after.end();++it)
        registry::require(items.value(it.key())==it.value()&&before.value(it.key())!=it.value());
}
void checkBook(const Obj& book,const QString& owner,const QString& id) {
    knownFields(book,{"format","owner","version","previous","time","rules","bindings","imports","autoIn","autoOut"});
    registry::require(version(book)==id&&book["format"]==1&&book["rules"].isArray()&&book["owner"]==owner&&
        book["previous"].isString()&&book["bindings"].isObject());
    for(auto flag:{"autoIn","autoOut"})registry::require(!book.contains(flag)||book[flag].isBool());
    registry::require(!book.contains("time")||book["time"].isString());
    registry::require(!book.contains("imports")||book["imports"].isObject());
    for(auto item:book["imports"].toObject()){
        const auto record=item.toObject();
        knownFields(record,{"base","checksum","encoding","rawBase64","decisions"});
        registry::require(record["base"].isArray()&&record["checksum"].isString()&&record["encoding"].isString()&&
            record["rawBase64"].isString()&&record["decisions"].isArray());
    }
    QSet<QString> ids;
    for(const auto value:book["rules"].toArray()){
        const auto rule=value.toObject();
        knownFields(rule,{"id","name","enabled","direction","mode","next","line","raw","excluded",
            "error","unresolved","condition","actions","sourceKey","slot"});
        const auto ruleId=rule["id"].toString();
        registry::require(!ruleId.isEmpty()&&!ids.contains(ruleId));ids.insert(ruleId);
    }
    const auto bindings=book["bindings"].toObject();
    for(auto it=bindings.begin();it!=bindings.end();++it)
        registry::require(safeRelative(it.key())&&!it.value().toString().isEmpty());
    registry::require(targets(book,bindings)==bindings);
}
// scan が実体と親の DAG を照合した後、B ごとにルール版とその導入元を対応付ける。
// 状態更新や分岐解決は既存の版を継承するだけで、復元元の世代にはならない。
struct RuleIndex {
    QMap<QString,Obj> refs,origins;
    void load(const fs::path& root,const QString& owner,const generation::Stream& s,
              const generation::Snapshot& snap,bool restoring=false){
        using registry::require;
        bool restored=false;
        QString initial;
        for(auto it=snap.commits.cbegin();it!=snap.commits.cend();++it){
            const auto& record=it.value();
            const auto parents=record["parents"].toArray();
            if(parents.size()>1)continue; // headsOf が chosen の values と照合済み
            const auto values=record["values"].toObject();
            const auto prior=parents.isEmpty()?Obj{}:
                snap.commits.value(parents.first().toObject()["id"].toString())["values"].toObject();
            const auto ref=values["rules"].toObject();
            if(record["kind"]=="restore"){
                restored=true;
                require(!ref.isEmpty()&&ref!=prior["rules"].toObject()&&
                        values["folders"]==prior["folders"]&&values["state"]==prior["state"]);
            }
            if(ref==prior["rules"].toObject())continue;
            const auto id=ref["id"].toString();
            require(registry::uuid4(id)&&!refs.contains(id));
            refs[id]=ref;
            origins[id]={{"type","generation"},{"ref",snap.refs.value(it.key())}};
            if(parents.isEmpty())initial=it.key();
        }
        if(!initial.isEmpty()){
            const auto inventory=migration2::inventory(root);
            const auto key=s.name.mid(4);
            if(auto rules=inventory.rules.find(key);rules!=inventory.rules.end()){
                auto origin=snap.refs.value(initial);origin["stream"]=s.name;
                require(inventory.ready["profileId"]==s.profileId&&inventory.owners.at(key)==owner&&
                        inventory.origins.at(key)==origin);
                for(const auto& [v,ref]:rules->second){
                    require(validId(v)&&ref["id"]==v&&!refs.contains(v));
                    refs[v]=ref;
                    origins[v]={{"type","importedRule"},{"ref",ref}};
                }
            }
        }
        if(restored||restoring)validate(s,snap,owner);
    }

    void validate(const generation::Stream& s,const generation::Snapshot& snap,const QString& owner) const {
        using registry::require;
        QMap<QString,QStringList> children;
        QMap<QString,QString> sources;
        for(auto it=refs.cbegin();it!=refs.cend();++it){
            const auto id=it.key();
            const auto book=generation::readObject(s,it.value());
            checkBook(book,owner,id);
            const auto previous=book["previous"].toString();
            children[previous].append(id);
            const auto origin=origins.value(id);
            const auto record=origin["type"]=="generation"?
                snap.commits.value(origin["ref"].toObject()["id"].toString()):Obj{};
            const auto parents=record["parents"].toArray();
            if(parents.isEmpty()){
                // 移行時の起点と旧版だけが旧版の previous を持てる。
                require(previous.isEmpty()||origins.value(previous)["type"]=="importedRule");
                continue;
            }
            const auto parent=snap.commits.value(parents.first().toObject()["id"].toString());
            require(previous==parent["values"].toObject()["rules"].toObject()["id"].toString());
            if(record["kind"]!="restore")continue;
            const auto from=record["restoredFrom"].toObject();
            auto source=from["ref"].toObject()["id"].toString();
            if(from["type"]=="generation")
                source=snap.commits.value(source)["values"].toObject()["rules"].toObject()["id"].toString();
            require(!source.isEmpty()&&source!=previous&&origins.value(source)==from);
            const auto original=generation::readObject(s,refs.value(source));
            require(book["autoIn"]==false&&book["autoOut"]==false&&
                    book["rules"]==original["rules"]&&book["imports"]==original["imports"]);
            sources[id]=source;
        }
        // previous を逆向きに一度だけたどる。枝を出るときに祖先集合から外す。
        // 直前版・自分・子孫・兄弟を認めず、起点から届かない循環や欠落も拒否する。
        QStringList stack=children.value(QString{});
        QSet<QString> ancestors;
        qsizetype visited=0;
        while(!stack.isEmpty()){
            const auto id=stack.takeLast();
            if(ancestors.remove(id))continue;
            require(ancestors.size()<10000&&(!sources.contains(id)||ancestors.contains(sources.value(id))));
            ++visited;ancestors.insert(id);
            stack.append(id);stack.append(children.value(id));
        }
        require(visited==refs.size());
    }
};
}
void validateRuleRestores(const fs::path& root,const QString& owner,const generation::Stream& s,
                          const generation::Snapshot& snap){
    if(std::any_of(snap.commits.cbegin(),snap.commits.cend(),[](const Obj& row){return row["kind"]=="restore";}))
        RuleIndex{}.load(root,owner,s,snap);
}
namespace {
// B is one logical snapshot. Never obtain folders, rules and state from
// different tips, even while another process changes the selected account.
struct BoxRead {
    const Account& account;
    std::optional<generation::Stream> stream;
    generation::Snapshot snapshot;
    RuleIndex rules;
    explicit BoxRead(const Account& a,bool restoring=false):account(a) {
        if(a.locator->format2()){
            stream=boxStream(a);
            snapshot=generation::inspect(*stream);
            (void)snapshot.head();
            rules.load(a.locator->root(),pathString(a.account.filename()),*stream,snapshot,restoring);
        }else registry::require(!a.storage.writable,registry::Code::Reconfirm);
    }
    BoxRead(const Account& a,generation::Stream s,generation::Snapshot branches,const QString& chosen)
        :account(a),stream(std::move(s)),snapshot(std::move(branches)) {
        registry::require(snapshot.heads.contains(chosen),registry::Code::Reconfirm);
        snapshot.heads={chosen};
        rules.load(a.locator->root(),pathString(a.account.filename()),*stream,snapshot);
    }
    Obj body(const QString& name) const {
        if(stream)return generation::body(*stream,snapshot,name);
        return json(account.base/(str(name)+".json"),true);
    }
    Obj state() const {
        const auto o=body("state");
        if(!o.isEmpty()||(stream&&!snapshot.values()["state"].isNull()))
            checkState(o,pathString(account.account.filename()));
        return o;
    }
};
Obj readFolders(const Account& selected,const Obj& extra) {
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
    QSet<QString> ids;
    for(auto it=extra.begin();it!=extra.end();++it) {
        const auto id=it.value().toString();
        ensure(safeRelative(it.key())&&it.key().contains('/')&&validId(id)&&!ids.contains(id));
        for(const auto& part:it.key().split('/'))
            ensure(!mail::native_detail::resourceDir(str(part))&&part!="受信ログ"&&part!="送信ログ"&&part!=".ggmail");
        ensure(!result.contains(it.key())&&result.contains(it.key().section('/',0,-2)));
        result[it.key()]=id;ids.insert(id);
    }
    return result;
}
struct RuleHistory {
    Obj current{{"rules",Arr{}},{"autoIn",false},{"autoOut",false}};
    Obj requested,restoredFrom;
    QStringList ids;
    QList<Account::RuleVersion> versions;
};
// Only a commit Ref or a checked migration inventory can authorize a
// previous rule body. In particular an orphan object is never a fallback.
RuleHistory books(const BoxRead& box,const QString& requested={}) {
    const auto& a=box.account;
    const auto owner=pathString(a.account.filename());
    RuleHistory out;
    QString id;
    if(box.stream)id=box.snapshot.values()["rules"].toObject()["id"].toString();
    else id=version(json(a.base/"rules/current.json",true));
    QSet<QString> seen;
    while(!id.isEmpty()){
        ensure(validId(id)&&!seen.contains(id)&&seen.size()<10000);
        seen.insert(id);out.ids<<id;
        if(box.stream)registry::require(box.rules.refs.contains(id)&&box.rules.origins.contains(id));
        const auto data=box.stream?generation::readObject(*box.stream,box.rules.refs.value(id)):
            json(a.base/"rules"/str(id)/"rules.json");
        checkBook(data,owner,id);
        // 旧版では time を省略できる。表示のための読取りで null を追加しない。
        out.versions.append({id,data.value("time").toString(),data.value("rules").toArray().size()});
        if(out.ids.size()==1)out.current=data;
        if(id==requested){out.requested=data;out.restoredFrom=box.rules.origins.value(id);}
        id=data.value("previous").toString();
    }
    ensure(requested.isEmpty()||!out.requested.isEmpty());
    return out;
}
Obj checkContents(const BoxRead& box) {
    const auto folders=readFolders(box.account,box.body("folders"));
    const auto state=box.state();
    for(auto item:state["items"].toObject())
        registry::require(folders.contains(item.toObject()["folder"].toString()),registry::Code::Conflict);
    const auto history=books(box);
    auto rules=state["undo"].toObject()["rules"].toString();
    registry::require(rules.isEmpty()||history.ids.contains(rules),registry::Code::Conflict);
    return folders;
}
void checkBox(const Account& account) {
    (void)checkContents(BoxRead(account));
}
std::shared_ptr<Approval> capture(const BoxRead& box,const Obj& folders) {
    auto proof=std::make_shared<Approval>();
    proof->target=box.account.reference();proof->folders=folders;
    if(box.stream){
        proof->head=box.snapshot.ref();proof->values=box.snapshot.values();
        if(proof->target.storage.writable)
            proof->dependencies=box.account.locator->validateWrite(box.account.storage,false);
    }
    return proof;
}
void checkApproval(const AccountLock& lock,const BoxRead& box,const Approval& proof) {
    registry::require(box.stream&&proof.target==box.account.reference()&&proof.dependencies==lock.dependencies&&
        proof.head==box.snapshot.ref()&&proof.values==box.snapshot.values()&&
        proof.folders==readFolders(box.account,box.body("folders")),registry::Code::Conflict);
}
void saveBox(const AccountLock& lock,const BoxRead& box,generation::Change change,
             const Approval& proof,const std::function<void()>& recheck={}) {
    checkApproval(lock,box,proof);
    change.evidence={{"target",lock.dependencies},{"head",proof.head},{"values",proof.values},
        {"folders",key(proof.folders)},{"decision",proof.decision}};
    if(!proof.scope.isEmpty())change.evidence["scope"]=proof.scope;
    change.validate=[&]{
        lock.check("validate-box");
        registry::require(proof.folders==readFolders(box.account,box.body("folders")),registry::Code::Conflict);
        if(recheck)recheck();
    };
    generation::commit(*box.stream,box.snapshot,std::move(change));
}
}
std::pair<AccountReference,QStringList> Account::listEntry(const registry::Mailbox& listed,
                                                          std::shared_ptr<registry::StorageLocator> locator) {
    auto a=forListing(listed,std::move(locator));
    // This row carries no authority to operate. The list producer already
    // verified the registry. Pin only this mailbox while reading its B tip.
    std::optional<registry::io::ReadLock> lock;
    Obj extra;
    if(listed.writable){
        lock.emplace(registry::io::Directory(a.base.parent_path().parent_path(),false,true));
        generation::Stream s{a.base/"meta",{},listed.profileId,{},"box/"+pathString(a.base.filename())};
        const auto snapshot=generation::inspect(s);
        if(snapshot.heads.size()==1&&snapshot.pending.isEmpty()&&snapshot.uncertain.isEmpty()){
            validateRuleRestores(a.locator->root(),pathString(a.account.filename()),s,snapshot);
            extra=generation::body(s,snapshot,"folders");
        }
        // For an interrupted save or a branch, only list the real folders.
        // Selection opens the account for verification, never a provisional tip.
    }else extra=json(a.base/"folders.json",true);
    auto names=readFolders(a,extra).keys();
    if(lock)lock->check();
    a.selection_->check();
    return {a.selection_->reference(listed),std::move(names)};
}
Obj Account::book(QString id) const {
    registry::require(sameTarget(),registry::Code::Reconfirm);
    auto history=books(BoxRead(*this),id);
    return id.isEmpty()?history.current:history.requested;
}
QStringList Account::history() const {
    registry::require(sameTarget(),registry::Code::Reconfirm);
    return books(BoxRead(*this)).ids;
}
QList<Account::RuleVersion> Account::ruleVersions() const {
    registry::require(sameTarget(),registry::Code::Reconfirm);
    return books(BoxRead(*this)).versions;
}
bool pending(const Obj& book){
    for(auto v:book["rules"].toArray()){
        const auto r=v.toObject();
        if(!r["error"].toString().isEmpty()&&!r["excluded"].toBool())return true;
    }
    return false;
}
std::shared_ptr<const Approval> Account::confirmChange() const {
    BoxRead box(*this);
    return capture(box,readFolders(*this,box.body("folders")));
}
void Account::save(Obj data,QString restoredVersion,std::shared_ptr<const Approval> approval) const {
    AccountLock lock(*this);
    BoxRead box(*this,!restoredVersion.isEmpty());
    const auto history=books(box,restoredVersion);
    const auto previous=version(history.current);
    ensure(version(data)==previous&&history.ids.size()<10000);
    if(!restoredVersion.isEmpty()){
        ensure(restoredVersion!=previous);
        data=history.requested;data["autoIn"]=false;data["autoOut"]=false;
    }
    ensure(data["rules"].isArray());
    const auto folders=readFolders(*this,box.body("folders"));
    if(!approval)approval=capture(box,folders);
    const auto names=folders.keys();
    ensure(!(pending(data)&&(data["autoIn"].toBool()||data["autoOut"].toBool())));
    QSet<QString> ids;
    for(auto v:data["rules"].toArray()) {
        const auto r=v.toObject();
        const auto id=r["id"].toString();
        ensure(!id.isEmpty()&&!ids.contains(id));ids.insert(id);
        if(r["error"].toString().isEmpty()&&!r["excluded"].toBool())
            ensure(validate(r,names).isEmpty());
    }
    data["format"]=1;data["owner"]=pathString(account.filename());
    data["bindings"]=targets(data,folders);
    data["previous"]=previous;data["version"]=registry::newId();
    const auto injected=mail::runtime::injectedTime();
    data["time"]=(injected?QDateTime::fromSecsSinceEpoch(*injected).toUTC():QDateTime::currentDateTimeUtc()).toString(Qt::ISODateWithMs);
    generation::Change change;
    checkBook(data,pathString(account.filename()),version(data));
    change.checkpoint=checkpoint_;change.objects={{"rules",data}};
    if(!restoredVersion.isEmpty()){
        change.kind="restore";change.restoredFrom=history.restoredFrom;
    }
    saveBox(lock,box,std::move(change),*approval,[&]{ensure(books(box,restoredVersion).ids==history.ids);});
}
Obj Account::folders() const {
    registry::require(sameTarget(),registry::Code::Reconfirm);
    return readFolders(*this,BoxRead(*this).body("folders"));
}
void Account::createFolder(QString relative) const {
    AccountLock lock(*this);
    BoxRead box(*this);
    auto extra=box.body("folders");
    const auto existing=readFolders(*this,extra);
    ensure(safeRelative(relative) && relative.contains('/') &&
           existing.contains(relative.section('/',0,-2)) && !existing.contains(relative));
    extra[relative]=registry::newId();
    (void)readFolders(*this,extra);
    generation::Change change;
    change.checkpoint=checkpoint_;change.objects={{"folders",extra}};
    saveBox(lock,box,std::move(change),*capture(box,existing));
}
Obj Account::state() const{
    registry::require(sameTarget(),registry::Code::Reconfirm);
    return BoxRead(*this).state();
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
                ensure(registry.contains(s["folder"].toString()));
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
    registry::require(sameTarget(),registry::Code::Reconfirm);
    BoxRead box(*this);
    scan(*this,q,box.state(),readFolders(*this,box.body("folders")),errors,job,[&](Row r){out.append(std::move(r));});
    return out;
}
bool changed(const Change& c){
    return c.plan.hold.isEmpty()&&!c.plan.hits.isEmpty()&&
           (c.before!=c.plan.after||!c.plan.copies.empty());
}
namespace {
// Include the whole source file as well as the stable per-message id. A
// replacement with identical text, or an edited attachment, also expires
// approval. Stream the bytes and retain no mail or file name in checks/.
QString inputDigest(const fs::path& path) {
    auto file=mail::native_detail::openFile(path,false);
    struct stat before{},after{},named{};
    registry::require(file.fd>=0&&!::fstat(file.fd,&before)&&before.st_size>=0,registry::Code::Conflict);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    off_t length=0;char buffer[65536];
    for(;;){
        auto n=::read(file.fd,buffer,sizeof buffer);if(n<0&&errno==EINTR)continue;
        registry::require(n>=0&&n<=before.st_size-length,registry::Code::Conflict);
        if(!n)break;
        digest.addData(QByteArrayView(buffer,n));length+=n;
    }
    auto check=mail::native_detail::openFile(path,true);
    registry::require(check.fd>=0&&length==before.st_size&&!::fstat(file.fd,&after)&&
        !::fstat(check.fd,&named)&&unchanged(before,after)&&unchanged(after,named),registry::Code::Conflict);
    return QString::number(before.st_dev)+"-"+QString::number(before.st_ino)+"-"+QString::fromLatin1(digest.result().toHex());
}
Preview evaluateTrial(const Account& selected,const Query& q,const Obj& rules,Job& job,bool automatic,
                      const Obj& folders,const Obj& data,QString& decision) {
    const auto names=folders.keys();
    if(rules.contains("bindings"))ensure(targets(rules,folders)==rules["bindings"].toObject());
    Preview out;
    out.query=q;out.automatic=automatic;
    out.registry=key(folders);out.rulesVersion=key(rules);out.stateVersion=key(data);
    QCryptographicHash digest(QCryptographicHash::Sha256);
    std::set<fs::path> inputs;
    auto include=[&](const fs::path& path){
        if(!inputs.insert(path).second)return;
        digest.addData(hash(QByteArrayView(path.native())).toLatin1());
        digest.addData(inputDigest(path).toLatin1());
    };
    int errors=0;
    scan(selected,q,data,folders,errors,job,[&](Row r) {
        include(r.msg.file);
        for(const auto& file:r.msg.attachments)include(file);
        for(const auto& file:r.msg.html)include(file);
        auto plan=evaluate(r.msg,r.state,rules,names,r.msg.outgoing,automatic,true);
        if(!plan.hold.isEmpty())++out.held;
        else if(!plan.hits.isEmpty())++out.matched;
        Arr copies;for(const auto& copy:plan.copies)copies.append(copy);
        digest.addData(key({{"id",r.id},{"before",r.state},{"after",plan.after},{"copies",copies},
            {"hold",plan.hold},{"hits",Arr::fromStringList(plan.hits)}}).toLatin1());
        Change c{r.id,QString::fromStdString(r.msg.subject),r.state,std::move(plan)};
        if(changed(c))++out.changed;
        out.items<<std::move(c);
    });
    out.cancelled=job.cancel.load();
    if(!out.cancelled)ensure(!errors && (q.ids.isEmpty() || q.ids.size()==out.items.size()));
    auto ids=q.ids.values();ids.sort();
    decision=key({{"folder",q.folder},{"recursive",q.recursive},{"selection",Arr::fromStringList(ids)},
                  {"automatic",automatic},{"inputs",QString::fromLatin1(digest.result().toHex())},
                  {"rules",out.rulesVersion},{"state",out.stateVersion},{"folders",out.registry}});
    return out;
}
Preview recheckTrial(const BoxRead& box,const Preview& approved,Job& job) {
    QString decision;
    auto check=evaluateTrial(box.account,approved.query,books(box).current,job,approved.automatic,
                             readFolders(box.account,box.body("folders")),box.state(),decision);
    if(check.cancelled)return check;
    registry::require(decision==approved.approval->decision&&check.registry==approved.registry&&
        check.rulesVersion==approved.rulesVersion&&check.stateVersion==approved.stateVersion&&
        check.items.size()==approved.items.size()&&check.changed==approved.changed,registry::Code::Conflict);
    for(qsizetype i=0;i<check.items.size();++i) {
        const auto& a=check.items[i];const auto& b=approved.items[i];
        registry::require(a.id==b.id&&a.before==b.before&&a.subject==b.subject&&a.plan.after==b.plan.after&&
               a.plan.copies==b.plan.copies&&a.plan.hold==b.plan.hold&&a.plan.hits==b.plan.hits,registry::Code::Conflict);
    }
    return check;
}
}
Preview Account::trial(const Query& q,const Obj& rules,Job& job,bool automatic) const {
    registry::require(sameTarget(),registry::Code::Reconfirm);
    BoxRead box(*this);
    auto proof=capture(box,readFolders(*this,box.body("folders")));
    auto out=evaluateTrial(*this,q,rules,job,automatic,proof->folders,box.state(),proof->decision);
    out.operationId=proof->operationId=registry::newId();
    auto selection=q.ids.values();selection.sort();
    proof->scope={{"folder",hash(q.folder.toUtf8())},{"recursive",q.recursive},{"automatic",automatic},
                  {"selection",Arr::fromStringList(selection)}};
    out.approval=std::move(proof);
    return out;
}
Result Account::apply(const Preview& preview,Job& job) const {
    ensure(!preview.cancelled && (preview.automatic==!preview.event.isEmpty()));
    registry::require(preview.approval&&preview.operationId==preview.approval->operationId,registry::Code::Reconfirm);
    const auto runId=preview.operationId;
    AccountLock lock(*this);
    BoxRead box(*this);
    checkApproval(lock,box,*preview.approval);
    auto prev=box.state();
    const auto rules=books(box).current;
    auto check=recheckTrial(box,preview,job);
    if(check.cancelled)return {0,true,runId};
    Obj items=prev.value("items").toObject(), before,after;
    int committed=0;
    for(const auto& c:check.items) {
        if(job.cancel)break;
        if(!changed(c))continue;
        if(c.before!=c.plan.after){
            before[c.id]=items.contains(c.id)?items.value(c.id):QJsonValue(QJsonValue::Null);
            items[c.id]=c.plan.after; after[c.id]=c.plan.after;
        }
        for(auto copy:c.plan.copies){
            const auto id=registry::newId();
            registry::require(!items.contains(id),registry::Code::Conflict);
            before[id]=QJsonValue::Null;
            items[id]=copy; after[id]=copy;
        }
        ++committed;
    }
    if(job.cancel&&!committed)return {0,true,runId};
    if(!committed&&preview.event.isEmpty())return {0,false,runId};
    if(!preview.event.isEmpty()){
        auto seen=prev["seen"].toObject();
        ensure(!seen.contains(preview.event));
        seen[preview.event]=runId; prev["seen"]=seen;
    }
    if(committed)
        prev["undo"]=Obj{{"run",runId},{"rules",version(rules)},{"before",before},{"after",after}};
    prev["format"]=1;prev["owner"]=pathString(account.filename());prev["version"]=runId;
    prev["items"]=items;
    generation::Change change;
    checkState(prev,pathString(account.filename()));
    change.checkpoint=checkpoint_;change.id=runId;change.objects={{"state",prev}};
    saveBox(lock,box,std::move(change),*preview.approval,[&]{
        Job validation;
        (void)recheckTrial(box,preview,validation);
    });
    return {committed,job.cancel.load(),runId};
}
UndoConfirmation Account::confirmUndo() const {
    BoxRead box(*this);
    const auto data=box.state();
    UndoConfirmation result;
    auto proof=capture(box,readFolders(*this,box.body("folders")));
    proof->decision=key(data);
    result.approval_=std::move(proof);result.journal_=data["undo"].toObject();result.version_=version(data);
    return result;
}
int Account::undo(const UndoConfirmation& confirmed) const {
    registry::require(confirmed.available()&&confirmed.approval_,registry::Code::Reconfirm);
    AccountLock lock(*this);
    BoxRead box(*this);
    checkApproval(lock,box,*confirmed.approval_);
    auto approved=[&]{
        const auto data=box.state();
        registry::require(version(data)==confirmed.version_&&data["undo"]==confirmed.journal_&&
            key(data)==confirmed.approval_->decision,registry::Code::Conflict);
        return data;
    };
    auto data=approved();
    const auto& undo=confirmed.journal_;
    auto items=data["items"].toObject(),after=undo["after"].toObject(),before=undo["before"].toObject();
    ensure(validId(undo["run"].toString())&&!after.isEmpty()&&before.keys()==after.keys());
    for(auto it=before.begin();it!=before.end();++it){
        ensure(items[it.key()]==after[it.key()]);
        if(it.value().isNull())items.remove(it.key());
        else items[it.key()]=it.value();
    }
    data.remove("undo");data["items"]=items;data["version"]=registry::newId();
    generation::Change change;
    checkState(data,pathString(account.filename()));
    change.checkpoint=checkpoint_;change.objects={{"state",data}};
    saveBox(lock,box,std::move(change),*confirmed.approval_,[&]{(void)approved();});
    return before.size();
}
std::shared_ptr<const Approval> Account::confirmResolution(const generation::Snapshot& expected) const {
    auto approval=std::make_shared<Approval>();
    approval->target=reference();
    approval->dependencies=locator->validateWrite(storage,false);
    const auto stream=boxStream(*this);
    const auto current=generation::inspect(stream);
    registry::require(current.heads.size()>1&&current.pending.isEmpty()&&current.uncertain.isEmpty()&&
        current.heads==expected.heads&&current.refs==expected.refs&&current.commits==expected.commits,
        registry::Code::Conflict);
    // 全分岐に共通の導入元と復元履歴は一度だけ検証し、先端ごとに採用内容を照合する。
    BoxRead selected(*this,stream,current,current.heads.first());
    for(const auto& head:current.heads){
        selected.snapshot.heads={head};
        approval->branches[head]=Obj{{"ref",current.refs.value(head)},{"folders",key(checkContents(selected))}};
    }
    return approval;
}
generation::Snapshot Account::resolveBranch(const generation::Snapshot& expected,const QString& chosen,
                                           std::shared_ptr<const Approval> approval) const {
    registry::require(approval&&approval->branches.contains(chosen),registry::Code::Reconfirm);
    AccountLock lock(*this,{},true);
    const auto observed=confirmResolution(expected);
    registry::require(approval->target==observed->target&&approval->dependencies==lock.dependencies&&
        observed->dependencies==lock.dependencies&&approval->branches==observed->branches,registry::Code::Conflict);
    const auto stream=boxStream(*this);
    const BoxRead selected(*this,stream,expected,chosen);
    const auto folders=checkContents(selected);
    generation::Change change;
    change.kind="resolve";change.chosen=chosen;change.checkpoint=checkpoint_;
    change.evidence={{"target",lock.dependencies},{"branches",approval->branches},{"decision",chosen},
        {"values",selected.snapshot.values()},{"folders",key(folders)}};
    change.validate=[&]{
        lock.check("validate-resolution");
        registry::require(checkContents(selected)==folders,registry::Code::Conflict);
    };
    return generation::commit(stream,expected,std::move(change));
}
generation::Result Account::verifyOperation(const QString& id,bool complete,bool abort) const {
    registry::require(registry::uuid4(id)&&sameTarget()&&locator->format2(),registry::Code::Reconfirm);
    const auto stream=boxStream(*this);
    auto validateHistory=[&](const generation::Snapshot& snap){
        validateRuleRestores(locator->root(),pathString(account.filename()),stream,snap);
    };
    if(!complete&&!abort)return generation::verify(stream,id,false,false,{},validateHistory);
    AccountLock lock(*this,{},true);
    registry::io::Directory checks(stream.checks,false,true);
    const auto record=checks.read(str(id)+".json");
    registry::require(record.has_value(),registry::Code::Uncertain);
    const auto evidence=generation::parse(*record)["evidence"].toObject();
    // Verification reconstructs the approved trial against its original
    // parent. It never invokes apply or allocates replacement copy IDs.
    auto validate=[&]{
        lock.check("validate-verification");checks.check();
        registry::require(checks.read(str(id)+".json")==record&&evidence["target"]==lock.dependencies,registry::Code::Reconfirm);
        if(abort)return;
        const auto ref=evidence["values"].toObject()["folders"].toObject();
        const auto extra=ref.isEmpty()?Obj{}:generation::readObject(stream,ref);
        const auto folders=readFolders(*this,extra);
        registry::require(evidence["folders"]==key(folders),registry::Code::Reconfirm);
        if(!evidence.contains("scope"))return;
        auto original=generation::inspect(stream);
        const auto parent=evidence["head"].toObject();
        const auto prior=parent["id"].toString();
        registry::require(original.heads==QStringList{id}&&original.pending.isEmpty()&&
            (original.uncertain.isEmpty()||original.uncertain==QStringList{id})&&
            original.commits.value(id)["parents"].toArray()==Arr{parent}&&original.refs.value(prior)==parent,
            registry::Code::Reconfirm);
        original.uncertain.clear();original.heads={prior};
        original.commits.remove(id);original.refs.remove(id);
        const BoxRead box(*this,stream,std::move(original),prior);
        registry::require(box.snapshot.values()==evidence["values"],registry::Code::Reconfirm);
        const auto scope=evidence["scope"].toObject();
        knownFields(scope,{"folder","recursive","automatic","selection"});
        Query q;
        for(auto it=folders.begin();it!=folders.end();++it)
            if(hash(it.key().toUtf8())==scope["folder"])q.folder=it.key();
        q.recursive=scope["recursive"].toBool();
        for(auto item:scope["selection"].toArray())q.ids.insert(item.toString());
        Job job;QString decision;
        (void)evaluateTrial(*this,q,books(box).current,job,scope["automatic"].toBool(),folders,box.state(),decision);
        registry::require(decision==evidence["decision"],registry::Code::Reconfirm);
    };
    validate();
    return generation::verify(stream,id,complete,abort,validate,validateHistory);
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
