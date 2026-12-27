#include "filestore.hpp"
#include "adapters/registry_io.hpp"
#include <QCryptographicHash>
#include <QDateTime>
#include <QJsonDocument>
#include <QHash>
#include <sys/file.h>
#include <map>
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
void privateDirectories(const fs::path& p){
    // mkdirat through a pinned parent, with no symlink resolution even on intermediate components.
    auto parent=p;
    while (parent.filename()!=".ggmail") {ensure(parent.has_filename());parent=parent.parent_path();}
    parent=parent.parent_path();
    Fd dir(directory(parent));
    for (const auto& part:p.lexically_relative(parent)){
        ensure(mail::native_detail::safePart(part.native()));
        if (!::mkdirat(dir.value,part.c_str(),0700)) ensure(!::fsync(dir.value));
        else ensure(errno==EEXIST);
        Fd next(::openat(dir.value,part.c_str(),O_NOFOLLOW|O_CLOEXEC|O_DIRECTORY|O_RDONLY));
        struct stat info{};
        ensure(!::fstat(next.value,&info) && info.st_uid==::geteuid() && !(info.st_mode&0077));
        std::swap(dir.value,next.value);
    }
}
struct Lock {
    registry::io::Directory profile;
    registry::io::WriteLock write;
    Fd dir;
    static registry::io::Directory profileDirectory(const Account& a) {
        ensure(a.writable());registry::io::Directory root(a.account.parent_path());ensure(a.writable());
        return root.child(".ggmail",true).child("profiles",true).child("default",true);
    }
    static int openAccount(const Account& a,const registry::io::Directory& profile) {
        ensure(a.writable());
        auto dir=profile.child("accounts",true).child(a.base.filename().native(),true);
        return ::dup(dir.fd());
    }
    explicit Lock(const Account& a):profile(profileDirectory(a)),write(profile),dir(openAccount(a,profile)) {
        ensure(!::flock(dir.value,LOCK_EX|LOCK_NB));
    }
};
Obj json(const fs::path& file,bool optional=false) {
    if(optional && fs::symlink_status(file).type()==fs::file_type::not_found) return {};
    const auto content=readFile(file,maxFile);
    auto doc=QJsonDocument::fromJson(QByteArray::fromRawData(content.data(),content.size()));
    ensure(doc.isObject() && !doc.object().isEmpty());
    return doc.object();
}
void publish(const fs::path& file,const Obj& data) {
    auto b=QJsonDocument(data).toJson(QJsonDocument::Compact);
    ensure(b.size()<=qsizetype(maxFile));
    const auto name=file.filename().native(), temp="."+str(uuid())+".tmp";
    Fd parent(directory(file.parent_path()));
    Fd fd(::openat(parent.value,temp.c_str(),O_CREAT|O_EXCL|O_WRONLY|O_CLOEXEC|O_NOFOLLOW,0600));
    ensure(fd.value>=0);
    try {
        ensure(!::fchmod(fd.value,0600));
        qsizetype written=0;
        while(written<b.size()) {
            auto n=::write(fd.value,b.constData()+written,b.size()-written);
            if(n<0 && errno==EINTR) continue;
            ensure(n>0);written+=n;
        }
        ensure(!::fsync(fd.value));
        ensure(!::renameat(parent.value,temp.c_str(),parent.value,name.c_str()));
    } catch (...) {
        ::unlinkat(parent.value,temp.c_str(),0);
        throw;
    }
    ensure(!::fsync(parent.value));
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
Account::Account(const fs::path& a,std::shared_ptr<registry::StorageLocator> l):account(a),locator(std::move(l)) {
    if(!locator)locator=std::make_shared<registry::StorageLocator>(a.parent_path());
    storage=locator->resolve(a);base=storage.base;
}
bool Account::writable() const {
    const auto current=locator->resolve(account);
    return current.writable&&current.profileId==storage.profileId&&current.accountId==storage.accountId&&current.base==base;
}
fs::path Account::source(const QString& relative) const {
    ensure(safeRelative(relative));
    if(storage.managed()&&relative.startsWith("草稿/"))return storage.drafts/str(relative.sliced(3));
    return account/str(relative);
}
fs::path Account::createDraft(const mail::Message& message) const {
    Lock lock(*this);
    if(!storage.managed())return mail::createDraft(account.parent_path(),account,message);
    privateDirectories(storage.drafts);return mail::saveDraft(storage.drafts,message);
}
Obj Account::book(QString id) const {
    if(id.isEmpty()){
        auto ptr=json(base/"rules/current.json",true);
        if(ptr.isEmpty())return {{"rules",Arr{}},{"autoIn",false},{"autoOut",false}};
        id=version(ptr);
    }
    ensure(validId(id));
    auto data=json(base/"rules"/str(id)/"rules.json");
    ensure(version(data)==id && data["format"]==1 && data["rules"].isArray() &&
           data["owner"]==pathString(account.filename()));
    return data;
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
    Lock lock(*this);
    const auto previous=version(book());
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
    const auto generation=base/"rules"/str(id);
    privateDirectories(generation);
    publish(generation/"rules.json",data);
    publish(base/"rules/current.json",{{"version",id}});
}
Obj Account::folders() const {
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
    auto extra=json(base/"folders.json",true);
    for(auto it=extra.begin();it!=extra.end();++it) {
        ensure(safeRelative(it.key()) && validId(it.value().toString()));
        if(!result.contains(it.key()) && result.contains(it.key().section('/',0,-2)))
            result[it.key()]=it.value();
    }
    return result;
}
void Account::createFolder(QString relative) const {
    Lock lock(*this);
    const auto existing=folders();
    ensure(safeRelative(relative) && relative.contains('/') &&
           existing.contains(relative.section('/',0,-2)) && !existing.contains(relative));
    auto extra=json(base/"folders.json",true);
    extra[relative]=uuid();
    publish(base/"folders.json",extra);
}
Obj Account::state() const{
    auto o=json(base/"state.json",true);
    ensure(o.isEmpty() || (o["format"]==1 && o["items"].isObject() && validId(version(o)) &&
           o["owner"]==pathString(account.filename())));
    return o;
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
    Lock lock(*this);
    auto prev=state();
    const auto rules=book();
    ensure(preview.rulesVersion==key(rules)&&preview.stateVersion==key(prev));
    // Re-read the exact scope before committing. Detect additions, edits, changed
    // subfolders or externally modified attachments. Never trust a caller's plan.
    auto check=trial(preview.query,rules,job,preview.automatic);
    if(check.cancelled)return {0,true};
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
    publish(base/"state.json",prev);
    return {committed,job.cancel.load()};
}
int Account::undo() const {
    Lock lock(*this);
    auto data=state();
    auto undo=data["undo"].toObject();
    auto items=data["items"].toObject(),after=undo["after"].toObject(),before=undo["before"].toObject();
    ensure(!after.isEmpty()&&before.keys()==after.keys());
    for(auto it=before.begin();it!=before.end();++it){
        ensure(items[it.key()]==after[it.key()]);
        if(it.value().isNull())items.remove(it.key());
        else items[it.key()]=it.value();
    }
    data.remove("undo");data["items"]=items;data["version"]=uuid();
    publish(base/"state.json",data);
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
