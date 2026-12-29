#include "catalog.hpp"
#include "generation_migration.hpp"
#include "store.hpp"
#include <QCryptographicHash>
#include <QSet>
#include <algorithm>
#include <climits>

namespace gg::registry {
namespace catalog {
namespace gen=generation;
using Array=QJsonArray;
using Dir=io::Directory;
namespace {
std::string str(const QString& value){return value.toUtf8().toStdString();}
QString text(const std::string& value){return QString::fromUtf8(value.data(),qsizetype(value.size()));}
QString normalized(const std::string& value){return text(value).normalized(QString::NormalizationForm_KC).toCaseFolded();}
void keys(const Object& o,std::initializer_list<const char*> names) {
    require(o.size()==qsizetype(names.size()));
    for(const auto name:names)require(o.contains(name));
}
QString uuid(const QJsonValue& v){require(v.isString()&&uuid4(v.toString()));return v.toString();}
Object object(const fs::path& path,bool sync=false) {
    if(sync)gen::syncFile(path);
    auto data=Dir(path.parent_path(),false,true).read(path.filename().native());require(data.has_value(),Code::Reconfirm);
    return gen::parse(*data);
}
Object file(const fs::path& path,const QString& id,bool sync=false) {
    if(sync){gen::syncFile(path);gen::syncDirectory(path.parent_path());}
    return gen::fileRef(path,id,4*1024*1024);
}
void ensureFixed(const fs::path& path,const Object& desired,const QString& id,const Checkpoint& hook={}) {
    if(!present(path))gen::appendNew(path,desired,id,hook);
    require(object(path,true)==desired,Code::Conflict);
    gen::syncDirectory(path.parent_path());
}
Object directoryId(const Dir& d) {
    auto i=d.identity();return {{"device",i.device},{"inode",i.inode}};
}
void checkIdentity(const Object& value,bool account=false){
    if(account)keys(value,{"device","inode","accountId"});else keys(value,{"device","inode"});
    for(auto name:{"device","inode"}){
        const auto number=value[name].toString();bool ok=false;const auto parsed=number.toULongLong(&ok);
        require(ok&&QString::number(parsed)==number);
    }
}
Object cross(Object ref,const QString& stream) {
    require(!ref.isEmpty()&&(!ref.contains("stream")||ref["stream"]==stream));
    ref["stream"]=stream;return ref;
}
Object original(const Snapshot& s,const QString& name) {
    for(auto it=s.commits.begin();it!=s.commits.end();++it)
        if(it.value()["kind"]=="init")return cross(s.refs.value(it.key()),name);
    throw Error(Code::Reconfirm);
}
Object originRef(const Stream& b,const Object& ref,bool sync=false) {
    const auto id=uuid(ref["id"]);const auto path=b.path/"commits"/(str(id)+".json");
    require(cross(file(path,id,sync),b.name)==ref,Code::Reconfirm);
    const auto data=object(path);
    require(data["kind"]=="init"&&data["profileId"]==b.profileId&&data["stream"]==b.name&&data["id"]==id);
    return ref;
}
Object ancestor(const Snapshot& s,const Object& ref,const QString& name) {
    const auto id=uuid(ref["id"]);
    require(s.refs.contains(id)&&cross(s.refs.value(id),name)==ref,Code::Reconfirm);
    return s.commits.value(id);
}
void point(const Checkpoint& hook,const char* stage){if(hook)hook(stage);}
Object emptyAccounts(const QString& p,const QString& i) {
    return {{"format",1},{"revision",0},{"profileId",p},{"installationId",i},
        {"lastOp",QJsonValue::Null},{"defaultAccountId",QJsonValue::Null},{"accounts",Array{}}};
}
Object legacyRecord(const Mailbox& box,const QString& i,const Object& origin) {
    return {{"format",2},{"profileId",box.profileId},{"installationId",i},{"key",key(*box.legacyName)},
        {"name",text(*box.legacyName)},{"root",identity(box.account.parent_path())},{"target",identity(box.account)},
        {"base",identity(box.base)},{"initialBox",origin}};
}
Object proof(const Mailbox& box,const QString& i) {
    return {{"format",1},{"installationId",i},{"profileId",box.profileId},{"accountId",box.accountId},
        {"root",identity(box.account.parent_path())},{"base",identity(box.base)},{"drafts",identity(box.drafts)}};
}
Object created(const Mailbox& box,const QString& group,const Object& reservation,const Object& initial) {
    return {{"format",2},{"profileId",box.profileId},{"accountId",box.accountId},{"groupId",group},
        {"reservation",reservation},{"initialBox",initial}};
}
Object bindingBody(const QString& i,const QString& p,const fs::path& root,const Array& rows) {
    return {{"format",1},{"profileId",p},{"installationId",i},{"root",identity(root)},{"legacy",rows}};
}
Object row(const Mailbox& m) {
    return {{"accountId",m.accountId},{"kind",m.managed()?"managed":"legacy"},
        {"legacyName",m.managed()?QJsonValue(QJsonValue::Null):QJsonValue(text(*m.legacyName))}};
}
void checkRow(const Session& context,const Mailbox& box,const Object& ref) {
    auto head=ancestor(context.shared,ref,"catalog");
    auto old=gen::readObject(context.ledger,head["values"].toObject()["manifest"].toObject());
    require(old["mailboxes"].toArray().contains(row(box)),Code::Reconfirm);
}
void syncArea(const Mailbox& box) {
    for(const auto& path:{box.drafts,box.base,box.base.parent_path(),box.base.parent_path().parent_path()})
        gen::syncDirectory(path);
}
void stable(const Snapshot& s) {
    require(s.uncertain.isEmpty(),Code::Uncertain);
    require(s.heads.size()==1&&s.pending.isEmpty(),Code::Conflict);
}
Object generationTag(const Snapshot& s) {
    Object result;
    for(auto it=s.refs.cbegin();it!=s.refs.cend();++it)result[it.key()]=it.value();
    return {{"refs",result},{"heads",Array::fromStringList(s.heads)},{"pending",Array::fromStringList(s.pending)},
        {"uncertain",Array::fromStringList(s.uncertain)}};
}
}
bool present(const fs::path& path){
    std::error_code ec;const auto st=fs::symlink_status(path,ec);
    if(ec==std::errc::no_such_file_or_directory)return false;
    require(!ec,Code::Permission);return st.type()!=fs::file_type::not_found;
}
Object identity(const fs::path& path){return directoryId(Dir(path));}
QString key(const std::string& name){
    return QString::fromLatin1(QCryptographicHash::hash(QByteArray::fromStdString(name),QCryptographicHash::Sha256).toHex());
}
bool validName(const std::string& s) {
    try{mail::draft_detail::checkUtf8(s,true);}catch(...){return false;}
    if(!mail::native_detail::safePart(s)||s.back()=='.'||s.back()==' ')return false;
    const auto canonical=normalized(s);
    if(canonical==".ggmail"||canonical==".mailfiles-v1"||canonical==".ggmail-v2.json")return false;
    auto base=canonical.section('.',0,0).toUpper();
    if(base=="CON"||base=="PRN"||base=="AUX"||base=="NUL")return false;
    return !(base.size()==4&&(base.startsWith("COM")||base.startsWith("LPT"))&&base[3]>='1'&&base[3]<='9');
}
Mailbox mailbox(const fs::path& root,const QString& p,const QString& a,const std::optional<std::string>& name) {
    Mailbox m;m.profileId=p;m.accountId=a;m.legacyName=name;m.registered=!a.isEmpty();
    m.owner=name?text(*name):a;m.account=root/(name?*name:str(a));
    m.base=root/".ggmail/profiles/default/accounts"/str(name?key(*name):a);
    if(m.registered)m.drafts=m.base.parent_path()/str(a)/"drafts";
    return m;
}
std::vector<Mailbox> decode(const fs::path& root,const Object& manifest) {
    keys(manifest,{"format","revision","profileId","mailboxes"});
    auto p=uuid(manifest["profileId"]);require(manifest["format"]==1&&manifest["revision"].toInt()>0);
    require(manifest["mailboxes"].isArray()&&manifest["mailboxes"].toArray().size()<=1024);
    QSet<QString> ids,names,keysSeen;std::vector<Mailbox> result;
    for(auto v:manifest["mailboxes"].toArray()){
        auto item=v.toObject();keys(item,{"accountId","kind","legacyName"});
        auto a=uuid(item["accountId"]);require(a!=p&&!ids.contains(a));ids.insert(a);
        std::optional<std::string> name;
        if(item["kind"]=="legacy"){
            name=str(item["legacyName"].toString());require(validName(*name));
            const auto folded=normalized(*name),k=key(*name);
            require(!names.contains(folded)&&!keysSeen.contains(k));names.insert(folded);keysSeen.insert(k);
        }else require(item["kind"]=="managed"&&item["legacyName"].isNull());
        result.push_back(mailbox(root,p,a,name));
    }
    for(const auto& a:ids)require(!names.contains(a));
    return result;
}
}
using namespace catalog;
QString deviceId(const fs::path& config) {
    auto install=object(config/"installation.json");keys(install,{"format","installationId"});
    auto i=uuid(install["installationId"]);require(install["format"]==1);
    auto ready=object(config/"ready.json");
    require(ready==Object{{"format",2},{"installationId",i},{"installation",file(config/"installation.json",i)}},Code::Reconfirm);
    return i;
}
void prepareDevice(const fs::path& config,const Checkpoint& hook) {
    require(config.is_absolute()&&config.has_filename());
    Dir parent(config.parent_path(),true);
    if(present(config)){
        Dir current(config,false,true);const auto id=deviceId(config);
        gen::syncFile(config/"installation.json");gen::syncFile(config/"ready.json");
        gen::syncDirectory(config);gen::syncDirectory(config.parent_path());
        current.check();require(deviceId(config)==id,Code::Reconfirm);return;
    }
    auto x=parent.exclusiveChild(config.filename().native());io::WriteLock lock(x);
    const auto i=newId();point(hook,"writing-installation");
    const auto ref=gen::appendNew(config/"installation.json",{{"format",1},{"installationId",i}},i,hook);
    x.check();gen::appendNew(config/"ready.json",{{"format",2},{"installationId",i},{"installation",ref}},i,hook);
    gen::syncDirectory(config);gen::syncDirectory(config.parent_path());x.check();
    require(deviceId(config)==i,Code::Uncertain);
}
namespace catalog {
namespace {
Stream named(const fs::path& d,const fs::path& y,const QString& p,const QString& i,const QString& name) {
    const auto path=name=="catalog"?d/"catalog":name.startsWith("box/")?
        d/"accounts"/str(name.mid(4))/"meta":y/str(name);
    return {path,y/"checks",p,i,name};
}
Object legacyRow(const Mailbox& m) {
    auto result=identity(m.account);result["accountId"]=m.accountId;return result;
}
bool sameBox(const Mailbox& m,const Mailbox& b) {
    return m.accountId==b.accountId&&m.profileId==b.profileId&&m.legacyName==b.legacyName&&m.owner==b.owner&&
           m.account==b.account&&m.base==b.base&&m.drafts==b.drafts&&m.registered==b.registered;
}
void validateTable(const Session& s,const Object& t,const Object& l) {
    auto rows=t["legacy"].toArray();
    require(rows.size()<=1024&&t==bindingBody(s.installation,s.profile,s.root,rows),Code::Reconfirm);
    auto manifest=gen::readObject(s.ledger,ancestor(s.shared,l,"catalog")["values"].toObject()["manifest"].toObject());
    QSet<QString> seen,physical;
    for(auto v:rows){
        const auto r=v.toObject();checkIdentity(r,true);const auto a=uuid(r["accountId"]);
        const auto id=r["device"].toString()+":"+r["inode"].toString();
        require(!seen.contains(a)&&!physical.contains(id));seen.insert(a);physical.insert(id);
        const auto it=std::find_if(s.boxes.begin(),s.boxes.end(),[&](const Mailbox& m){return m.legacyName&&m.accountId==a;});
        require(it!=s.boxes.end()&&manifest["mailboxes"].toArray().contains(row(*it)));
    }
}
void resync(const fs::path& d,const fs::path& y) {
    for(const auto& path:{d,d.parent_path(),d.parent_path().parent_path(),d.parent_path().parent_path().parent_path(),
            y,y.parent_path(),y.parent_path().parent_path()})
        gen::syncDirectory(path);
}
Object onlyTip(const Snapshot& snap) {
    require(snap.heads.size()==1,Code::Conflict);
    return snap.commits.value(snap.heads.front());
}
Object peek(const Stream& st,const Snapshot& snap,const QString& key) {
    return gen::readObject(st,onlyTip(snap)["values"].toObject()[key].toObject());
}
Object latest(const Snapshot& snap) {
    auto h=onlyTip(snap);return cross(snap.refs.value(h["id"].toString()),h["stream"].toString());
}
void checkCommit(const Snapshot& snap,const QString& group,const Array& deps) {
    const auto h=onlyTip(snap);require(h["groupId"]==group&&h["requires"]==deps,Code::Reconfirm);
}
void reconcile(const Stream& st,const Snapshot& before) {
    if(before.pending.isEmpty()&&before.uncertain.isEmpty())return;
    require(before.heads.size()==1,Code::Conflict);
    const auto id=before.heads.front();
    for(auto ids:{before.pending,before.uncertain})for(const auto& g:ids)require(g==id,Code::Conflict);
    require(gen::verify(st,id,true)==gen::Result::Current,Code::Uncertain);
}
Snapshot initialize(const Stream& st,const QString& group,const Array& deps,const Object& values,
                    const Object& evidence,const Checkpoint& hook,const std::function<void()>& validate={}) {
    auto s=gen::inspect(st,true);
    if(s.empty()){
        gen::Change op;op.groupId=group;op.objects=values;op.dependencies=deps;op.checkpoint=hook;
        op.evidence=evidence;op.validate=validate;
        s=gen::commit(st,s,op);
    }
    require(s.commits.size()==1,Code::Conflict);
    checkCommit(s,group,deps);
    for(auto it=values.begin();it!=values.end();++it)require(peek(st,s,it.key())==it.value(),Code::Conflict);
    if(validate)validate();
    reconcile(st,s);
    s=gen::inspect(st,true);stable(s);checkCommit(s,group,deps);return s;
}
}
Stream Session::stream(const QString& name) const {return named(d,y,profile,installation,name);}
Session::Session(const fs::path& m,const fs::path& x,bool sync,Object* branches):root(m),config(x),d(root/".ggmail/profiles/default") {
    auto inventory=migration2::inventory(root);
    const auto ready=inventory.ready;
    profile=uuid(ready["profileId"]);group=uuid(ready["groupId"]);origins=std::move(inventory.origins);
    require(!present(root/".mailfiles-v1")&&object(root/".ggmail-v2.json",sync)==
        Object{{"format",2},{"profileId",profile},{"groupId",group}},Code::Reconfirm);
    y=config/"profiles"/str(profile);
    ledger=stream("catalog");
    shared=gen::inspect(ledger,sync);
    require(!shared.heads.isEmpty()&&original(shared,"catalog")==ready["ledger"],Code::Conflict);
    require(branches||shared.heads.size()==1,Code::Conflict);
    QMap<QString,Object> manifests;
    for(auto it=shared.commits.cbegin();it!=shared.commits.cend();++it){
        auto data=gen::readObject(ledger,it.value()["values"].toObject()["manifest"].toObject());
        require(data["profileId"]==profile);
        decode(root,data);manifests.insert(it.key(),data);
    }
    for(auto it=shared.commits.cbegin();it!=shared.commits.cend();++it){
        const auto child=manifests.value(it.key());
        int previous=0;
        for(auto parent:it.value()["parents"].toArray()){
            const auto old=manifests.value(uuid(parent.toObject()["id"]));
            previous=std::max(previous,old["revision"].toInt());
            for(auto r:old["mailboxes"].toArray())require(child["mailboxes"].toArray().contains(r));
        }
        if(previous)require(previous<INT_MAX&&child["revision"].toInt()==previous+1);
        else require(it.value()["groupId"]==group);
    }
    baseEvidence={{"root",identity(root)},{"profile",identity(d)},{"catalog",identity(ledger.path)},
        {"marker",file(root/".ggmail-v2.json",group,sync)},{"ready",file(d/"ready.json",group,sync)}};
    if(shared.heads.size()==1){
        manifest=manifests.value(shared.heads.front());boxes=decode(root,manifest);
        baseEvidence["ledger"]=latest(shared);
        return;
    }
    Array heads,parents,all;
    int revision=0;
    for(const auto& id:shared.heads){
        auto candidate=manifests.value(id);auto rows=candidate["mailboxes"].toArray();
        heads.append(Object{{"id",id},{"revision",candidate["revision"]},{"count",rows.size()},{"mailboxes",rows}});
        parents.append(shared.refs.value(id));revision=std::max(revision,candidate["revision"].toInt());
        for(const auto& r:rows)if(!all.contains(r))all.append(r);
    }
    try{
        require(revision<INT_MAX);
        manifest={{"format",1},{"profileId",profile},{"revision",revision+1},{"mailboxes",all}};
        boxes=decode(root,manifest);
    }catch(const Error& e){
        if(e.code!=Code::Invalid)throw;
        manifest={}; // An ID/legacy-name collision cannot be merged in place.
    }
    *branches={{"heads",heads},{"parents",parents},{"merged",manifest}};
}
void Session::readDevice(bool sync,bool allowNew,bool compare) {
    installation=deviceId(config);
    ledger.installationId=installation;terminal=stream("binding");
    baseEvidence["config"]=identity(config);
    baseEvidence["installation"]=file(config/"installation.json",installation,sync);
    baseEvidence["installationReady"]=file(config/"ready.json",installation,sync);
    if(allowNew&&!present(y))return;
    baseEvidence["deviceProfile"]=identity(y);
    auto path=y/"accounts.json";require(object(path,sync)==emptyAccounts(profile,installation),Code::Reconfirm);
    baseEvidence["accounts"]=file(path,profile,sync);
    binding=gen::inspect(terminal,sync);
    require(!binding.heads.isEmpty()&&(compare||binding.heads.size()==1),Code::Conflict);
    if(binding.heads.size()==1){
        table=peek(terminal,binding,"binding");
        baseEvidence["binding"]=latest(binding);
    }
    for(const auto& commit:binding.commits){
        const auto refs=commit["requires"].toArray();require(refs.size()==1);
        validateTable(*this,gen::readObject(terminal,commit["values"].toObject()["binding"].toObject()),refs[0].toObject());
    }
    baseEvidence["terminal"]=identity(terminal.path);
    if(sync)resync(d,y);
}
namespace {
Object target(const Mailbox& m) {
    Object result;
    if(m.managed())require(!present(m.account),Code::Reconfirm);
    else result["target"]=identity(m.account);
    if(present(m.base))result["base"]=directoryId(Dir(m.base,false,true));
    if(m.managed()&&present(m.drafts))result["drafts"]=directoryId(Dir(m.drafts,false,true));
    if(present(m.base/"meta"))result["box"]=directoryId(Dir(m.base/"meta",false,true));
    return result;
}
Object creation(const Session& s,const Mailbox& box,bool sync) {
    const auto data=object(box.base/"created.json",sync);
    const auto reservation=data["reservation"].toObject(),initial=data["initialBox"].toObject();
    checkRow(s,box,reservation);
    const auto group=uuid(data["groupId"]);
    require(ancestor(s.shared,reservation,"catalog")["groupId"]==group&&data==created(box,group,reservation,initial));
    originRef(s.stream("box/"+box.accountId),initial,sync);
    if(auto it=s.origins.find(box.accountId);it!=s.origins.end())require(it->second==initial);
    return data;
}
Object legacy(const Session& s,const Mailbox& box,bool sync,bool bound) {
    const auto k=key(*box.legacyName);const auto it=s.origins.find(k);
    require(it!=s.origins.end(),Code::Reconfirm);
    auto ref=originRef(s.stream("box/"+k),it->second,sync);
    const auto path=s.y/"legacy"/(str(k)+".json");
    require(object(path,sync)==legacyRecord(box,s.installation,ref),Code::Reconfirm);
    if(bound&&box.registered)require(s.table["legacy"].toArray().contains(legacyRow(box)),Code::Reconfirm);
    if(sync){gen::syncDirectory(box.account);gen::syncDirectory(box.base);}
    return file(path,s.profile,sync);
}
void checkProof(const Session& s,const Mailbox& m,const Object& fixed,const Stream& st,const Snapshot& records) {
    require(records.heads.size()==1,Code::Conflict);
    for(const auto& h:records.commits){
        auto refs=h["requires"].toArray();require(refs.size()==3);
        checkRow(s,m,refs[0].toObject());
        ancestor(s.binding,refs[1].toObject(),"binding");
        require(refs[2]==fixed["initialBox"],Code::Reconfirm);
    }
    require(peek(st,records,"proof")==proof(m,s.installation),Code::Reconfirm);
}
}
Object Session::evidence(const Mailbox& box,bool sync) const {
    stable(shared);stable(binding);
    require(box.profileId==profile,Code::Reconfirm);
    if(box.registered)require(std::any_of(boxes.begin(),boxes.end(),[&](const auto& m){return sameBox(m,box);}),Code::Reconfirm);
    else {
        require(box.legacyName&&sameBox(box,mailbox(root,profile,{},box.legacyName)));
        for(const auto& m:boxes)require(m.legacyName!=box.legacyName&&m.account!=box.account,Code::Reconfirm);
    }
    auto data=baseEvidence;data["locations"]=target(box);
    if(box.legacyName)data["legacy"]=legacy(*this,box,sync,true);
    else {
        const auto fixed=creation(*this,box,sync);
        auto st=stream("managed/"+box.accountId);const auto records=gen::inspect(st,sync);
        stable(records);checkProof(*this,box,fixed,st,records);
        data["created"]=file(box.base/"created.json",box.accountId,sync);
        data["proof"]=records.ref(true);data["proofRoot"]=identity(st.path);
        if(sync){syncArea(box);gen::syncDirectory(st.path.parent_path());}
    }
    return data;
}
Object Session::approval(const Mailbox& m) const {
    auto data=baseEvidence;
    data["ledgerStatus"]=generationTag(shared);data["bindingStatus"]=generationTag(binding);
    data["locations"]=target(m);data["accountId"]=m.accountId;
    if(m.legacyName){
        data["legacyName"]=text(*m.legacyName);
        auto k=key(*m.legacyName);require(origins.contains(k),Code::Reconfirm);
        data["initialBox"]=originRef(stream("box/"+k),origins.at(k));
        if(present(y/"legacy"/(str(k)+".json")))data["legacy"]=legacy(*this,m,false,false);
    }else{
        auto st=stream("managed/"+m.accountId);auto u=gen::inspect(st);
        data["proofStatus"]=generationTag(u);
        if(present(st.path))data["proofRoot"]=identity(st.path);
        if(present(m.base/"created.json")){
            auto fixed=creation(*this,m,false);
            data["created"]=file(m.base/"created.json",m.accountId);
            if(!u.empty())checkProof(*this,m,fixed,st,u);
        }else require(u.empty()&&!origins.contains(m.accountId),Code::Reconfirm);
    }
    return data;
}
}
Object initializeCatalog(const fs::path& root,const fs::path& config,const Object& manifest,const QString& group,
                        const std::map<QString,Object>& origins,const std::function<void()>& buildManaged,
                        const Checkpoint& hook) {
    const auto p=uuid(manifest["profileId"]),i=deviceId(config);
    const auto boxes=decode(root,manifest);
    const auto d=root/".ggmail/profiles/default",y=config/"profiles"/str(p);
    auto series=[&](const QString& n){return named(d,y,p,i,n);};
    const auto fixedRoot=identity(root),fixedConfig=identity(config),marker=file(root/".ggmail-v2.json",group);
    auto guard=[&]{
        require(identity(root)==fixedRoot&&identity(config)==fixedConfig&&deviceId(config)==i,Code::Reconfirm);
        require(!present(root/".mailfiles-v1")&&file(root/".ggmail-v2.json",group)==marker,Code::Reconfirm);
    };
    guard();Dir profile(y,true,true);Dir records=profile.child("legacy",true);
    QSet<QString> matched;
    for(const auto& path:mail::children(root,true)){
        auto name=path.filename().native();if(!validName(name))continue;
        auto k=key(name);require(origins.contains(k)&&!matched.contains(k),Code::Reconfirm);matched.insert(k);
        auto origin=originRef(series("box/"+k),origins.at(k),true);
        ensureFixed(records.path()/(str(k)+".json"),legacyRecord(mailbox(root,p,{},name),i,origin),group,hook);
    }
    for(const auto& [k,ref]:origins)if(!uuid4(k))require(matched.contains(k));
    const Object selection{{"root",fixedRoot},{"config",fixedConfig},{"marker",marker}};
    auto l=initialize(series("catalog"),group,{},{{"manifest",manifest}},selection,hook,guard).ref(true);
    require(present(y/"accounts.json")||!present(y/"binding"),Code::Reconfirm);
    ensureFixed(y/"accounts.json",emptyAccounts(p,i),p,hook);
    Array rows;
    for(const auto& m:boxes)if(m.legacyName){
        require(matched.contains(key(*m.legacyName)),Code::Reconfirm);
        rows.append(legacyRow(m));
    }
    auto t=initialize(series("binding"),group,{l},{{"binding",bindingBody(i,p,root,rows)}},selection,hook,guard).ref(true);
    if(buildManaged)buildManaged();
    for(const auto& m:boxes)if(m.managed()){
        require(origins.contains(m.accountId),Code::Reconfirm);
        const auto b=originRef(series("box/"+m.accountId),origins.at(m.accountId),true);
        syncArea(m);
        ensureFixed(m.base/"created.json",created(m,group,l,b),m.accountId,hook);
        auto check=[&]{
            guard();
            require(object(y/"accounts.json")==emptyAccounts(p,i)&&
                    gen::inspect(series("catalog")).ref(true)==l&&gen::inspect(series("binding")).ref(true)==t,Code::Reconfirm);
            require(object(m.base/"created.json")==created(m,group,l,b),Code::Reconfirm);
            originRef(series("box/"+m.accountId),b);
        };
        const auto answer=proof(m,i);auto facts=selection;facts["locations"]=target(m);
        initialize(series("managed/"+m.accountId),group,{l,t,b},{{"proof",answer}},facts,hook,[&]{
            check();require(proof(m,i)==answer,Code::Reconfirm);
        });
    }
    guard();resync(d,y);return l;
}
namespace catalog {
namespace {
Object reservation(const Session& s,const Mailbox& m) {
    Object selected;
    for(auto it=s.shared.commits.cbegin();it!=s.shared.commits.cend();++it){
        auto contains=[&](const Object& h){
            return gen::readObject(s.ledger,h["values"].toObject()["manifest"].toObject())
                       ["mailboxes"].toArray().contains(row(m));
        };
        if(!contains(it.value()))continue;
        bool inherited=false;
        for(auto p:it.value()["parents"].toArray())
            if(contains(ancestor(s.shared,cross(p.toObject(),"catalog"),"catalog")))inherited=true;
        if(!inherited){require(selected.isEmpty(),Code::Conflict);selected=cross(s.shared.refs.value(it.key()),"catalog");}
    }
    require(!selected.isEmpty(),Code::Reconfirm);return selected;
}
Object localRecord(const Stream& st,const Object& ref,const QString& group) {
    const auto id=uuid(ref["id"]);
    auto data=object(st.checks/(str(id)+".json"));
    require(data["installationId"]==st.installationId&&data["groupId"]==group&&data["id"]==id&&
        data["profileId"]==st.profileId&&data["stream"]==st.name&&cross(data["commit"].toObject(),st.name)==ref,
        Code::Reconfirm);
    return data["evidence"].toObject();
}
bool hasLocalOperation(const Stream& st) {
    if(!present(st.checks))return false;
    Dir checkDir(st.checks,false,true);
    for(const auto& path:mail::children(st.checks,false)){
        const auto data=object(path);
        if(data["stream"]==st.name)return true;
    }
    checkDir.check();return false;
}
void guardBox(const Mailbox& m,const Object& locations){
    require(target(m)==locations,Code::Reconfirm);
}
void verifyInitial(const Stream& st,const Object& initial) {
    auto records=gen::inspect(st,true);stable(records);
    require(original(records,st.name)==initial,Code::Reconfirm);
}
}
void Session::registerSelected(const Mailbox& m,bool existing,const Checkpoint& hook,const QString& newGroup) {
    auto selection=approval(m);
    auto locations=target(m);const auto k=m.legacyName?key(*m.legacyName):m.accountId;
    auto b=stream("box/"+k);auto u=stream("managed/"+m.accountId);
    auto fixed=baseEvidence;
    std::vector<std::pair<Mailbox,Object>> peers;
    if(!existing)for(const auto& peer:boxes)if(peer.legacyName)peers.emplace_back(peer,target(peer));
    auto checkFixed=[&]{
        for(const auto& [peer,pinned]:peers)guardBox(peer,pinned);
        point(hook,"validate-selection");
        require(!present(root/".mailfiles-v1")&&identity(root)==fixed["root"]&&identity(d)==fixed["profile"]&&
            identity(config)==fixed["config"]&&deviceId(config)==installation&&
            file(config/"installation.json",installation)==fixed["installation"]&&
            file(config/"ready.json",installation)==fixed["installationReady"]&&
            file(root/".ggmail-v2.json",group)==fixed["marker"]&&file(d/"ready.json",group)==fixed["ready"]&&
            identity(ledger.path)==fixed["catalog"],Code::Reconfirm);
        if(fixed.contains("deviceProfile"))require(identity(y)==fixed["deviceProfile"]&&
            file(y/"accounts.json",profile)==fixed["accounts"]&&object(y/"accounts.json")==emptyAccounts(profile,installation),Code::Reconfirm);
        guardBox(m,locations);
        if(fixed.contains("legacy"))require(legacy(*this,m,false,false)==fixed["legacy"],Code::Reconfirm);
        if(fixed.contains("created"))require(file(m.base/"created.json",m.accountId)==fixed["created"],Code::Reconfirm);
    };
    if(selection.contains("legacy"))fixed["legacy"]=selection["legacy"];
    if(selection.contains("created"))fixed["created"]=selection["created"];
    auto checkLedger=[&]{
        checkFixed();auto l=gen::inspect(ledger);
        require(generationTag(l)==generationTag(shared),Code::Conflict);
    };
    auto checkBinding=[&]{
        if(!fixed.contains("terminal"))return;
        require(identity(terminal.path)==fixed["terminal"]&&
            generationTag(gen::inspect(terminal))==generationTag(binding),Code::Conflict);
    };
    auto checkBoth=[&]{checkLedger();checkBinding();};
    checkBoth();
    if(existing){
        reconcile(ledger,shared);shared=gen::inspect(ledger,true);stable(shared);
        if(!binding.empty()){
            reconcile(terminal,binding);binding=gen::inspect(terminal,true);stable(binding);
        }
    }else{
        stable(shared);stable(binding);
        for(const auto& box:boxes)evidence(box);
        if(m.managed())require(!present(m.base)&&!present(u.path)&&!present(m.account),Code::Conflict);
        else require(fixed.contains("legacy"),Code::Reconfirm);
        auto next=manifest;auto rows=manifest["mailboxes"].toArray();rows.append(row(m));
        auto revision=manifest["revision"].toInt();
        require(revision<INT_MAX);next["revision"]=revision+1;next["mailboxes"]=rows;
        auto updated=decode(root,next);
        gen::Change op;op.groupId=newGroup;op.objects={{"manifest",next}};op.checkpoint=hook;
        op.evidence=selection;op.validate=[&]{checkFixed();checkBinding();};
        point(hook,"writing-manifest");shared=gen::commit(ledger,shared,op);
        fixed["ledger"]=shared.ref(true);manifest=next;boxes=std::move(updated);
        point(hook,"after-manifest");checkBoth();
    }
    const auto l=shared.ref(true),reserved=reservation(*this,m);
    const auto q=uuid(ancestor(shared,reserved,"catalog")["groupId"]);
    const bool freshDevice=!fixed.contains("deviceProfile");
    if(freshDevice){
        require(existing&&!present(y),Code::Reconfirm);
        if(m.managed())verifyInitial(b,creation(*this,m,true)["initialBox"].toObject());
        else verifyInitial(b,origins.at(k));
        auto profiles=Dir(config,false,true).child("profiles",true);
        auto profileDir=profiles.exclusiveChild(str(profile));
        point(hook,"writing-accounts");checkBoth();
        gen::appendNew(y/"accounts.json",emptyAccounts(profile,installation),profile,hook);
        fixed["deviceProfile"]=directoryId(profileDir);fixed["accounts"]=file(y/"accounts.json",profile,true);
        point(hook,"after-accounts");
    }
    if(!freshDevice)point(hook,"after-accounts");
    if(m.legacyName&&!fixed.contains("legacy")){
        // Another I confirms its own copy. Missing evidence on an already
        // bound target cannot be repaired by adopting the current directory.
        require(!table["legacy"].toArray().contains(legacyRow(m)),Code::Reconfirm);
        verifyInitial(b,origins.at(k));checkBoth();
        auto dir=Dir(y,false,true).child("legacy",true);
        gen::appendNew(dir.path()/(str(k)+".json"),legacyRecord(m,installation,origins.at(k)),profile,hook);
        fixed["legacy"]=legacy(*this,m,true,false);
    }
    auto rows=table["legacy"].toArray();
    const bool needsLegacy=m.legacyName&&!rows.contains(legacyRow(m));
    if(needsLegacy){
        for(auto r:rows)require(r.toObject()["accountId"]!=m.accountId,Code::Reconfirm);
        rows.append(legacyRow(m));
    }
    bool covered=false;
    for(const auto& h:binding.commits){
        if(h["groupId"]==q)covered=true;
    }
    if(binding.empty()||needsLegacy||!covered){
        gen::Change op;op.groupId=q;op.objects={{"binding",bindingBody(installation,profile,root,rows)}};
        op.dependencies={l};op.evidence=fixed;op.checkpoint=hook;op.validate=checkLedger;
        point(hook,"before-binding");point(hook,"writing-binding");
        binding=gen::commit(terminal,binding,op);
        table=gen::body(terminal,binding,"binding");
        fixed["terminal"]=identity(terminal.path);fixed["binding"]=binding.ref(true);
        point(hook,"after-binding");checkBoth();
    }
    resync(d,y);
    if(m.legacyName){legacy(*this,m,true,true);checkBoth();return;}

    auto records=gen::inspect(u,true);
    require(generationTag(records)==selection["proofStatus"],Code::Reconfirm);
    Object initial;
    if(fixed.contains("created")){
        const auto data=creation(*this,m,true);
        require(data["reservation"]==reserved,Code::Reconfirm);
        initial=data["initialBox"].toObject();
        verifyInitial(b,initial);
    }else{
        // Only the device that reserved A can finish creation. A previous
        // proof or a previously published B precludes empty initialization.
        require(records.empty()&&!origins.contains(k)&&!hasLocalOperation(u),Code::Reconfirm);
        auto plan=localRecord(ledger,reserved,q);
        require(plan["accountId"]==m.accountId&&plan["root"]==fixed["root"]&&plan["config"]==fixed["config"],Code::Reconfirm);
        auto areas=Dir(d,false,true).child("accounts",true);
        const bool hadBase=locations.contains("base");
        auto area=hadBase?areas.child(str(m.accountId)):areas.exclusiveChild(str(m.accountId));
        locations["base"]=directoryId(area);checkBoth();
        auto boxRecords=gen::inspect(b,true);
        if(boxRecords.empty()){
            require(!hadBase&&!hasLocalOperation(b)&&!present(m.drafts),Code::Reconfirm);
            auto drafts=area.exclusiveChild("drafts");locations["drafts"]=directoryId(drafts);
            auto meta=area.exclusiveChild("meta");locations["box"]=directoryId(meta);checkBoth();
            gen::Change op;op.groupId=q;op.checkpoint=hook;op.evidence=fixed;op.evidence["locations"]=locations;
            op.validate=checkBoth;
            boxRecords=gen::commit(b,boxRecords,op);
        }else{
            require(boxRecords.commits.size()==1,Code::Reconfirm);checkCommit(boxRecords,q,{});
            require(localRecord(b,latest(boxRecords),q)["locations"]==locations,Code::Reconfirm);
            reconcile(b,boxRecords);boxRecords=gen::inspect(b,true);
        }
        initial=boxRecords.ref(true);
    }
    point(hook,"before-managed-area-sync");checkBoth();syncArea(m);
    point(hook,"after-managed-area-sync");checkBoth();
    if(!fixed.contains("created")){
        const auto data=created(m,q,reserved,initial);
        fixed["created"]=gen::appendNew(m.base/"created.json",data,m.accountId,hook);
        require(creation(*this,m,true)==data,Code::Reconfirm);
    }
    const auto expected=proof(m,installation);
    auto guard=[&]{
        checkBoth();require(proof(m,installation)==expected,Code::Reconfirm);
        originRef(b,initial);
    };
    guard();
    if(records.empty()){
        require(!hasLocalOperation(u),Code::Reconfirm);
        point(hook,"writing-managed-completion");guard();
        gen::Change op;op.groupId=q;op.objects={{"proof",expected}};
        op.dependencies={l,binding.ref(true),initial};op.evidence=fixed;op.evidence["locations"]=locations;
        op.validate=guard;op.checkpoint=hook;
        records=gen::commit(u,records,op);
        point(hook,"after-managed-completion");
    }else{
        checkProof(*this,m,creation(*this,m,true),u,records);
        if(!records.uncertain.isEmpty()){
            require(onlyTip(records)["requires"].toArray()==Array{l,binding.ref(true),initial},Code::Reconfirm);
            auto prior=localRecord(u,latest(records),q);
            auto expectedEvidence=fixed;expectedEvidence["locations"]=locations;
            require(prior==expectedEvidence,Code::Reconfirm);
            guard();reconcile(u,records);
        }
    }
    records=gen::inspect(u,true);stable(records);guard();
    checkProof(*this,m,creation(*this,m,true),u,records);
}
}
}
namespace gg::registry::catalog {
namespace {
Object deviceEvidence(const Session& s,const QString& name) {
    auto data=s.baseEvidence;
    if(name=="binding")data.remove("binding");
    else data["proofRoot"]=identity(s.stream(name).path);
    return data;
}
Object deviceChoice(const Session& s,const Stream& st,const Snapshot& records,const QString& choice,bool sync) {
    require(records.heads.contains(choice),Code::Conflict);
    auto selected=records;selected.heads={choice};Object evidence;
    if(st.name=="binding"){
        const auto t=peek(st,selected,"binding");
        for(auto v:t["legacy"].toArray()){
            const auto a=v.toObject()["accountId"].toString();
            auto it=std::find_if(s.boxes.begin(),s.boxes.end(),[&](const auto& m){return m.accountId==a;});
            require(it!=s.boxes.end()&&it->legacyName&&v==legacyRow(*it),Code::Reconfirm);
            evidence[a]=legacy(s,*it,sync,false);
        }
    }else{
        auto it=std::find_if(s.boxes.begin(),s.boxes.end(),[&](const auto& m){
            return m.managed()&&st.name=="managed/"+m.accountId;
        });
        require(it!=s.boxes.end(),Code::Reconfirm);
        const auto fixed=creation(s,*it,sync);
        checkProof(s,*it,fixed,st,selected);
        evidence["created"]=file(it->base/"created.json",it->accountId,sync);
        evidence["locations"]=target(*it);
        if(sync)syncArea(*it);
    }
    return evidence;
}
}
Object Session::compareDevice(const QString& name,bool sync) {
    require(name=="binding"||(name.startsWith("managed/")&&uuid4(name.mid(8))));
    stable(shared);readDevice(sync,false,name=="binding");
    if(name!="binding")stable(binding);
    const auto st=stream(name);auto records=name=="binding"?binding:gen::inspect(st,sync);
    require(records.pending.isEmpty()&&records.uncertain.isEmpty(),Code::Uncertain);
    if(records.heads.size()<2)return {};
    Array heads,parents;
    for(const auto& id:records.heads){
        parents.append(records.refs.value(id));
        Object entry{{"id",id},{"eligible",false},{"count",1}};
        if(name=="binding"){
            auto ref=records.commits.value(id)["values"].toObject()["binding"].toObject();
            entry["count"]=gen::readObject(st,ref)["legacy"].toArray().size();
        }
        try{
            entry["selection"]=deviceChoice(*this,st,records,id,sync);
            entry["eligible"]=true;
        }catch(const Error& e){
            if(e.code!=Code::Reconfirm&&e.code!=Code::Permission&&e.code!=Code::Invalid)throw;
        }
        heads.append(entry);
    }
    return {{"stream",name},{"heads",heads},{"parents",parents},{"evidence",deviceEvidence(*this,name)}};
}
void Session::resolveDevice(const Object& approved,const QString& chosen,const Checkpoint& hook){
    const auto name=approved["stream"].toString();
    require(!approved.isEmpty()&&compareDevice(name,true)==approved,Code::Conflict);
    const auto st=stream(name);auto records=name=="binding"?binding:gen::inspect(st,true);
    Array parents;
    for(const auto& h:records.heads)parents.append(records.refs.value(h));
    require(parents==approved["parents"].toArray(),Code::Conflict);
    const auto selected=deviceChoice(*this,st,records,chosen,true);
    auto guard=[&]{
        point(hook,"validate-selection");Session now(root,config);now.readDevice(false,false,name=="binding");
        stable(now.shared);if(name!="binding")stable(now.binding);
        require(deviceEvidence(now,name)==approved["evidence"]&&
                deviceChoice(now,st,records,chosen,false)==selected,Code::Reconfirm);
    };
    gen::Change op;op.kind="resolve";op.chosen=chosen;op.checkpoint=hook;op.validate=guard;
    op.dependencies={shared.ref(true)};
    if(name!="binding"){
        op.dependencies.append(binding.ref(true));
        op.dependencies.append(records.commits.value(chosen)["requires"].toArray().at(2));
    }
    op.evidence={{"selection",selected},{"device",approved["evidence"]}};
    auto done=gen::commit(st,records,op);guard();
    require(gen::inspect(st,true).ref()==done.ref(),Code::Uncertain);
}
}
