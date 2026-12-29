#include "generation_store.hpp"
#include "draft.hpp"
#include "native.hpp"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>
#include <dirent.h>
#include <sys/statvfs.h>
#include <sys/vfs.h>
#include <linux/magic.h>

namespace gg::generation {
using namespace registry;
using io::Directory;
using mail::draft_detail::Fd;
namespace {
constexpr qsizetype MiB=1024*1024;
QString hash(const QByteArray& data){
    return QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());
}
QByteArray encode(const Object& obj){return QJsonDocument(obj).toJson(QJsonDocument::Compact);}
std::string filename(const QString& id){
    require(uuid4(id));
    return id.toStdString()+".json";
}
void flush(int fd){
    while(::fsync(fd))if(errno!=EINTR)throw Error(Code::Io);
}
struct Record {Object data,ref;};
Object reference(const QString& id,const QByteArray& bytes,const struct stat& st){
    return {{"id",id},{"bytes",bytes.size()},{"sha256",hash(bytes)},{"ino",QString::number(qulonglong(st.st_ino))}};
}
struct File {
    Fd fd;
    struct stat st{};
    File(const Directory& dir,const std::string& name)
        :fd(io::checkedDescriptor(::openat(dir.fd(),name.c_str(),O_RDONLY|O_NOFOLLOW|O_NONBLOCK|O_CLOEXEC))){
        require(!::fstat(fd.value,&st)&&S_ISREG(st.st_mode)&&st.st_nlink==1&&
            st.st_uid==::geteuid()&&(st.st_mode&07777)==0600,Code::Permission);
    }
};
Record read(const Directory& dir,const std::string& name,const QString& id,qsizetype limit,bool sync=false){
    require(mail::native_detail::safePart(name));
    File f(dir,name);
    require(f.st.st_size>0&&f.st.st_size<=limit);
    if(sync)flush(f.fd.value);
    QByteArray bytes(f.st.st_size,Qt::Uninitialized);
    for(qsizetype pos=0;pos<bytes.size();){
        auto n=::read(f.fd.value,bytes.data()+pos,bytes.size()-pos);
        if(n<0&&errno==EINTR)continue;
        require(n>0,Code::Io);
        pos+=n;
    }
    struct stat end{};
    require(!::fstat(f.fd.value,&end)&&end.st_size==f.st.st_size&&end.st_ctim.tv_sec==f.st.st_ctim.tv_sec&&
        end.st_ctim.tv_nsec==f.st.st_ctim.tv_nsec&&mail::draft_detail::sameFileAt(dir.fd(),name,f.fd.value),Code::Conflict);
    return {parse(bytes,limit),reference(id,bytes,f.st)};
}
void point(const Checkpoint& hook,const std::string& name){if(hook)hook(name.c_str());}

// The descriptor stays open from computation of the planned Ref to publication.
// In particular there is no temporary *name* that a second writer can replace.
class Prepared {
    Directory dir;
    std::string name;
    QByteArray bytes;
    Fd fd;
    void check(int links) const {
        struct stat st{};
        require(!::fstat(fd.value,&st)&&st.st_nlink==nlink_t(links)&&st.st_uid==::geteuid()&&
            (st.st_mode&07777)==0600&&mail::draft_detail::equalFileBytes(fd.value,
            {bytes.constData(),size_t(bytes.size())}),Code::Conflict);
        if(links)require(mail::draft_detail::sameFileAt(dir.fd(),name,fd.value),Code::Conflict);
        dir.check();
    }
public:
    Object ref;
    Prepared(const fs::path& file,const Object& obj,const QString& id,qsizetype limit=MiB)
        :dir(file.parent_path(),false,true),name(file.filename()),bytes(encode(obj)),
         fd(io::checkedDescriptor(mail::draft_detail::anonymousFile(dir.fd()))){
        require(mail::native_detail::safePart(name)&&parse(bytes,limit)==obj);
        for(qsizetype pos=0;pos<bytes.size();){
            auto n=::write(fd.value,bytes.constData()+pos,bytes.size()-pos);
            if(n<0&&errno==EINTR)continue;
            require(n>0,Code::Io);
            pos+=n;
        }
        flush(fd.value);
        check(0);
        struct stat st{};
        require(!::fstat(fd.value,&st));
        ref=reference(id,bytes,st);
    }
    void publish(const std::string& type,const Checkpoint& hook,const std::function<void()>& validate={}){
        point(hook,"before-"+type+"-link");
        if(validate)validate();
        check(0);
        if(mail::draft_detail::linkFileAt(fd.value,dir.fd(),name)){
            if(errno==EEXIST)throw Error(Code::Conflict);
            throw Error(errno==EIO?Code::Uncertain:Code::Io);
        }
        try{
            point(hook,"after-"+type+"-link");
            check(1);
            flush(fd.value);
            flush(dir.fd());
            point(hook,"after-"+type+"-sync");
            check(1);
            if(validate)validate();
        }catch(...){throw Error(Code::Uncertain);}
    }
};
bool box(const Stream& s){return s.name.startsWith("box/");}
bool device(const Stream& s){return s.name=="binding"||s.name.startsWith("managed/");}
qsizetype bodyLimit(const Stream& s){return (box(s)?128:4)*MiB;}
QStringList keys(const Stream& s){
    if(s.name=="catalog")return {"manifest"};
    if(s.name=="binding")return {"binding"};
    if(s.name.startsWith("managed/"))return {"proof"};
    require(box(s));
    return {"folders","rules","state"};
}
Object common(const Stream& s,const QString& id,const QString& group){
    require(uuid4(id)&&uuid4(group)&&uuid4(s.profileId));
    Object o{{"format",2},{"profileId",s.profileId},{"stream",s.name},{"id",id},{"groupId",group}};
    if(device(s)){require(uuid4(s.installationId));o.insert("installationId",s.installationId);}
    return o;
}
void fields(const Object& o,Object base,const QStringList& extra){
    for(const auto& k:extra){require(o.contains(k));base.insert(k,o[k]);}
    require(o==base);
}
Record object(const Stream& s,const Directory& dir,const Object& ref,bool sync){
    const auto id=ref["id"].toString();
    // Migrated rule versions retain their original canonical UUID.
    const bool imported=box(s)&&!uuid4(id);
    if(imported)require(!QUuid(id).isNull()&&QUuid(id).toString(QUuid::WithoutBraces)==id);
    auto obj=read(dir,imported?id.toStdString()+".json":filename(id),id,bodyLimit(s),sync);
    if(imported)require(obj.data["version"]==id);
    require(obj.ref==ref,Code::Conflict);
    return obj;
}
struct Listing {
    QMap<QString,int> mask;
    bool operator==(const Listing&) const=default;
};
void list(const Directory& dir,int bit,Listing& out){
    auto raw=io::checkedDescriptor(::openat(dir.fd(),".",O_DIRECTORY|O_NOFOLLOW|O_RDONLY|O_CLOEXEC));
    auto close=[](DIR* d){::closedir(d);};
    std::unique_ptr<DIR,decltype(close)> reader(::fdopendir(raw),close);
    if(!reader){::close(raw);throw Error(Code::Resource);}
    for(;;){
        errno=0;
        auto e=::readdir(reader.get());
        if(!e){require(!errno,Code::Io);break;}
        const std::string name=e->d_name;
        if(name=="."||name=="..")continue;
        auto id=QString::fromStdString(name).left(36);
        require(name==filename(id));
        out.mask[id]|=bit;
    }
}
struct Dirs {
    Directory series,objects,intents,commits,outcomes;
    Dirs(const Stream& s,bool create=false):series(s.path,create,true),objects(series.child("objects",create)),
        intents(series.child("intents",create)),commits(series.child("commits",create)),outcomes(series.child("outcomes",create)){}
    Listing listing()const{
        Listing out;
        list(intents,1,out);list(commits,2,out);list(outcomes,4,out);
        return out;
    }
    void check(bool sync=false)const{
        for(auto d:{&objects,&intents,&commits,&outcomes,&series}){
            if(sync)flush(d->fd());
            d->check();
        }
    }
};
QJsonArray parents(const Snapshot& snap){
    QJsonArray array;
    for(const auto& h:snap.heads)array.append(snap.refs.value(h));
    return array;
}
void validateRef(Object ref,bool imported=false){
    auto id=ref["id"].toString();
    require(ref.size()==4&&(uuid4(id)||(imported&&!QUuid(id).isNull()&&QUuid(id).toString(QUuid::WithoutBraces)==id))&&ref["bytes"].toInteger()>0&&
        ref["ino"].toString().toULongLong()>0&&ref["sha256"].toString().size()==64);
    for(auto ch:ref["sha256"].toString())require(QString("0123456789abcdef").contains(ch));
}
void dependencies(const Stream& s,const QJsonArray& deps){
    QStringList names;
    if(device(s))names<<"catalog";
    if(s.name.startsWith("managed/"))names<<"binding"<<"box/"+s.name.mid(8);
    for(const auto& v:deps){
        auto ref=v.toObject();
        require(names.removeOne(ref.take("stream").toString()));
        validateRef(ref);
    }
    require(names.isEmpty());
}
void validateRecord(const Stream& s,const Object& o,const Object& base){
    fields(o,base,{"kind","parents","requires","values","chosen","restoredFrom"});
    require(o["parents"].isArray()&&o["requires"].isArray()&&o["values"].toObject().keys()==keys(s));
    dependencies(s,o["requires"].toArray());
    auto ps=o["parents"].toArray();
    auto kind=o["kind"].toString();
    require((kind=="init"&&ps.isEmpty())||((kind=="update"||kind=="restore")&&ps.size()==1)||
        (kind=="resolve"&&ps.size()>1));
    if(kind=="restore"){
        auto from=o["restoredFrom"].toObject();
        require(box(s)&&from.size()==2&&(from["type"]=="generation"||from["type"]=="importedRule"));
        validateRef(from["ref"].toObject(),from["type"]=="importedRule");
    }else require(o["restoredFrom"].isNull());
    QString last;
    bool found=false;
    for(auto v:ps){
        auto ref=v.toObject();
        validateRef(ref);
        const auto id=ref["id"].toString();
        require(id>last);
        found|=id==o["chosen"].toString();
        last=id;
    }
    require(kind=="resolve"&&s.name!="catalog"?found:o["chosen"].isNull());
}
}
QStringList headsOf(const Snapshot& snap){
    QStringList heads;
    QMap<QString,int> count;
    QMap<QString,QStringList> children;
    QStringList queue;
    for(auto it=snap.commits.cbegin();it!=snap.commits.cend();++it){
        const auto ps=it->value("parents").toArray();
        count[it.key()]=ps.size();
        if(ps.isEmpty())queue<<it.key();
        for(auto v:ps){
            auto p=v.toObject();
            auto id=p["id"].toString();
            require(snap.refs.value(id)==p);
            children[id]<<it.key();
        }
        if(it->value("kind")=="resolve"&&!it->value("chosen").isNull())
            require(snap.commits.value(it->value("chosen").toString())["values"]==it->value("values"));
    }
    require(snap.commits.isEmpty()||queue.size()==1);
    for(qsizetype i=0;i<queue.size();++i){
        auto id=queue.at(i);
        if(!children.contains(id))heads<<id;
        for(const auto& child:children.value(id))if(!--count[child])queue<<child;
    }
    require(queue.size()==snap.commits.size());
    heads.sort();
    return heads;
}
namespace {
Snapshot scan(const Stream& s,const Dirs& dirs,bool sync){
    const auto before=dirs.listing();
    Snapshot snap;
    QMap<QString,Object> bodies;
    for(auto it=before.mask.cbegin();it!=before.mask.cend();++it){
        const auto id=it.key();
        require(it.value()&1);
        auto intent=read(dirs.intents,filename(id),id,MiB,sync);
        auto base=common(s,id,intent.data["groupId"].toString());
        fields(intent.data,base,{"commit"});
        auto planned=intent.data["commit"].toObject();
        validateRef(planned);
        require(planned["id"]==id);
        if(it.value()&4){
            auto end=read(dirs.outcomes,filename(id),id,MiB,sync).data;
            base["intent"]=intent.ref;
            base["status"]=(it.value()&2)?"done":"aborted";
            base["commit"]=(it.value()&2)?QJsonValue(planned):QJsonValue::Null;
            require(end==base);
        }else if(it.value()&2)snap.uncertain<<id;
        else snap.pending<<id;
        if(!(it.value()&2))continue;
        auto record=read(dirs.commits,filename(id),id,MiB,sync);
        require(record.ref==planned,Code::Conflict);
        validateRecord(s,record.data,common(s,id,intent.data["groupId"].toString()));
        for(const auto& k:keys(s)){
            auto v=record.data["values"].toObject()[k];
            if(box(s)&&v.isNull())continue;
            auto ref=v.toObject();
            QString oid=ref["id"].toString();
            if(!bodies.contains(oid)){
                auto r=object(s,dirs.objects,ref,sync);
                if(k=="rules")require(r.data["version"]==oid);
                bodies.insert(oid,r.ref);
            }
            require(bodies.value(oid)==ref&&!ref.isEmpty());
        }
        snap.commits[id]=record.data;
        snap.refs[id]=planned;
    }
    snap.heads=headsOf(snap);
    dirs.check(sync);
    require(before==dirs.listing(),Code::Conflict);
    snap.entries=before.mask.size();
    return snap;
}
void compare(const Snapshot& expected,const Snapshot& actual){
    require(actual.heads==expected.heads&&actual.refs==expected.refs&&
        actual.pending.isEmpty()&&actual.uncertain.isEmpty(),Code::Conflict);
}
void confirm(const Stream& s,const Dirs& d,const Object& base,const Object& intent,
             const Object& planned,const Checkpoint& hook,const std::function<void()>& validate){
    Object end=base;
    end["intent"]=intent;
    end["status"]=planned.isEmpty()?"aborted":"done";
    end["commit"]=planned.isEmpty()?QJsonValue::Null:QJsonValue(planned);
    Prepared out(d.outcomes.path()/filename(base["id"].toString()),end,base["id"].toString());
    out.publish("outcome",hook,validate);
    d.check(true);
    (void)s;
}
}
Object Snapshot::head()const{
    require(pending.isEmpty()&&uncertain.isEmpty(),Code::Uncertain);
    require(heads.size()==1,Code::Conflict);
    return commits.value(heads.first());
}
Object Snapshot::values()const{return head()["values"].toObject();}
Object Snapshot::ref(bool cross)const{
    auto c=head();
    auto r=refs.value(heads.first());
    if(cross)r["stream"]=c["stream"];
    return r;
}
void syncFile(const fs::path& f){
    Directory d(f.parent_path(),false,true);
    File file(d,f.filename());
    flush(file.fd.value);
    require(mail::draft_detail::sameFileAt(d.fd(),f.filename(),file.fd.value));
    d.check();
}
void syncDirectory(const fs::path& p){
    Directory d(p,false,true);flush(d.fd());d.check();
}
Object fileRef(const fs::path& f,const QString& id,qsizetype limit){
    Directory dir(f.parent_path(),false,true);
    auto ref=read(dir,f.filename(),id,limit).ref;
    dir.check();
    return ref;
}
Object appendNew(const fs::path& file,const Object& data,const QString& id,const Checkpoint& hook){
    Prepared tmp(file,data,id,128*MiB);
    tmp.publish("object",hook);
    return tmp.ref;
}
Object readObject(const Stream& s,const Object& ref){
    Directory dir(s.path/"objects",false,true);
    auto value=object(s,dir,ref,false);
    dir.check();
    return value.data;
}
Object body(const Stream& s,const Snapshot& snap,const QString& key){
    auto val=snap.values().value(key);
    if(val.isNull()&&box(s))return {};
    return readObject(s,val.toObject());
}
Snapshot inspect(const Stream& s,bool sync){
    struct stat st{};
    if(::lstat(s.path.c_str(),&st)){
        require(errno==ENOENT,Code::Io);
        return {};
    }
    for(int i=0;;++i){
        try{return scan(s,Dirs(s),sync);}
        catch(const Error& e){if(i||e.code!=Code::Conflict)throw;}
    }
}
Capacity capacity(quint64 available,quint64 total,quint64 inodes,quint64 estimate,qsizetype count,bool recovery){
    if(available<estimate||inodes<12)return Capacity::Stop;
    const auto free=available-estimate;
    if(!recovery&&(free<64*MiB||count>=100000))return Capacity::Stop;
    return free<total/10||count>=80000?Capacity::Warn:Capacity::Normal;
}
Capacity space(const fs::path& path,quint64 bytes,qsizetype count,bool recovery){
    Directory d(path,false,true);
    struct statvfs v{};
    struct statfs info{};
    require(!::fstatvfs(d.fd(),&v)&&!::fstatfs(d.fd(),&info),Code::Io);
    require(info.f_type!=NFS_SUPER_MAGIC&&info.f_type!=CIFS_SUPER_MAGIC&&
            info.f_type!=FUSE_SUPER_MAGIC&&info.f_type!=SMB2_SUPER_MAGIC,Code::Permission);
    return capacity(v.f_bavail*v.f_frsize,v.f_blocks*v.f_frsize,v.f_favail,bytes,count,recovery);
}
Snapshot commit(const Stream& s,const Snapshot& expected,Change change){
    const auto id=change.id.isEmpty()?newId():change.id;
    const auto group=change.groupId.isEmpty()?newId():change.groupId;
    const auto kind=change.kind.isEmpty()?(expected.empty()?"init":"update"):change.kind;
    require(uuid4(s.installationId)&&expected.pending.isEmpty()&&expected.uncertain.isEmpty());
    const auto base=common(s,id,group);
    const auto name=filename(id);
    Dirs d(s,kind=="init");
    auto start=scan(s,d,false);
    compare(expected,start);
    require(kind=="resolve"?start.heads.size()>1:start.heads.size()<=1,Code::Conflict);
    quint64 bytes=4*MiB;
    for(auto v:change.objects)bytes+=encode(v.toObject()).size();
    require(space(s.path,bytes,start.entries)!=Capacity::Stop,Code::Resource);
    Directory checks(s.checks,true,true);
    require(space(s.checks,MiB,0)!=Capacity::Stop,Code::Resource);
    auto preflight=[&]{
        if(change.validate)change.validate();
        d.check();checks.check();
    };
    preflight();
    Object values;
    if(kind=="resolve"&&s.name!="catalog"){
        require(expected.heads.contains(change.chosen)&&change.objects.isEmpty());
        values=expected.commits.value(change.chosen)["values"].toObject();
    }else if(!start.empty()&&kind!="resolve")values=start.values();
    else for(auto key:keys(s))values[key]=QJsonValue::Null;
    for(auto it=change.objects.constBegin();it!=change.objects.constEnd();++it){
        require(values.contains(it.key())&&it->isObject());
        auto obj=it->toObject();
        auto oid=it.key()=="rules"?obj["version"].toString():newId();
        Prepared body(d.objects.path()/filename(oid),obj,oid,bodyLimit(s));
        body.publish("object",change.checkpoint,preflight);
        values[it.key()]=body.ref;
    }
    auto record=base;
    record["kind"]=kind;
    record["parents"]=parents(expected);
    record["requires"]=change.dependencies;
    record["values"]=values;
    record["chosen"]=change.chosen.isEmpty()?QJsonValue::Null:QJsonValue(change.chosen);
    record["restoredFrom"]=change.restoredFrom.isEmpty()?QJsonValue::Null:QJsonValue(change.restoredFrom);
    validateRecord(s,record,base);
    auto bodies=[&]{
        for(auto v:values)if(!v.isNull()||!box(s))object(s,d.objects,v.toObject(),false);
    };
    bodies();
    Prepared commitFile(d.commits.path()/name,record,id);
    auto intent=base;
    intent["commit"]=commitFile.ref;
    auto proof=intent;
    proof["installationId"]=s.installationId;
    proof["parents"]=record["parents"];
    proof["requires"]=change.dependencies;
    proof["device"]=d.series.identity().device;
    proof["ino"]=d.series.identity().inode;
    proof["evidence"]=change.evidence;
    proof["hash"]=hash(encode(record)+encode(change.evidence));
    Prepared checkFile(s.checks/name,proof,id);
    checkFile.publish("check",change.checkpoint,preflight);
    Prepared intentFile(d.intents.path()/name,intent,id);
    intentFile.publish("intent",change.checkpoint,[&]{
        preflight();
        auto view=scan(s,d,false);
        view.pending.removeOne(id);
        compare(start,view);
    });
    auto check=[&]{
        preflight();
        bodies();
        require(read(checks,name,id,MiB).ref==checkFile.ref&&read(d.intents,name,id,MiB).ref==intentFile.ref,Code::Conflict);
        auto current=scan(s,d,false);
        if(current.pending.removeOne(id)){
            compare(start,current);
            require(current.entries==start.entries+1,Code::Conflict);
        }else{
            require(current.refs.value(id)==commitFile.ref&&current.heads==QStringList{id}&&
                current.pending.isEmpty()&&(current.uncertain.isEmpty()||current.uncertain==QStringList{id}),Code::Conflict);
        }
    };
    try{commitFile.publish("commit",change.checkpoint,check);}
    catch(const Error& e){
        struct stat st{};
        if(e.code==Code::Uncertain&&::fstatat(d.commits.fd(),name.c_str(),&st,AT_SYMLINK_NOFOLLOW)&&errno==ENOENT)
            throw Error(Code::Io);
        throw;
    }
    try{
        confirm(s,d,base,intentFile.ref,commitFile.ref,change.checkpoint,check);
        preflight();
        auto result=scan(s,d,false);
        require(result.ref()==commitFile.ref,Code::Conflict);
        return result;
    }catch(...){throw Error(Code::Uncertain);}
}
Result verify(const Stream& s,const QString& id,bool complete,bool abort,const std::function<void()>& validate,
              const std::function<void(const Snapshot&)>& validateHistory){
    require(!(complete&&abort));
    auto name=filename(id);
    Dirs d(s);
    auto snap=scan(s,d,complete||abort);
    if(validateHistory)validateHistory(snap);
    if(snap.heads.size()>1)return Result::Conflict;
    const bool pending=snap.pending.contains(id),unknown=snap.uncertain.contains(id);
    if(!pending&&!unknown){
        if(!snap.commits.contains(id))return Result::NotSaved;
        return snap.heads.contains(id)?Result::Current:Result::Historical;
    }
    if(!(pending&&abort)&&!(unknown&&complete))return pending?Result::Pending:Result::Uncertain;
    require(snap.pending.size()+snap.uncertain.size()==1&&uuid4(s.installationId));
    Directory checks(s.checks,false,true);
    auto localRecord=read(checks,name,id,MiB,true);
    auto intent=read(d.intents,name,id,MiB,true);
    auto proof=localRecord.data;
    auto base=common(s,id,proof["groupId"].toString());
    auto fixed=intent.data;
    fixed["installationId"]=s.installationId;
    fixed["device"]=d.series.identity().device;
    fixed["ino"]=d.series.identity().inode;
    fields(proof,fixed,{"parents","requires","evidence","hash"});
    require(proof["hash"].toString().size()==64&&proof["evidence"].isObject());
    if(pending){
        require(proof["parents"].isArray());
        for(auto p:proof["parents"].toArray()){
            auto ref=p.toObject();
            require(!ref.isEmpty()&&snap.refs.value(ref["id"].toString())==ref);
        }
    }
    else{
        auto record=snap.commits.value(id);require(snap.heads==QStringList{id});
        require(record["id"]==id&&record["parents"]==proof["parents"]&&record["requires"]==proof["requires"]&&
            proof["hash"]==hash(encode(record)+encode(proof["evidence"].toObject())));
    }
    require(space(s.path,MiB,snap.entries,true)!=Capacity::Stop,Code::Resource);
    flush(checks.fd());
    auto check=[&]{
        if(validate)validate();
        d.check(true);checks.check();
        require(read(checks,name,id,MiB,true).ref==localRecord.ref&&read(d.intents,name,id,MiB,true).ref==intent.ref);
        auto now=scan(s,d,true);
        require(now.refs==snap.refs&&now.heads==snap.heads,Code::Conflict);
    };
    confirm(s,d,base,intent.ref,abort?Object{}:snap.refs.value(id),{},check);
    return verify(s,id,false,false,{},validateHistory);
}
}
