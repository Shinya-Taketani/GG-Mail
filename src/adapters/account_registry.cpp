#include "application/storage_locator.hpp"
#include "catalog.hpp"
#include "generation_migration.hpp"
#include "store.hpp"
#include <QDir>
#include <QSet>
#include <algorithm>
#include <climits>
#include <mutex>

namespace gg::registry {
namespace {
using namespace catalog;
std::string str(const QString& s){return s.toUtf8().toStdString();}
QString normalized(const std::string& s){return QString::fromStdString(s).normalized(QString::NormalizationForm_KC).toCaseFolded();}
void persistentOnly(const Error& e){
    if(e.code==Code::Resource||e.code==Code::Io||e.code==Code::Busy)throw;
}
struct Shared {
    io::ReadLock data,configuration;
    Shared(const fs::path& d,const fs::path& x):data(io::Directory(d,false,true)),configuration(io::Directory(x,false,true)){}
    void check() const {data.check();configuration.check();}
};
}
struct StorageLocator::Impl {
    fs::path root,config,d;
    IdSource ids;Checkpoint hook;Identity initial;
    std::unique_ptr<io::Directory> rootHandle;
    struct Candidate {std::optional<std::string> name;Identity identity;QString reservedAccount;};
    mutable std::map<QString,Candidate> candidates;
    mutable std::map<QString,QString> tokens;
    mutable std::map<std::string,QString> rejectedTokens;
    mutable QSet<QString> issued;
    mutable std::recursive_mutex mutex;
    QString issue() const {
        for(int attempt=0;attempt<32;++attempt){const auto v=ids();require(uuid4(v));if(!issued.contains(v)){issued.insert(v);return v;}}
        throw Error(Code::Invalid);
    }
    void point(const char* s) const {if(hook)hook(s);}
    void checkRoot() const {rootHandle->check();}
    void eraseCandidate(std::map<QString,Candidate>::iterator it) const {
        const auto key=it->second.identity.device+":"+it->second.identity.inode;
        if(const auto t=tokens.find(key);t!=tokens.end()&&t->second==it->first)tokens.erase(t);
        candidates.erase(it);
    }
    std::vector<Mailbox> candidatesList(bool review) const {
        checkRoot();std::vector<Mailbox> out;std::map<QString,int> names,identities;
        std::map<QString,QString> observed;QSet<QString> alive;
        for(const auto& path:mail::children(root,true)){
            const auto name=path.filename().native();if(!validName(name))continue;
            ++names[normalized(name)];auto m=mailbox(root,{}, {},name);
            Identity entity;
            try{entity=io::Directory(path).identity();}
            catch(const Error& e){
                if(e.code!=Code::Permission&&e.code!=Code::Reconfirm)throw;
                auto [token,inserted]=rejectedTokens.try_emplace(name);if(inserted)token->second=issue();
                m.token=token->second;m.needsReview=true;out.push_back(m);continue;
            }
            rejectedTokens.erase(name);
            // A token describes both the observed name and inode. Once a rename,
            // replacement, or disappearance is observed it must never revive.
            for(auto it=candidates.begin();it!=candidates.end();){
                const bool changed=it->second.name&&
                    ((it->second.name==std::optional<std::string>(name)&&it->second.identity!=entity)||
                     (it->second.identity==entity&&it->second.name!=std::optional<std::string>(name)));
                if(changed){auto old=it++;eraseCandidate(old);}else ++it;
            }
            const auto key=entity.device+":"+entity.inode;
            auto token=tokens.find(key);if(token==tokens.end())token=tokens.emplace(key,issue()).first;
            candidates.emplace(token->second,Candidate{name,entity,{}});m.token=token->second;m.writable=false;m.needsReview=review;
            alive.insert(m.token);observed.emplace(m.token,key);++identities[key];out.push_back(m);
        }
        for(auto it=candidates.begin();it!=candidates.end();){
            if(it->second.name&&!alive.contains(it->first)){auto old=it++;eraseCandidate(old);}else ++it;
        }
        for(auto& m:out){const auto found=observed.find(m.token);
            const bool shared=found!=observed.end()&&identities[found->second]>1;
            if(names[normalized(*m.legacyName)]>1||shared){m.needsReview=true;m.writable=false;}}
        return out;
    }
    void remember(const Session& s) const {
        issued.insert(s.profile);issued.insert(s.installation);
        for(const auto& box:s.boxes)issued.insert(box.accountId);
    }
    QString selected(const QString& token) const {
        auto it=candidates.find(token);
        return it!=candidates.end()&&!it->second.reservedAccount.isEmpty()?it->second.reservedAccount:token;
    }
    void verifyToken(const QString& token,const Mailbox& m) const {
        const auto it=candidates.find(token);
        if(it==candidates.end())require(token==m.accountId,Code::Reconfirm);
        else if(m.legacyName)require(it->second.name==m.legacyName&&it->second.identity==io::Directory(m.account).identity(),Code::Reconfirm);
    }
    // M1 is only a source of display rows. No lock, installation or repair
    // may be created on that source.
    std::vector<Mailbox> inspectList(RegistryView& view,const fs::path& wanted={}) const {
        checkRoot();
        std::vector<Mailbox> out;
        std::optional<Session> session;
        std::optional<io::ReadLock> data,settings;
        bool blocked=false;
        try{
            const auto format=migration2::detect(root);
            if(format==migration2::Format::Ready){
                data.emplace(io::Directory(d,false,true));
                session.emplace(root,config);out=session->boxes;
                view.profileId=session->profile;view.revision=session->manifest["revision"].toInt();
                settings.emplace(io::Directory(config,false,true));session->readDevice();remember(*session);
                require(session->shared.pending.isEmpty()&&session->shared.uncertain.isEmpty()&&
                        session->binding.pending.isEmpty()&&session->binding.uncertain.isEmpty(),Code::Uncertain);
            }else if(format==migration2::Format::Legacy&&present(d/"manifest.json")){
                auto raw=io::Directory(d,false,true).read("manifest.json");require(raw.has_value());
                auto manifest=strictObject(*raw);out=decode(root,manifest);
                view.profileId=manifest["profileId"].toString();view.revision=manifest["revision"].toInt();
            }else if(format==migration2::Format::Blocked||format==migration2::Format::Preparing)
                blocked=present(root/".ggmail-v2.json")||present(root/".mailfiles-v1")||present(root/".ggmail");
        }catch(const Error& e){persistentOnly(e);blocked=true;}
        auto observed=candidatesList(blocked);
        for(auto& m:out){
            m.token=m.accountId;
            if(!m.legacyName)continue;
            auto it=std::find_if(observed.begin(),observed.end(),[&](const auto& c){return c.legacyName==m.legacyName;});
            m.needsReview=it==observed.end()||it->needsReview;
        }
        for(auto m:observed){
            if(std::any_of(out.begin(),out.end(),[&](const auto& b){return m.legacyName==b.legacyName;}))continue;
            m.profileId=view.profileId;out.push_back(m);
        }
        std::map<fs::path,int> handles;
        for(const auto& m:out)++handles[m.account];
        view.needsReview=blocked;
        for(auto& m:out){
            m.needsReview|=blocked||handles[m.account]>1;
            if(session&&!m.needsReview&&(wanted.empty()||m.account==wanted)){
                try{session->evidence(m);m.writable=true;}
                catch(const Error& e){persistentOnly(e);m.needsReview=true;}
            }
            view.needsReview|=m.needsReview;
        }
        checkRoot();if(settings)settings->check();if(data)data->check();
        return out;
    }
};
fs::path StorageLocator::configurationRoot(){
    const auto x=qEnvironmentVariable("XDG_CONFIG_HOME");
    return (!x.isEmpty()&&fs::path(str(x)).is_absolute()?fs::path(str(x)):fs::path(str(QDir::homePath()))/".config")/"gg-mail-v2";
}
StorageLocator::StorageLocator(fs::path root,fs::path config,IdSource ids,Checkpoint checkpoint):impl_(std::make_shared<Impl>()){
    impl_->root=std::move(root);impl_->config=config.empty()?configurationRoot():std::move(config);
    require(impl_->config.is_absolute()&&impl_->config!=impl_->config.root_path());
    impl_->d=impl_->root/".ggmail/profiles/default";impl_->ids=std::move(ids);impl_->hook=std::move(checkpoint);
    impl_->rootHandle=std::make_unique<io::Directory>(impl_->root);impl_->initial=impl_->rootHandle->identity();
}
const fs::path& StorageLocator::root() const {return impl_->root;}
const fs::path& StorageLocator::config() const {return impl_->config;}
bool StorageLocator::format2() const {
    impl_->checkRoot();return migration2::detect(root())==migration2::Format::Ready;
}
QString StorageLocator::installationId() const {
    require(format2(),Code::Permission);return deviceId(config());
}
RegistryView StorageLocator::view() const {
    std::lock_guard guard(impl_->mutex);RegistryView v;
    try{impl_->inspectList(v);}
    catch(const Error& e){persistentOnly(e);v.needsReview=true;}
    return v;
}
std::vector<Mailbox> StorageLocator::list() const {
    std::lock_guard guard(impl_->mutex);RegistryView v;return impl_->inspectList(v);
}
Mailbox StorageLocator::newMailbox() const {
    std::lock_guard guard(impl_->mutex);require(format2(),Code::Permission);
    Shared lock(impl_->d,config());Session s(root(),config());s.readDevice();impl_->remember(s);
    auto m=mailbox(root(),s.profile,{},{});m.token=impl_->issue();
    impl_->candidates.emplace(m.token,Impl::Candidate{{},{},{}});lock.check();return m;
}
Mailbox StorageLocator::resolve(const fs::path& account) const {
    std::lock_guard guard(impl_->mutex);RegistryView v;
    require(account.parent_path()==root());auto boxes=impl_->inspectList(v,account);std::optional<Mailbox> result;
    for(auto m:boxes)if(m.account==account){require(!result,Code::Reconfirm);result=m;}
    require(result.has_value(),Code::Reconfirm);return *result;
}
QJsonObject StorageLocator::validateWrite(const Mailbox& m,bool sync) const {
    std::lock_guard guard(impl_->mutex);require(format2(),Code::Permission);
    Shared lock(impl_->d,config());Session s(root(),config(),sync);s.readDevice(sync);
    auto result=s.evidence(m,sync);impl_->checkRoot();lock.check();return result;
}
MailboxConfirmation StorageLocator::confirmMailbox(const QString& token,int revision) const {
    std::lock_guard guard(impl_->mutex);auto& x=*impl_;
    require(format2(),Code::Permission);Shared lock(x.d,x.config);
    Session s(root(),config());s.readDevice(false,true);
    require(s.manifest["revision"].toInt()==revision,Code::Conflict);
    x.candidatesList(false);auto id=x.selected(token);
    auto found=std::find_if(s.boxes.begin(),s.boxes.end(),[&](const auto& m){return m.accountId==id;});
    require(found!=s.boxes.end(),Code::Reconfirm);x.verifyToken(token,*found);
    MailboxConfirmation c;c.root_=x.root;c.config_=x.config;
    c.token_=token;c.profileId_=s.profile;c.accountId_=id;c.revision_=revision;
    c.installationId_=s.installation;c.legacyName_=found->legacyName;c.evidence_=s.approval(*found);
    x.checkRoot();lock.check();return c;
}
Mailbox StorageLocator::registerMailbox(const QString& token,int revision,bool) const {
    return registerConfirmed(token,revision,nullptr);
}
Mailbox StorageLocator::registerMailbox(const MailboxConfirmation& c) const {
    return registerConfirmed(c.token_,c.revision_,&c);
}
Mailbox StorageLocator::registerConfirmed(const QString& token,int revision,const MailboxConfirmation* confirmation) const {
    std::lock_guard guard(impl_->mutex);auto& x=*impl_;require(format2(),Code::Permission);
    bool existing=false;Mailbox m;Object selection;
    {
        Shared lock(x.d,x.config);
        Session before(root(),config());before.readDevice(false,confirmation);x.remember(before);
        require(before.manifest["revision"].toInt()==revision,Code::Conflict);
        auto observed=x.candidatesList(false);const auto id=x.selected(token);
        auto found=std::find_if(before.boxes.begin(),before.boxes.end(),[&](const auto& b){return b.accountId==id;});
        existing=found!=before.boxes.end();
        if(!confirmation){
            try{for(const auto& entry:before.boxes)before.evidence(entry);}
            catch(const Error& e){persistentOnly(e);throw Error(Code::Reconfirm);}
        }
        if(existing){
            m=*found;x.verifyToken(token,m);
        }else{
            require(!confirmation&&revision<INT_MAX&&before.boxes.size()<1024,Code::Conflict);
            auto it=x.candidates.find(token);require(it!=x.candidates.end(),Code::Conflict);
            auto& candidate=it->second;
            if(candidate.name){
                auto seen=std::find_if(observed.begin(),observed.end(),[&](const auto& c){return c.token==token;});
                require(seen!=observed.end()&&!seen->needsReview,Code::Reconfirm);
                seen->profileId=before.profile;before.evidence(*seen);
            }
            if(candidate.reservedAccount.isEmpty())candidate.reservedAccount=x.issue();
            m=mailbox(x.root,before.profile,candidate.reservedAccount,candidate.name);
        }
        selection=before.approval(m);
        if(confirmation)require(confirmation->root_==x.root&&confirmation->config_==x.config&&
            confirmation->profileId_==before.profile&&confirmation->installationId_==before.installation&&
            confirmation->accountId_==m.accountId&&confirmation->legacyName_==m.legacyName&&
            confirmation->evidence_==selection,Code::Reconfirm);
        lock.check();x.checkRoot();
    }
    x.point("before-lock");
    io::Directory d(x.d,false,true),configDir(x.config,false,true);
    io::WriteLock data(d),settings(configDir);
    auto checkedHook=[&](const char* stage){
        x.point(stage);data.check();settings.check();x.checkRoot();d.check();configDir.check();
    };
    checkedHook("after-lock");
    Session locked(root(),config(),true);locked.readDevice(true,confirmation);
    require(locked.manifest["revision"].toInt()==revision,Code::Conflict);
    require(locked.approval(m)==selection,Code::Reconfirm);
    x.verifyToken(token,m);
    locked.registerSelected(m,existing,checkedHook,newId());
    data.check();settings.check();x.checkRoot();
    auto result=resolve(m.account);
    require(result.accountId==m.accountId&&result.writable,Code::Uncertain);
    return result;
}
}
namespace gg::registry {
namespace {
Object compare(Session& s,Object branches,bool sync) {
    if(branches.isEmpty()||s.manifest.isEmpty())return branches;
    require(s.shared.pending.isEmpty()&&s.shared.uncertain.isEmpty(),Code::Uncertain);
    s.readDevice(sync);
    require(s.binding.pending.isEmpty()&&s.binding.uncertain.isEmpty(),Code::Uncertain);
    branches["evidence"]=s.baseEvidence;return branches;
}
}
Object StorageLocator::compareCatalog() const {
    std::lock_guard guard(impl_->mutex);require(format2(),Code::Permission);
    Shared lock(impl_->d,config());Object branches;
    Session s(root(),config(),false,&branches);
    auto result=compare(s,branches,false);lock.check();impl_->checkRoot();return result;
}
void StorageLocator::mergeCatalog(const Object& approved) const {
    std::lock_guard guard(impl_->mutex);require(format2(),Code::Permission);
    require(!approved["merged"].toObject().isEmpty(),Code::Conflict);
    io::WriteLock data(io::Directory(impl_->d,false,true)),settings(io::Directory(config(),false,true));
    Object branches;Session before(root(),config(),true,&branches);
    require(compare(before,branches,true)==approved,Code::Conflict);
    auto check=[&]{
        data.check();settings.check();impl_->checkRoot();
        Object current;Session now(root(),config(),false,&current);
        now.readDevice();
        now.baseEvidence.remove("ledger");
        require(now.baseEvidence==before.baseEvidence&&now.binding.uncertain.isEmpty()&&
            now.binding.pending.isEmpty(),Code::Reconfirm);
    };
    generation::Change merge;merge.kind="resolve";merge.objects={{"manifest",before.manifest}};
    merge.validate=check;merge.checkpoint=impl_->hook;merge.evidence=before.baseEvidence;
    auto completed=generation::commit(before.ledger,before.shared,merge);
    check();require(generation::inspect(before.ledger,true).ref()==completed.ref(),Code::Uncertain);
}
}
namespace gg::registry {
Object StorageLocator::compareDevice(const QString& name) const {
    std::lock_guard guard(impl_->mutex);require(format2(),Code::Permission);
    Shared lock(impl_->d,config());Session s(root(),config());
    auto result=s.compareDevice(name);lock.check();impl_->checkRoot();return result;
}
void StorageLocator::resolveDevice(const Object& approved,const QString& chosen) const {
    std::lock_guard guard(impl_->mutex);require(format2(),Code::Permission);
    io::WriteLock data(io::Directory(impl_->d,false,true)),settings(io::Directory(config(),false,true));
    Session before(root(),config(),true);
    before.resolveDevice(approved,chosen,[&](const char* stage){
        impl_->point(stage);data.check();settings.check();impl_->checkRoot();
    });
    data.check();settings.check();impl_->checkRoot();
}
}
