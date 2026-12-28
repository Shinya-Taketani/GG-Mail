#include "application/storage_locator.hpp"
#include "registry_io.hpp"
#include "store.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>
#include <climits>
#include <mutex>
#include <string_view>

namespace gg::registry {
namespace {
using Obj=QJsonObject;
using Arr=QJsonArray;
std::string str(const QString& s){return s.toUtf8().toStdString();}
QString text(const std::string& s){return QString::fromUtf8(s.data(),qsizetype(s.size()));}
void keys(const Obj& o,std::initializer_list<const char*> names){
    QSet<QString> allowed;for(auto n:names)allowed.insert(QString::fromLatin1(n));
    require(o.size()==allowed.size());for(auto it=o.begin();it!=o.end();++it)require(allowed.contains(it.key()));
}
int integer(const QJsonValue& v,int minimum){require(v.isDouble()&&v.toDouble()>=minimum&&v.toDouble()<=INT_MAX&&v.toDouble()==v.toInt(-1));return v.toInt();}
QString id(const QJsonValue& v){require(v.isString()&&uuid4(v.toString()));return v.toString();}
QString normalized(const std::string& s){return text(s).normalized(QString::NormalizationForm_KC).toCaseFolded();}
bool legacyName(const std::string& s){
    try {mail::draft_detail::checkUtf8(s,true);}catch(...){return false;}
    if(!mail::native_detail::safePart(s)||s.back()=='.'||s.back()==' ')return false;
    const auto canonical=normalized(s);if(canonical==".ggmail"||canonical==".mailfiles-v1")return false;
    const auto name=canonical.section('.',0,0).toUpper();
    if(name=="CON"||name=="PRN"||name=="AUX"||name=="NUL")return false;
    if(name.size()==4&&(name.startsWith("COM")||name.startsWith("LPT"))&&name[3]>='1'&&name[3]<='9')return false;
    return true;
}
QString legacyKey(const std::string& s){return QString::fromLatin1(QCryptographicHash::hash(QByteArray(s.data(),qsizetype(s.size())),QCryptographicHash::Sha256).toHex());}
bool present(const fs::path& p){
    std::error_code ec;const auto status=fs::symlink_status(p,ec);
    if(ec==std::errc::no_such_file_or_directory)return false;
    require(!ec,Code::Permission);return status.type()!=fs::file_type::not_found;
}
std::optional<QByteArray> read(const fs::path& p){if(!present(p.parent_path()))return {};return io::Directory(p.parent_path(),false,true).read(p.filename().native());}
Obj identityJson(const Identity& i){return {{"device",i.device},{"inode",i.inode}};}
Identity identityFrom(const Obj& o,bool account=false){
    if(account)keys(o,{"accountId","device","inode"});else keys(o,{"device","inode"});
    for(auto n:{"device","inode"}){
        require(o[n].isString());const auto s=o[n].toString();bool ok=false;s.toULongLong(&ok);
        require(ok&&!s.isEmpty()&&(s=="0"||s[0]!='0'));for(auto c:s)require(c>='0'&&c<='9');
    }return {o["device"].toString(),o["inode"].toString()};
}
struct Snapshot { RegistryView view; Obj doc; std::optional<QByteArray> raw;std::vector<Mailbox> boxes; };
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
    Mailbox make(const QString& p,const QString& a,const std::optional<std::string>& name) const {
        Mailbox m;m.profileId=p;m.accountId=a;m.legacyName=name;m.registered=!a.isEmpty();
        m.owner=name?text(*name):a;m.account=root/(name?*name:str(a));
        m.base=d/"accounts"/str(name?legacyKey(*name):a);
        if(!a.isEmpty())m.drafts=d/"accounts"/str(a)/"drafts";
        return m;
    }
    Snapshot snapshot() const {
        checkRoot();Snapshot s;s.raw=read(d/"manifest.json");if(!s.raw)return s;
        s.doc=strictObject(*s.raw);keys(s.doc,{"format","revision","profileId","mailboxes"});
        require(integer(s.doc["format"],1)==1);s.view.revision=integer(s.doc["revision"],1);s.view.profileId=id(s.doc["profileId"]);
        require(s.doc["mailboxes"].isArray());const auto boxes=s.doc["mailboxes"].toArray();require(boxes.size()<=1024);
        QSet<QString> ids,names;
        for(auto v:boxes){require(v.isObject());auto o=v.toObject();keys(o,{"accountId","kind","legacyName"});
            const auto a=id(o["accountId"]);require(!ids.contains(a)&&a!=s.view.profileId);ids.insert(a);
            require(o["kind"].isString());std::optional<std::string> name;
            if(o["kind"]=="legacy"){
                require(o["legacyName"].isString());name=str(o["legacyName"].toString());require(legacyName(*name));
                const auto key=normalized(*name);require(!names.contains(key));names.insert(key);
            }else require(o["kind"]=="managed"&&o["legacyName"].isNull());
            s.boxes.push_back(make(s.view.profileId,a,name));
        }
        issued.insert(s.view.profileId);for(const auto& m:s.boxes)issued.insert(m.accountId);
        return s;
    }
    QString installation(const std::optional<QByteArray>& bytes) const {
        require(bytes.has_value(),Code::Reconfirm);
        const auto o=strictObject(*bytes);keys(o,{"format","installationId"});require(integer(o["format"],1)==1);
        const auto i=id(o["installationId"]);issued.insert(i);return i;
    }
    QString installation() const {return installation(read(config/"installation.json"));}
    void accounts(const Snapshot& s,const QString& i) const {
        const auto bytes=read(config/"profiles"/str(s.view.profileId)/"accounts.json");require(bytes.has_value(),Code::Reconfirm);
        const auto o=strictObject(*bytes);keys(o,{"format","revision","profileId","installationId","lastOp","defaultAccountId","accounts"});
        require(integer(o["format"],1)==1&&integer(o["revision"],0)==0&&id(o["profileId"])==s.view.profileId&&id(o["installationId"])==i);
        require(o["lastOp"].isNull()&&o["defaultAccountId"].isNull()&&o["accounts"].isArray()&&o["accounts"].toArray().isEmpty());
    }
    // Incomplete binding is recoverable only after a fresh explicit confirmation.
    bool binding(const Snapshot& s,const QString& i,bool incomplete=false,
                 std::map<QString,Identity>* confirmed=nullptr,QSet<QString>* rejected=nullptr) const {
        const auto bytes=read(config/"profiles"/str(s.view.profileId)/"binding.json");
        if(!bytes){require(incomplete,Code::Reconfirm);return false;}
        const auto o=strictObject(*bytes);keys(o,{"format","installationId","profileId","root","legacy"});
        require(integer(o["format"],1)==1&&id(o["installationId"])==i&&id(o["profileId"])==s.view.profileId);
        require(o["root"].isObject()&&identityFrom(o["root"].toObject())==initial,Code::Reconfirm);
        require(o["legacy"].isArray()&&o["legacy"].toArray().size()<=1024);QSet<QString> seen;
        for(auto v:o["legacy"].toArray()){
            require(v.isObject());auto e=v.toObject();const auto a=id(e["accountId"]);require(!seen.contains(a));seen.insert(a);
            auto it=std::find_if(s.boxes.begin(),s.boxes.end(),[&](const Mailbox& m){return m.accountId==a&&m.legacyName;});require(it!=s.boxes.end());
            const auto expected=identityFrom(e,true);
            if(confirmed)confirmed->emplace(a,expected);
            if(rejected){
                try{require(io::Directory(it->account).identity()==expected,Code::Reconfirm);}
                catch(const Error& e){if(e.code!=Code::Permission&&e.code!=Code::Reconfirm)throw;rejected->insert(a);}
            }else require(io::Directory(it->account).identity()==expected,Code::Reconfirm);
        }
        const auto count=std::count_if(s.boxes.begin(),s.boxes.end(),[](const Mailbox& m){return bool(m.legacyName);});
        if(rejected)for(const auto& m:s.boxes)if(m.legacyName&&!seen.contains(m.accountId))rejected->insert(m.accountId);
        require(rejected||incomplete||seen.size()==count,Code::Reconfirm);return seen.size()==count;
    }
    std::string completionName(const QString& a) const {return "managed-"+str(a)+".json";}
    bool managedComplete(const Snapshot& s,const Mailbox& m,const QString& installationId) const {
        const auto bytes=read(config/"profiles"/str(s.view.profileId)/completionName(m.accountId));
        if(!bytes)return false;
        const auto o=strictObject(*bytes);
        keys(o,{"format","installationId","profileId","accountId","root","base","drafts"});
        require(integer(o["format"],1)==1&&id(o["installationId"])==installationId&&
            id(o["profileId"])==s.view.profileId&&id(o["accountId"])==m.accountId);
        for(const auto name:{"root","base","drafts"})require(o[name].isObject());
        require(identityFrom(o["root"].toObject())==initial,Code::Reconfirm);
        require(io::Directory(m.base,false,true).identity()==identityFrom(o["base"].toObject()),Code::Reconfirm);
        require(io::Directory(m.drafts,false,true).identity()==identityFrom(o["drafts"].toObject()),Code::Reconfirm);
        return true;
    }
    bool managedReady(const Snapshot& s,const QString& installationId,QSet<QString>* rejected=nullptr) const {
        bool ready=true;
        for(const auto& m:s.boxes)if(m.managed()){
            try{
                require(managedComplete(s,m,installationId),Code::Reconfirm);
            }catch(const Error& e){
                if(!rejected){if(e.code==Code::Reconfirm)return false;throw;}
                // Shared installation/accounts/binding validation happens before
                // this loop. Only evidence belonging to this exact A is isolated.
                if(e.code!=Code::Invalid&&e.code!=Code::Permission&&e.code!=Code::Reconfirm)throw;
                rejected->insert(m.accountId);ready=false;
            }
        }return ready;
    }
    void bound(const Snapshot& s,QSet<QString>& rejected,std::map<QString,Identity>* expected=nullptr) const {
        const auto i=installation();accounts(s,i);binding(s,i,false,expected,&rejected);managedReady(s,i,&rejected);
    }
    void eraseCandidate(std::map<QString,Candidate>::iterator it) const {
        const auto key=it->second.identity.device+":"+it->second.identity.inode;
        if(const auto t=tokens.find(key);t!=tokens.end()&&t->second==it->first)tokens.erase(t);
        candidates.erase(it);
    }
    std::vector<Mailbox> candidatesList(bool review) const {
        checkRoot();std::vector<Mailbox> out;std::map<QString,int> names,identities;
        std::map<QString,QString> observed;QSet<QString> alive;
        for(const auto& path:mail::children(root,true)){
            const auto name=path.filename().native();if(!legacyName(name))continue;
            ++names[normalized(name)];auto m=make({}, {},name);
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
            candidates.emplace(token->second,Candidate{name,entity,{}});m.token=token->second;m.writable=mail::managed(root)&&!review;m.needsReview=review;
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
};
fs::path StorageLocator::configurationRoot(){
    const auto x=qEnvironmentVariable("XDG_CONFIG_HOME");
    return (!x.isEmpty()&&fs::path(str(x)).is_absolute()?fs::path(str(x)):fs::path(str(QDir::homePath()))/".config")/"gg-mail";
}
StorageLocator::StorageLocator(fs::path root,fs::path config,IdSource ids,Checkpoint checkpoint):impl_(std::make_shared<Impl>()){
    impl_->root=std::move(root);impl_->config=config.empty()?configurationRoot():std::move(config);
    require(impl_->config.is_absolute()&&impl_->config!=impl_->config.root_path());
    impl_->d=impl_->root/".ggmail/profiles/default";impl_->ids=std::move(ids);impl_->hook=std::move(checkpoint);
    impl_->rootHandle=std::make_unique<io::Directory>(impl_->root);impl_->initial=impl_->rootHandle->identity();
}
const fs::path& StorageLocator::root() const {return impl_->root;}
RegistryView StorageLocator::view() const {
    std::lock_guard guard(impl_->mutex);
    RegistryView view;
    try{auto s=impl_->snapshot();view=s.view;QSet<QString> rejected;if(s.raw)impl_->bound(s,rejected);view.needsReview=!rejected.isEmpty();}
    catch(const Error& e){if(e.code==Code::Resource)throw;view.needsReview=true;}return view;
}
std::vector<Mailbox> StorageLocator::list() const {
    std::lock_guard guard(impl_->mutex);
    bool review=false;Snapshot s;QSet<QString> rejected;std::map<QString,Identity> expected;
    try{s=impl_->snapshot();if(s.raw)impl_->bound(s,rejected,&expected);}
    catch(const Error& e){if(e.code==Code::Resource)throw;review=true;}
    auto candidates=impl_->candidatesList(review);std::vector<Mailbox> out;
    for(auto& candidate:candidates){
        const auto source=impl_->candidates.find(candidate.token);if(source==impl_->candidates.end())continue;
        for(const auto& [accountId,identity]:expected)if(source->second.identity==identity){
            const auto owner=std::find_if(s.boxes.begin(),s.boxes.end(),[&](const Mailbox& m){return m.accountId==accountId;});
            if(owner==s.boxes.end()||owner->legacyName!=candidate.legacyName||rejected.contains(accountId)){
                candidate.needsReview=true;candidate.writable=false;
            }
        }
    }
    for(auto m:s.boxes){m.needsReview=review||rejected.contains(m.accountId);m.writable=!m.needsReview&&mail::managed(impl_->root);m.token=m.accountId;
        if(m.legacyName){auto it=std::find_if(candidates.begin(),candidates.end(),[&](const Mailbox& c){return c.legacyName==m.legacyName;});
            if(it==candidates.end()){m.needsReview=true;m.writable=false;}else{m.needsReview|=it->needsReview;m.writable&=it->writable;}}
        out.push_back(m);
    }
    const bool incompleteLegacy=std::any_of(s.boxes.begin(),s.boxes.end(),[&](const Mailbox& m){return m.legacyName&&!expected.contains(m.accountId);});
    for(auto m:candidates){if(std::none_of(out.begin(),out.end(),[&](const Mailbox& a){return a.legacyName==m.legacyName;})){
        if(incompleteLegacy){m.needsReview=true;m.writable=false;}out.push_back(m);
    }}
    std::map<fs::path,int> handles;for(const auto& m:out)++handles[m.account];
    for(auto& m:out)if(handles[m.account]>1){m.needsReview=true;m.writable=false;}
    return out;
}
Mailbox StorageLocator::newMailbox() const {
    std::lock_guard guard(impl_->mutex);
    impl_->snapshot();auto m=impl_->make({}, {},{});m.token=impl_->issue();impl_->candidates.emplace(m.token,Impl::Candidate{{},{},{}});return m;
}
Mailbox StorageLocator::resolve(const fs::path& account) const {
    std::lock_guard guard(impl_->mutex);
    require(account.parent_path()==impl_->root);auto boxes=list();std::optional<Mailbox> result;
    for(auto m:boxes)if(m.account==account){require(!result,Code::Reconfirm);result=m;}
    require(result.has_value(),Code::Reconfirm);return *result;
}
MailboxConfirmation StorageLocator::confirmMailbox(const QString& token,int revision) const {
    std::lock_guard guard(impl_->mutex);auto& x=*impl_;x.checkRoot();
    const auto snapshot=x.snapshot();require(snapshot.raw&&snapshot.view.revision==revision,Code::Conflict);
    // Refresh observation first, so an invalidated candidate cannot be reused.
    list();const auto pending=x.candidates.find(token);
    const auto a=pending!=x.candidates.end()&&!pending->second.reservedAccount.isEmpty()?pending->second.reservedAccount:token;
    const auto found=std::find_if(snapshot.boxes.begin(),snapshot.boxes.end(),[&](const Mailbox& m){return m.accountId==a;});
    require(found!=snapshot.boxes.end(),Code::Reconfirm);
    io::Directory config(x.config,false,true);
    MailboxConfirmation c;c.root_=x.root;c.config_=x.config;c.rootIdentity_=x.initial;c.configIdentity_=config.identity();
    c.token_=token;c.profileId_=snapshot.view.profileId;c.accountId_=a;c.revision_=revision;
    c.manifest_=*snapshot.raw;c.installationId_=x.installation(config.read("installation.json"));c.legacyName_=found->legacyName;
    if(found->legacyName)c.accountIdentity_=io::Directory(found->account).identity();
    if(present(found->base))c.baseIdentity_=io::Directory(found->base,false,true).identity();
    if(present(found->drafts))c.draftsIdentity_=io::Directory(found->drafts,false,true).identity();
    if(pending!=x.candidates.end()&&found->legacyName)
        require(pending->second.name==found->legacyName&&pending->second.identity==c.accountIdentity_,Code::Reconfirm);
    x.checkRoot();config.check();require(x.snapshot().raw==snapshot.raw,Code::Conflict);return c;
}
Mailbox StorageLocator::registerMailbox(const QString& token,int revision,bool) const {
    return registerConfirmed(token,revision,nullptr);
}
Mailbox StorageLocator::registerMailbox(const MailboxConfirmation& confirmation) const {
    return registerConfirmed(confirmation.token_,confirmation.revision_,&confirmation);
}
Mailbox StorageLocator::registerConfirmed(const QString& token,int revision,const MailboxConfirmation* confirmation) const {
    std::lock_guard guard(impl_->mutex);
    auto& x=*impl_;x.checkRoot();require(mail::managed(x.root),Code::Permission);
    auto before=x.snapshot();require(before.view.revision==revision&&revision<INT_MAX,Code::Conflict);
    auto all=list();auto pending=x.candidates.find(token);
    const auto selectedId=pending!=x.candidates.end()&&!pending->second.reservedAccount.isEmpty()?pending->second.reservedAccount:token;
    auto registered=std::find_if(before.boxes.begin(),before.boxes.end(),[&](const Mailbox& m){return m.accountId==selectedId;});
    const bool existing=registered!=before.boxes.end();
    std::unique_ptr<io::Directory> confirmedConfiguration;
    if(confirmation){
        confirmedConfiguration=std::make_unique<io::Directory>(x.config,false,true);
        require(confirmedConfiguration->identity()==confirmation->configIdentity_,Code::Reconfirm);
        require(existing&&confirmation->root_==x.root&&confirmation->config_==x.config&&
            confirmation->rootIdentity_==x.initial&&confirmation->profileId_==before.view.profileId&&
            confirmation->accountId_==selectedId&&confirmation->manifest_==before.raw&&
            confirmation->legacyName_==registered->legacyName&&confirmation->installationId_==x.installation(confirmedConfiguration->read("installation.json")),Code::Reconfirm);
    }
    std::optional<Identity> selectedIdentity,selectedBase;
    std::optional<io::Directory> completedArea,completedDrafts;
    std::unique_ptr<io::Directory> selectedDirectory,selectedArea;
    if(existing){
        if(registered->legacyName){
            selectedDirectory=std::make_unique<io::Directory>(registered->account);
            selectedIdentity=selectedDirectory->identity();
            if(pending!=x.candidates.end())require(pending->second.name==registered->legacyName&&pending->second.identity==*selectedIdentity,Code::Reconfirm);
        }
        if(present(registered->base)){
            selectedArea=std::make_unique<io::Directory>(registered->base,false,true);selectedBase=selectedArea->identity();
        }
        if(confirmation){
            require(selectedIdentity==confirmation->accountIdentity_&&selectedBase==confirmation->baseIdentity_,Code::Reconfirm);
            std::optional<Identity> drafts;
            if(present(registered->drafts))drafts=io::Directory(registered->drafts,false,true).identity();
            require(drafts==confirmation->draftsIdentity_,Code::Reconfirm);
        }
    }
    Impl::Candidate candidate;
    if(!existing){auto it=x.candidates.find(token);require(it!=x.candidates.end(),Code::Conflict);candidate=it->second;
        if(candidate.name){auto found=std::find_if(all.begin(),all.end(),[&](const Mailbox& m){return m.token==token;});
            require(found!=all.end()&&!found->registered&&!found->needsReview,Code::Reconfirm);
            selectedDirectory=std::make_unique<io::Directory>(x.root/ *candidate.name);
            require(selectedDirectory->identity()==candidate.identity,Code::Reconfirm);}
        require(before.boxes.size()<1024);
    }
    x.point("before-lock");
    auto d=x.rootHandle->child(".ggmail",true).child("profiles",true).child("default",true);
    io::WriteLock lock(d);x.checkRoot();require(d.read("manifest.json")==before.raw,Code::Conflict);x.point("after-lock");
    auto checkSelection=[&]{
        x.checkRoot();if(confirmedConfiguration){
            confirmedConfiguration->check();
            require(x.installation(confirmedConfiguration->read("installation.json"))==confirmation->installationId_,Code::Reconfirm);
        }
        if(selectedDirectory)selectedDirectory->check();
        if(selectedArea)selectedArea->check();
        if(selectedIdentity)require(io::Directory(registered->account).identity()==*selectedIdentity,Code::Reconfirm);
        if(existing){
            require(present(registered->base)==bool(selectedBase),Code::Reconfirm);
            if(selectedBase)require(io::Directory(registered->base,false,true).identity()==*selectedBase,Code::Reconfirm);
        }
        if(completedArea)completedArea->check();
        if(completedDrafts)completedDrafts->check();
        if(confirmation&&!completedDrafts){
            std::optional<Identity> drafts;
            if(present(registered->drafts))drafts=io::Directory(registered->drafts,false,true).identity();
            require(drafts==confirmation->draftsIdentity_,Code::Reconfirm);
        }
    };
    checkSelection();
    std::optional<Identity> initializedConfig;
    std::optional<QByteArray> initializedInstallation;
    // Keep the original inode pinned through the configuration lock and all
    // downstream commits, even after its staging name has been published.
    std::optional<io::Directory> initializedHandle,initializedParent;
    if(!present(x.config)){
        require(!before.raw,Code::Reconfirm);
        io::Directory parent(x.config.parent_path(),true);
        const auto temporary="."+x.config.filename().native()+".init-"+str(newId());
        auto staged=parent.exclusiveChild(temporary);const auto installation=x.issue();
        const Obj document{{"format",1},{"installationId",installation}};
        const auto expectedInstallation=QJsonDocument(document).toJson(QJsonDocument::Compact)+'\n';
        auto checkStaged=[&]{checkSelection();staged.check();require(staged.read("installation.json")==expectedInstallation,Code::Reconfirm);};
        x.point("writing-installation");
        staged.write("installation.json",document,{},[&](const char* stage){
            x.point(stage);checkSelection();staged.check();
            if(std::string_view(stage)=="after-rename"||std::string_view(stage)=="before-dir-sync")checkStaged();
        });
        checkStaged();
        parent.publishChild(staged,x.config.filename().native(),[&](const char* stage){
            x.point(stage);checkSelection();
            if(std::string_view(stage)=="before-publish")checkStaged();
            else {
                auto published=parent.child(x.config.filename().native());
                require(published.identity()==staged.identity()&&published.read("installation.json")==expectedInstallation,Code::Reconfirm);
            }
        });
        initializedConfig=staged.identity();initializedInstallation=expectedInstallation;
        initializedHandle.emplace(std::move(staged));initializedParent.emplace(std::move(parent));
    }
    auto config=[&]() -> io::Directory {
        try{
            io::Directory opened(x.config,false,true);
            if(confirmedConfiguration)require(opened.identity()==confirmedConfiguration->identity(),Code::Reconfirm);
            if(initializedConfig)require(opened.identity()==initializedHandle->identity()&&opened.read("installation.json")==initializedInstallation,Code::Reconfirm);
            return opened;
        }catch(const Error&){if(initializedConfig)throw Error(Code::Uncertain);throw;}
    }();
    auto configLock=[&]{
        try{return std::make_unique<io::WriteLock>(config);}
        catch(const Error&){if(initializedConfig)throw Error(Code::Uncertain);throw;}
    }();
    auto checkConfiguration=[&]{
        try{
            if(initializedParent)initializedParent->check();
            config.check();
            if(confirmedConfiguration){confirmedConfiguration->check();require(config.identity()==confirmedConfiguration->identity(),Code::Reconfirm);}
            if(initializedConfig)require(config.identity()==initializedHandle->identity()&&config.read("installation.json")==initializedInstallation,Code::Reconfirm);
        }catch(const Error&){if(initializedConfig)throw Error(Code::Uncertain);throw;}
    };
    checkConfiguration();
    auto install=config.read("installation.json");const auto installation=x.installation(install);
    if(confirmation)require(installation==confirmation->installationId_,Code::Reconfirm);
    auto checkInstallation=[&]{
        checkConfiguration();require(config.read("installation.json")==install,initializedConfig?Code::Uncertain:Code::Reconfirm);
        if(confirmation)require(x.installation(config.read("installation.json"))==confirmation->installationId_,Code::Reconfirm);
    };
    std::map<QString,Identity> confirmed;
    std::optional<QByteArray> bindingBefore;
    bool keepBinding=false;
    if(before.raw){
        bindingBefore=read(x.config/"profiles"/str(before.view.profileId)/"binding.json");
        bool complete=false,bindingComplete=false;QSet<QString> incompleteManaged;
        try{x.accounts(before,installation);bindingComplete=x.binding(before,installation,true,&confirmed);
            const bool ready=x.managedReady(before,installation,&incompleteManaged);complete=bindingComplete&&ready;}catch(const Error& e){
            // Missing initial files can be retried; malformed or mismatched files cannot.
            if(e.code!=Code::Reconfirm)throw;
            if(read(x.config/"profiles"/str(before.view.profileId)/"binding.json"))throw;
        }
        require(read(x.config/"profiles"/str(before.view.profileId)/"binding.json")==bindingBefore,Code::Conflict);
        // A damaged proof is never equivalent to a missing old-version proof.
        // This exact target must retain its original error for explicit recovery.
        if(existing&&registered->managed())x.managedComplete(before,*registered,installation);
        if(existing&&(complete||(confirmation&&bindingComplete&&!incompleteManaged.contains(selectedId)))){
            checkSelection();checkInstallation();return resolve(registered->account);
        }
        require(complete||(confirmation&&existing),Code::Reconfirm);
        const bool individualRecovery=existing&&confirmation&&registered->managed()&&bindingComplete;
        if(!complete&&!individualRecovery)for(const auto& m:before.boxes){
            if((m.legacyName&&!confirmed.contains(m.accountId))||incompleteManaged.contains(m.accountId))
                require(m.accountId==selectedId,Code::Reconfirm);
        }
        keepBinding=existing&&bindingComplete;
    }
    Snapshot next=before;Mailbox selected;
    if(existing)selected=*registered;
    else {
        if(next.view.profileId.isEmpty())next.view.profileId=x.issue();
        require(pending!=x.candidates.end());
        auto& a=pending->second.reservedAccount;
        if(a.isEmpty())do{a=x.issue();}while(a==next.view.profileId||std::any_of(next.boxes.begin(),next.boxes.end(),[&](const Mailbox& m){return m.accountId==a;}));
        selected=x.make(next.view.profileId,a,candidate.name);next.boxes.push_back(selected);next.view.revision=revision+1;
        Arr boxes;for(const auto& m:next.boxes)boxes.append(Obj{{"accountId",m.accountId},{"kind",m.managed()?"managed":"legacy"},{"legacyName",m.legacyName?QJsonValue(text(*m.legacyName)):QJsonValue(QJsonValue::Null)}});
        next.doc={{"format",1},{"revision",next.view.revision},{"profileId",next.view.profileId},{"mailboxes",boxes}};
    }
    if(!before.raw)require(!present(x.config/"profiles"/str(next.view.profileId)),Code::Conflict);
    if(!existing&&selected.managed())require(!present(selected.base)&&!present(selected.account),Code::Conflict);
    for(const auto& m:next.boxes)if(m.legacyName&&!confirmed.contains(m.accountId))
        confirmed.emplace(m.accountId,m.accountId==selected.accountId?(existing?*selectedIdentity:candidate.identity):io::Directory(m.account).identity());
    auto checkEntities=[&]{
        checkSelection();checkInstallation();
        if(keepBinding)require(read(x.config/"profiles"/str(before.view.profileId)/"binding.json")==bindingBefore,Code::Conflict);
        if(selected.managed()){
            require(!present(selected.account),Code::Reconfirm);
            if(!existing&&!completedArea)require(!present(selected.base),Code::Reconfirm);
        }
        for(const auto& m:next.boxes)if(m.legacyName)
            require(io::Directory(m.account).identity()==confirmed.at(m.accountId),Code::Reconfirm);
    };
    auto checkedHook=[&](const char* stage){x.point(stage);checkEntities();};
    checkEntities();
    if(!existing){x.point("writing-manifest");d.write("manifest.json",next.doc,before.raw,checkedHook);x.point("after-manifest");}
    auto y=config.child("profiles",true).child(str(next.view.profileId),true);
    if(!y.read("accounts.json")){x.point("writing-accounts");y.write("accounts.json",{{"format",1},{"revision",0},{"profileId",next.view.profileId},{"installationId",installation},{"lastOp",QJsonValue::Null},{"defaultAccountId",QJsonValue::Null},{"accounts",Arr{}}},{},checkedHook);}
    x.accounts(next,installation);x.point("after-accounts");
    Arr legacy;for(const auto& m:next.boxes)if(m.legacyName){auto e=identityJson(confirmed.at(m.accountId));e["accountId"]=m.accountId;legacy.append(e);}
    if(!keepBinding){
        x.checkRoot();x.point("before-binding");
        x.point("writing-binding");y.write("binding.json",{{"format",1},{"installationId",installation},{"profileId",next.view.profileId},{"root",identityJson(x.initial)},{"legacy",legacy}},bindingBefore,checkedHook);
        x.point("after-binding");
    }
    // A separate strict record proves which exact durable managed directory was
    // completed. Presence or an older binding is never completion evidence.
    if(selected.managed()){
        checkEntities();auto areas=d.child("accounts",true);
        if(existing&&selectedBase)completedArea.emplace(areas.child(str(selected.accountId)));
        else completedArea.emplace(areas.exclusiveChild(str(selected.accountId)));
        if(existing)selectedBase=completedArea->identity();
        if(confirmation&&confirmation->draftsIdentity_){
            completedDrafts.emplace(completedArea->child("drafts"));
            require(completedDrafts->identity()==*confirmation->draftsIdentity_,Code::Reconfirm);
        }else completedDrafts.emplace(completedArea->exclusiveChild("drafts"));
        checkEntities();x.point("before-managed-area-sync");checkEntities();
        require(!::fsync(completedDrafts->fd())&&!::fsync(completedArea->fd())&&!::fsync(areas.fd()),Code::Uncertain);
        x.point("after-managed-area-sync");checkEntities();
        const auto name=x.completionName(selected.accountId);require(!y.read(name),Code::Reconfirm);
        const Obj proof{{"format",1},{"installationId",installation},{"profileId",next.view.profileId},
            {"accountId",selected.accountId},{"root",identityJson(x.initial)},
            {"base",identityJson(completedArea->identity())},{"drafts",identityJson(completedDrafts->identity())}};
        x.point("writing-managed-completion");
        y.write(name,proof,{},checkedHook);x.point("after-managed-completion");checkEntities();
    }
    return resolve(selected.account);
}
}
