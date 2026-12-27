#include "application/storage_locator.hpp"
#include "registry_io.hpp"
#include "store.hpp"
#include <QCryptographicHash>
#include <QDir>
#include <QJsonArray>
#include <QSet>
#include <algorithm>
#include <climits>
#include <mutex>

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
bool present(const fs::path& p){return fs::symlink_status(p).type()!=fs::file_type::not_found;}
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
    struct Candidate {std::optional<std::string> name;Identity identity;};
    mutable std::map<QString,Candidate> candidates;
    mutable std::map<QString,QString> tokens;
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
        m.base=d/"accounts"/str(name?legacyKey(*name):a);m.drafts=m.base/"drafts";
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
    QString installation() const {
        const auto bytes=read(config/"installation.json");require(bytes.has_value(),Code::Reconfirm);
        const auto o=strictObject(*bytes);keys(o,{"format","installationId"});require(integer(o["format"],1)==1);
        const auto i=id(o["installationId"]);issued.insert(i);return i;
    }
    void accounts(const Snapshot& s,const QString& i) const {
        const auto bytes=read(config/"profiles"/str(s.view.profileId)/"accounts.json");require(bytes.has_value(),Code::Reconfirm);
        const auto o=strictObject(*bytes);keys(o,{"format","revision","profileId","installationId","lastOp","defaultAccountId","accounts"});
        require(integer(o["format"],1)==1&&integer(o["revision"],0)==0&&id(o["profileId"])==s.view.profileId&&id(o["installationId"])==i);
        require(o["lastOp"].isNull()&&o["defaultAccountId"].isNull()&&o["accounts"].isArray()&&o["accounts"].toArray().isEmpty());
    }
    // Incomplete binding is recoverable only after a fresh explicit confirmation.
    bool binding(const Snapshot& s,const QString& i,bool incomplete=false,
                 std::map<QString,Identity>* confirmed=nullptr) const {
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
            require(io::Directory(it->account).identity()==expected,Code::Reconfirm);
            if(confirmed)confirmed->emplace(a,expected);
        }
        const auto count=std::count_if(s.boxes.begin(),s.boxes.end(),[](const Mailbox& m){return bool(m.legacyName);});
        require(incomplete||seen.size()==count,Code::Reconfirm);return seen.size()==count;
    }
    bool managedReady(const Snapshot& s) const {
        for(const auto& m:s.boxes)if(m.managed()){
            if(!present(m.drafts))return false;
            io::Directory check(m.drafts,false,true);
        }return true;
    }
    void bound(const Snapshot& s) const {
        const auto i=installation();accounts(s,i);binding(s,i);require(managedReady(s),Code::Reconfirm);
    }
    std::vector<Mailbox> candidatesList(bool review) const {
        checkRoot();std::vector<Mailbox> out;std::map<QString,int> names,identities;
        for(const auto& path:mail::children(root,true)){
            const auto name=path.filename().native();if(!legacyName(name))continue;
            const auto entity=io::Directory(path).identity();const auto key=entity.device+":"+entity.inode;
            auto token=tokens.find(key);if(token==tokens.end())token=tokens.emplace(key,issue()).first;
            candidates.emplace(token->second,Candidate{name,entity});auto m=make({}, {},name);m.token=token->second;m.writable=mail::managed(root)&&!review;m.needsReview=review;
            ++names[normalized(name)];++identities[key];out.push_back(m);
        }
        for(auto& m:out){auto entity=candidates.at(m.token).identity;
            if(names[normalized(*m.legacyName)]>1||identities[entity.device+":"+entity.inode]>1){m.needsReview=true;m.writable=false;}}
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
    try{auto s=impl_->snapshot();view=s.view;if(s.raw)impl_->bound(s);}
    catch(const Error&){view.needsReview=true;}return view;
}
std::vector<Mailbox> StorageLocator::list() const {
    std::lock_guard guard(impl_->mutex);
    bool review=false;Snapshot s;
    try{s=impl_->snapshot();if(s.raw)impl_->bound(s);}catch(const Error&){review=true;}
    auto candidates=impl_->candidatesList(review);std::vector<Mailbox> out;
    for(auto m:s.boxes){m.writable=!review&&mail::managed(impl_->root);m.needsReview=review;m.token=m.accountId;
        if(m.legacyName){auto it=std::find_if(candidates.begin(),candidates.end(),[&](const Mailbox& c){return c.legacyName==m.legacyName;});
            if(it==candidates.end()){m.needsReview=true;m.writable=false;}else{m.needsReview|=it->needsReview;m.writable&=it->writable;}}
        out.push_back(m);
    }
    for(auto m:candidates){if(std::none_of(out.begin(),out.end(),[&](const Mailbox& a){return a.legacyName==m.legacyName;}))out.push_back(m);}
    std::map<fs::path,int> handles;for(const auto& m:out)++handles[m.account];
    for(auto& m:out)if(handles[m.account]>1){m.needsReview=true;m.writable=false;}
    return out;
}
Mailbox StorageLocator::newMailbox() const {
    std::lock_guard guard(impl_->mutex);
    impl_->snapshot();auto m=impl_->make({}, {},{});m.token=impl_->issue();impl_->candidates.emplace(m.token,Impl::Candidate{{},{}});return m;
}
Mailbox StorageLocator::resolve(const fs::path& account) const {
    std::lock_guard guard(impl_->mutex);
    require(account.parent_path()==impl_->root);auto boxes=list();std::optional<Mailbox> result;
    for(auto m:boxes)if(m.account==account){require(!result,Code::Reconfirm);result=m;}
    require(result.has_value(),Code::Reconfirm);return *result;
}
Mailbox StorageLocator::registerMailbox(const QString& token,int revision,bool reconfirm) const {
    std::lock_guard guard(impl_->mutex);
    auto& x=*impl_;x.checkRoot();require(mail::managed(x.root),Code::Permission);
    auto before=x.snapshot();require(before.view.revision==revision&&revision<INT_MAX,Code::Conflict);
    auto all=list();auto registered=std::find_if(before.boxes.begin(),before.boxes.end(),[&](const Mailbox& m){return m.accountId==token;});
    const bool existing=registered!=before.boxes.end();
    Impl::Candidate candidate;
    if(!existing){auto it=x.candidates.find(token);require(it!=x.candidates.end(),Code::Conflict);candidate=it->second;
        if(candidate.name){auto found=std::find_if(all.begin(),all.end(),[&](const Mailbox& m){return m.token==token;});
            require(found!=all.end()&&!found->registered&&!found->needsReview,Code::Reconfirm);
            require(io::Directory(x.root/ *candidate.name).identity()==candidate.identity,Code::Reconfirm);}
        require(before.boxes.size()<1024);
    }
    x.point("before-lock");
    auto d=x.rootHandle->child(".ggmail",true).child("profiles",true).child("default",true);
    io::WriteLock lock(d);x.checkRoot();require(d.read("manifest.json")==before.raw,Code::Conflict);
    io::Directory config(x.config,true,true);io::WriteLock configLock(config);
    auto install=config.read("installation.json");QString installation;
    if(install)installation=x.installation();
    else {
        require(config.created()&&!before.raw&&!present(x.config/"profiles"),Code::Reconfirm);
        installation=x.issue();config.write("installation.json",{{"format",1},{"installationId",installation}},{} ,x.hook);
    }
    std::map<QString,Identity> confirmed;
    std::optional<QByteArray> bindingBefore;
    if(before.raw){
        bindingBefore=read(x.config/"profiles"/str(before.view.profileId)/"binding.json");
        bool complete=false;
        try{x.accounts(before,installation);const bool bound=x.binding(before,installation,true,&confirmed);
            const bool ready=x.managedReady(before);complete=bound&&ready;}catch(const Error& e){
            // Missing initial files can be retried; malformed or mismatched files cannot.
            if(e.code!=Code::Reconfirm)throw;
            if(read(x.config/"profiles"/str(before.view.profileId)/"binding.json"))throw;
        }
        require(read(x.config/"profiles"/str(before.view.profileId)/"binding.json")==bindingBefore,Code::Conflict);
        if(existing&&complete)return resolve(registered->account);
        require(complete||(reconfirm&&existing),Code::Reconfirm);
        if(!complete)for(const auto& m:before.boxes){
            if((m.legacyName&&!confirmed.contains(m.accountId))||(m.managed()&&!present(m.drafts)))
                require(m.accountId==token,Code::Reconfirm);
        }
    }
    Snapshot next=before;Mailbox selected;
    if(existing)selected=*registered;
    else {
        if(next.view.profileId.isEmpty())next.view.profileId=x.issue();
        QString a;do{a=x.issue();}while(a==next.view.profileId||std::any_of(next.boxes.begin(),next.boxes.end(),[&](const Mailbox& m){return m.accountId==a;}));
        selected=x.make(next.view.profileId,a,candidate.name);next.boxes.push_back(selected);next.view.revision=revision+1;
        Arr boxes;for(const auto& m:next.boxes)boxes.append(Obj{{"accountId",m.accountId},{"kind",m.managed()?"managed":"legacy"},{"legacyName",m.legacyName?QJsonValue(text(*m.legacyName)):QJsonValue(QJsonValue::Null)}});
        next.doc={{"format",1},{"revision",next.view.revision},{"profileId",next.view.profileId},{"mailboxes",boxes}};
    }
    if(!before.raw)require(!present(x.config/"profiles"/str(next.view.profileId)),Code::Conflict);
    if(!existing&&selected.managed())require(!present(selected.base)&&!present(selected.account),Code::Conflict);
    for(const auto& m:next.boxes)if(m.legacyName&&!confirmed.contains(m.accountId))
        confirmed.emplace(m.accountId,(!existing&&m.accountId==selected.accountId)?candidate.identity:io::Directory(m.account).identity());
    auto checkEntities=[&]{
        x.checkRoot();for(const auto& m:next.boxes)if(m.legacyName)
            require(io::Directory(m.account).identity()==confirmed.at(m.accountId),Code::Reconfirm);
    };
    auto checkedHook=[&](const char* stage){x.point(stage);checkEntities();};
    checkEntities();
    if(!existing){d.write("manifest.json",next.doc,before.raw,checkedHook);x.point("after-manifest");}
    auto y=config.child("profiles",true).child(str(next.view.profileId),true);
    if(!y.read("accounts.json"))y.write("accounts.json",{{"format",1},{"revision",0},{"profileId",next.view.profileId},{"installationId",installation},{"lastOp",QJsonValue::Null},{"defaultAccountId",QJsonValue::Null},{"accounts",Arr{}}},{},checkedHook);
    x.accounts(next,installation);x.point("after-accounts");
    Arr legacy;for(const auto& m:next.boxes)if(m.legacyName){auto e=identityJson(confirmed.at(m.accountId));e["accountId"]=m.accountId;legacy.append(e);}
    x.checkRoot();x.point("before-binding");
    y.write("binding.json",{{"format",1},{"installationId",installation},{"profileId",next.view.profileId},{"root",identityJson(x.initial)},{"legacy",legacy}},bindingBefore,checkedHook);
    x.point("after-binding");
    // A managed mailbox becomes usable only after its durable empty draft area
    // exists. An older, otherwise identical binding cannot mask an interrupted append.
    if(selected.managed())d.child("accounts",true).child(str(selected.accountId),true).child("drafts",true);
    return resolve(selected.account);
}
}
