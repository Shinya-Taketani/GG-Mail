#include "generation_migration.hpp"
#include "adapters/catalog.hpp"
#include "filestore.hpp"
#include <QCryptographicHash>
#include <QJsonDocument>
#include <QUuid>
#include <dirent.h>
#include <sys/file.h>
#include <set>

namespace gg::migration2 {
namespace {
using namespace registry;
using io::Directory;
using mail::draft_detail::Fd;
using Object=QJsonObject;
using Array=QJsonArray;
using Tree=std::map<std::string,Object>;
namespace gen=generation;
const fs::path profile=".ggmail/profiles/default";
constexpr char oldMarker[]=".mailfiles-v1", marker[]=".ggmail-v2.json", archive[]="gg-mail-backup.json";
constexpr qsizetype pageLimit=1024*1024,bodyLimit=128*pageLimit;
void step(const Checkpoint& hook,const char* name){if(hook)hook(name);}
std::string str(const QString& s){return s.toStdString();}
QString text(const std::string& s){auto q=QString::fromStdString(s);require(str(q)==s);return q;}
QString digest(QByteArrayView data){return QString::fromLatin1(QCryptographicHash::hash(data,QCryptographicHash::Sha256).toHex());}
QByteArray json(const Object& o){return QJsonDocument(o).toJson(QJsonDocument::Compact);}
QString uid(){auto s=newId();require(uuid4(s));return s;}
bool oldId(const QString& s){const QUuid id(s);return !id.isNull()&&id.toString(QUuid::WithoutBraces)==s;}
bool hexKey(const QString& s){
    return s.size()==64&&std::all_of(s.begin(),s.end(),[](QChar c){return (c>='0'&&c<='9')||(c>='a'&&c<='f');});
}
QString uuid(const QJsonValue& v){auto s=v.toString();require(uuid4(s));return s;}
bool present(const fs::path& path){return catalog::present(path);}
Object identity(const Directory& d){const auto i=d.identity();return {{"device",i.device},{"inode",i.inode}};}
Object record(const fs::path& file,qsizetype limit=pageLimit){
    const auto b=Directory(file.parent_path(),false,true).read(file.filename());
    require(b.has_value());return gen::parse(*b,limit);
}
Object markerData(const fs::path& root){
    Directory r(root,false,true);
    require(!present(root/oldMarker));
    auto m=record(root/marker);
    require(m.size()==3&&m["format"]==2&&uuid(m["profileId"])!=uuid(m["groupId"]));
    r.check();return m;
}
std::vector<std::string> names(const Directory& d){
    d.check();
    Fd fd(io::checkedDescriptor(::openat(d.fd(),".",O_RDONLY|O_DIRECTORY|O_CLOEXEC)));
    auto* raw=::fdopendir(fd.value);require(raw,Code::Io);fd.value=-1;
    std::unique_ptr<DIR,int(*)(DIR*)> reader(raw,::closedir);
    std::vector<std::string> result;
    for(;;){
        errno=0;
        auto* e=::readdir(reader.get());
        if(!e){require(!errno,Code::Io);break;}
        std::string n=e->d_name;
        if(n=="."||n=="..")continue;
        require(mail::native_detail::safePart(n));text(n);
        result.push_back(n);
    }
    d.check();std::sort(result.begin(),result.end());return result;
}
bool same(const struct stat& a,const struct stat& b){
    return a.st_dev==b.st_dev&&a.st_ino==b.st_ino&&a.st_uid==b.st_uid&&a.st_mode==b.st_mode&&
        a.st_nlink==b.st_nlink&&a.st_size==b.st_size&&a.st_mtim.tv_sec==b.st_mtim.tv_sec&&
        a.st_mtim.tv_nsec==b.st_mtim.tv_nsec&&a.st_ctim.tv_sec==b.st_ctim.tv_sec&&a.st_ctim.tv_nsec==b.st_ctim.tv_nsec;
}
void writeAll(int fd,QByteArrayView bytes){
    while(!bytes.empty()){
        auto n=::write(fd,bytes.data(),size_t(bytes.size()));
        if(n<0&&errno==EINTR)continue;
        require(n>0,Code::Io);bytes=bytes.sliced(n);
    }
}
// Hash in the same pass as copying, even for a multi-gigabyte native mailbox.
Object scanFile(const fs::path& p,int output=-1,QByteArray* collect=nullptr){
    Directory parent(p.parent_path());
    const auto n=p.filename().native();
    struct stat before{},open{},after{};
    require(!::fstatat(parent.fd(),n.c_str(),&before,AT_SYMLINK_NOFOLLOW)&&
        S_ISREG(before.st_mode)&&before.st_nlink==1&&before.st_uid==::geteuid()&&
        !(before.st_mode&0022)&&before.st_size>=0,Code::Permission);
    Fd file(io::checkedDescriptor(::openat(parent.fd(),n.c_str(),O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC)));
    require(!::fstat(file.value,&open)&&same(before,open),Code::Conflict);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char buf[64*1024];qint64 bytes=0;
    for(;;){
        const auto count=::read(file.value,buf,sizeof buf);
        if(count<0&&errno==EINTR)continue;
        require(count>=0,Code::Io);
        if(!count)break;
        bytes+=count;require(bytes<=open.st_size,Code::Conflict);
        QByteArrayView part(buf,count);
        hash.addData(part);
        if(output>=0)writeAll(output,part);
        if(collect){require(bytes<=bodyLimit);collect->append(part.data(),part.size());}
    }
    require(bytes==open.st_size&&!::fstatat(parent.fd(),n.c_str(),&after,AT_SYMLINK_NOFOLLOW)&&
        same(after,open),Code::Conflict);
    parent.check();
    return {{"device",QString::number(qulonglong(open.st_dev))},{"inode",QString::number(qulonglong(open.st_ino))},
        {"bytes",bytes},{"sha256",QString::fromLatin1(hash.result().toHex())}};
}
Object contents(Object o){o.remove("device");o.remove("inode");return o;}
bool directory(const Object& o){return !o.contains("bytes");}
QString stamp(const Object& o){return o["device"].toString()+"-"+o["inode"].toString();}
// Do not even open an unrecognised control file. In particular, an old
// settings tree or credentials are never migration inputs.
bool legacyControl(const std::string& child,bool isDir){
    const auto parts=text(child).split('/');
    const auto depth=parts.size();
    if(depth==2)return isDir&&parts[1]=="profiles";
    if(depth==3)return isDir&&parts[2]=="default";
    if(depth==4)return isDir?parts[3]=="accounts":(parts[3]=="manifest.json"||parts[3]=="write.lock");
    if(depth==5)return isDir&&(hexKey(parts[4])||uuid4(parts[4]));
    if(depth==6)return isDir?(parts[5]=="rules"||parts[5]=="drafts"):
        (parts[5]=="state.json"||parts[5]=="folders.json");
    if(parts[5]=="drafts")return depth==7&&!isDir&&parts[6].startsWith("draft-")&&parts[6].endsWith(".eml");
    if(depth==7)return isDir?oldId(parts[6]):parts[6]=="current.json";
    return depth==8&&!isDir&&parts[7]=="rules.json";
}
Tree walk(const fs::path& root,bool legacy=false){
    Tree result;
    std::vector<std::string> stack{""};
    std::set<QString> seen;
    while(!stack.empty()){
        auto path=stack.back();stack.pop_back();
        require(std::count(path.begin(),path.end(),'/')<96);
        const auto base=path.empty()?root:root/path;
        const bool control=path==".ggmail"||path.starts_with(".ggmail/");
        Directory dir(base,false,!legacy||control);
        const auto info=identity(dir);
        require(seen.insert(stamp(info)).second);
        result[path]=info;
        if(!path.empty())require(info["device"]==result.at("")["device"]);
        for(const auto& name:names(dir)){
            const auto child=path.empty()?name:path+"/"+name;
            struct stat s{};
            require(!::fstatat(dir.fd(),name.c_str(),&s,AT_SYMLINK_NOFOLLOW),Code::Io);
            require(QString::number(qulonglong(s.st_dev))==info["device"]&&s.st_uid==::geteuid()&&
                !(s.st_mode&((!legacy||control)?0077:0022)),Code::Permission);
            if(legacy&&control)require(legacyControl(child,S_ISDIR(s.st_mode)));
            if(legacy&&path.empty())require(S_ISDIR(s.st_mode)||name==oldMarker);
            if(S_ISDIR(s.st_mode))stack.push_back(child);
            else {
                require(S_ISREG(s.st_mode)&&s.st_nlink==1,Code::Permission);
                result[child]=scanFile(root/child);
            }
        }
        dir.check();
    }
    return result;
}
QString fingerprint(const Tree& tree){
    QCryptographicHash h(QCryptographicHash::Sha256);
    for(const auto& [n,v]:tree){h.addData(QByteArray::fromStdString(n));h.addData(QByteArrayView("\0",1));h.addData(json(v));}
    return QString::fromLatin1(h.result().toHex());
}
Object load(const fs::path& root,const Tree& t,const fs::path& rel,qsizetype cap=bodyLimit){
    QByteArray bytes;auto it=t.find(rel.native());
    require(it!=t.end()&&scanFile(root/rel,-1,&bytes)==it->second,Code::Conflict);
    return gen::parse(bytes,cap);
}
Object clone(const fs::path& src,const fs::path& dst,const Object& expected){
    Directory parent(dst.parent_path(),false,true);
    const auto name=dst.filename().native();
    if(directory(expected)){
        auto d=parent.exclusiveChild(name);
        require(!::fsync(d.fd())&&!::fsync(parent.fd()),Code::Uncertain);d.check();return identity(d);
    }
    Fd tmp(io::checkedDescriptor(mail::draft_detail::anonymousFile(parent.fd())));
    require(scanFile(src,tmp.value)==expected,Code::Conflict);
    struct stat s{};
    require(!::fsync(tmp.value)&&!::fstat(tmp.value,&s)&&s.st_nlink==0&&(s.st_mode&07777)==0600&&
        s.st_size==expected["bytes"].toInteger(),Code::Io);
    QCryptographicHash hash(QCryptographicHash::Sha256);
    char buf[64*1024];
    for(off_t pos=0;pos<s.st_size;){
        auto count=::pread(tmp.value,buf,sizeof buf,pos);
        if(count<0&&errno==EINTR)continue;
        require(count>0,Code::Io);hash.addData(QByteArrayView(buf,count));pos+=count;
    }
    require(QString::fromLatin1(hash.result().toHex())==expected["sha256"],Code::Conflict);
    parent.check();
    require(!mail::draft_detail::linkFileAt(tmp.value,parent.fd(),name),Code::Conflict);
    require(!::fsync(tmp.value)&&!::fsync(parent.fd()),Code::Uncertain);
    parent.check();const auto info=scanFile(dst);
    require(mail::draft_detail::sameFileAt(parent.fd(),name,tmp.value)&&contents(info)==contents(expected),Code::Uncertain);
    return info;
}
Object pin(const fs::path& file,const Object& data,const QString& id,bool resume){
    if(resume&&present(file)){
        require(record(file)==data,Code::Conflict);gen::syncFile(file);gen::syncDirectory(file.parent_path());
        return gen::fileRef(file,id);
    }
    return gen::appendNew(file,data,id);
}
fs::path idFile(const fs::path& dir,const QString& id){require(uuid4(id));return dir/(str(id)+".json");}
Object readRef(const fs::path& dir,const Object& ref){
    const auto id=uuid(ref["id"]);auto p=idFile(dir,id);
    auto value=record(p);
    require(gen::fileRef(p,id,pageLimit)==ref);
    return value;
}
// A backwards chain keeps the page index bounded as well as the pages themselves.
Object pages(const fs::path& dir,const Object& header,const Array& entries){
    Object ref;Array batch;qsizetype size=0;
    auto flush=[&]{
        auto id=uid();Object obj=header;
        obj["id"]=id;obj["rows"]=batch;obj["previous"]=ref;
        require(json(obj).size()<=pageLimit);
        ref=gen::appendNew(idFile(dir,id),obj,id);
        batch=Array{};size=0;
    };
    for(auto entry:entries){
        const auto bytes=json(entry.toObject()).size()+1;
        if(size+bytes>pageLimit-2048)flush();
        batch.append(entry);size+=bytes;
    }
    flush();return ref;
}
Array readPages(const fs::path& dir,const Object& header,Object ref){
    QSet<QString> ids;std::vector<Array> chunks;
    do{
        auto id=uuid(ref["id"]);require(!ids.contains(id));ids.insert(id);
        auto obj=readRef(dir,ref);require(obj.take("id")==id);
        auto rows=obj.take("rows"),prev=obj.take("previous");
        require(obj==header&&rows.isArray()&&prev.isObject());
        chunks.push_back(rows.toArray());ref=prev.toObject();
    }while(!ref.isEmpty());
    Array result;
    for(auto it=chunks.rbegin();it!=chunks.rend();++it)for(const auto v:*it)result.append(v);
    return result;
}
}

Inventory inventory(const fs::path& root){
    const auto m=markerData(root);const auto d=root/profile,dir=d/"migration";
    auto ready=record(d/"ready.json");
    auto header=ready;
    auto ledger=header.take("ledger").toObject(),index=header.take("inventory").toObject();
    require(header==m&&ledger["stream"]=="catalog");
    auto summary=readRef(dir,index);
    auto rows=summary.take("pages").toObject();
    auto planRef=summary.take("plan").toObject();
    require(summary==m&&planRef["id"]==m["groupId"]);
    auto plan=readRef(dir,planRef);
    for(auto it=m.begin();it!=m.end();++it)require(plan.take(it.key())==it.value());
    auto count=plan.take("count").toInteger(-1);
    auto fingerprintValue=plan.take("digest").toString();
    auto source=plan.take("source").toString();
    auto bytes=plan.take("bytes").toInteger(-1);
    require(plan.isEmpty()&&count>=0&&bytes>=0&&hexKey(fingerprintValue)&&
        (source=="new"||source=="legacy"||source=="backup"));
    Inventory output;output.ready=ready;Tree verified;qint64 size=0;
    for(auto row:readPages(dir,m,rows)){
        auto entry=row.toObject();
        if(entry.contains("path")){
            auto path=entry["path"].toString();auto item=entry["item"].toObject();
            require(entry.size()==2&&entry["path"].isString()&&entry["item"].isObject());
            require(verified.emplace(str(path),item).second);
            if(!directory(item)){
                auto length=item["bytes"].toInteger(-1);
                require(length>=0&&length<=bytes-size);size+=length;
            }
            continue;
        }
        auto key=entry["key"].toString();
        require(hexKey(key)||uuid4(key));
        if(entry.contains("rule")){
            auto rule=entry["rule"].toObject();
            auto id=rule["id"].toString();require(entry.size()==2&&oldId(id));
            require(output.rules[key].emplace(id,rule).second);
        }else{
            auto ref=entry["origin"].toObject();
            require(entry.size()==3&&ref["stream"]=="box/"+key&&entry["name"].isString());
            auto owner=entry["name"].toString();
            require(hexKey(key)?(catalog::validName(str(owner))&&catalog::key(str(owner))==key):owner==key);
            require(output.origins.emplace(key,ref).second);
            output.owners.emplace(key,owner);
        }
    }
    for(const auto& [key,_]:output.rules)require(output.origins.contains(key));
    require(qint64(verified.size())==count&&bytes==size&&fingerprintValue==fingerprint(verified));
    require(record(d/"ready.json")==ready&&markerData(root)==m,Code::Conflict);
    return output;
}

Format detect(const fs::path& root){
    try{
        require(root.is_absolute()&&root.has_filename());
        Directory parent(root.parent_path());
        if(!present(root))return Format::Missing;
        Directory directory(root);
        const bool old=present(root/oldMarker),fresh=present(root/marker);
        if(old&&fresh)return Format::Blocked;
        if(old)return directory.read(oldMarker)==QByteArray("mailfiles-v1\n")?Format::Legacy:Format::Blocked;
        if(!fresh)return names(directory).empty()?Format::Empty:Format::Blocked;
        markerData(root);
        if(!present(root/profile/"ready.json"))return Format::Preparing;
        inventory(root);
        return Format::Ready;
    }catch(const Error& e){if(e.code==Code::Resource||e.code==Code::Busy)throw;return Format::Blocked;}
    catch(...){return Format::Blocked;}
}

namespace {
struct Box {
    QString key,owner;
    bool managed=false;
    Object folders,state,book;
    std::map<QString,Object> history;
    QMap<QString,QString> messages,physical;
};
struct Backup {
    Tree previous;
    std::map<QString,Object> values;
};
fs::path account(const fs::path& root,const Box& b){
    return b.managed?root/profile/"accounts"/str(b.key):root/str(b.owner);
}
Object projection(const Directory& d){
    const auto path=d.path();auto m=markerData(path);
    return {{"format",2},{"profileId",m["profileId"]},{"groupId",m["groupId"]},{"kind","backup"}};
}
Backup backupIndex(const fs::path& base,const Tree& image){
    auto head=record(base/archive);
    auto pagesRef=head.take("pages").toObject();
    require(head==projection(Directory(base/"mail",false,true)));
    Backup result;
    for(auto row:readPages(base/"index",head,pagesRef)){
        auto o=row.toObject();require(o.size()==2);
        if(o.contains("path")){
            auto n=str(o["path"].toString());const auto it=image.find(n);
            auto item=o["item"].toObject();
            require(it!=image.end()&&contents(it->second)==contents(item));
            require(result.previous.emplace(n,item).second);
        }else{
            auto s=o["stream"].toString();auto v=o["values"].toObject();
            require(!s.isEmpty()&&result.values.emplace(s,v).second);
        }
    }
    require(result.previous.size()==image.size());
    return result;
}
Object archived(const fs::path& root,const Tree& image,const Backup& index,const fs::path& series,const Object& ref){
    if(ref.isEmpty())return {};
    auto id=ref["id"].toString();require(oldId(id));
    auto rel=series/"objects"/(str(id)+".json");
    const auto it=index.previous.find(rel.native());
    require(it!=index.previous.end());
    const auto& item=it->second;
    require(ref.size()==4&&item["bytes"]==ref["bytes"]&&item["sha256"]==ref["sha256"]&&item["inode"]==ref["ino"]);
    return load(root,image,rel);
}
void messages(const fs::path& root,Box& box,Plan& out){
    auto a=account(root,box);
    std::vector<mail::Folder> folders;
    if(box.managed)folders.push_back({a,a/"drafts"});
    else for(const auto& n:mail::topNames)if(mail::realDir(a/n))mail::collect(a,a/n,folders,1);
    for(const auto& f:folders){
        auto folder=box.managed?QString("草稿"):text(f.path.lexically_relative(a).native());
        ++out.folders;
        for(const auto& file:mail::children(f.path,false)){
            auto name=file.filename().native();
            auto source=folder+"/"+text(name);
            auto ext=mail::native_detail::lower(file.extension().native());
            std::vector<mail::Message> records;
            if(folder=="草稿"&&name.starts_with("draft-")&&ext==".eml"){
                const auto bytes=mail::draft_detail::readFile(file,20*mail::draft_detail::MiB);
                auto m=mail::draft_detail::parse(bytes);
                m.digest=str(digest(QByteArrayView(bytes.data(),qsizetype(bytes.size()))));
                records.push_back(std::move(m));++out.drafts;
            }else if(!box.managed&&ext==".txt"){
                records=mail::readTagged(a,file,[](mail::Message& m,std::string_view bytes){
                    m.digest=str(digest(QByteArrayView(bytes.data(),qsizetype(bytes.size()))));
                });
            }else{require(!box.managed);continue;}
            QHash<QString,int> occurrences;
            for(const auto& m:records){
                require(!m.missing);
                const auto sha=text(m.digest);
                auto key=digest(source.toUtf8()+'\0'+sha.toUtf8()+":"+QByteArray::number(occurrences[sha]++));
                require(!box.messages.contains(key));box.messages[key]=source;
                ++out.messages;out.attachments+=m.attachments.size();out.html+=m.html.size();
            }
        }
    }
}
void validateState(const Box& b,const Object& dirs,Plan& p){
    auto state=b.state;if(state.isEmpty())return;
    require(state.take("format")==1&&state.take("owner")==b.owner&&oldId(state.take("version").toString()));
    auto items=state.take("items");require(items.isObject());++p.states;
    auto valid=[&](const Object& table,bool before){
        for(auto it=table.begin();it!=table.end();++it){
            if(before&&it.value().isNull())continue;
            auto row=it.value().toObject();auto origin=row["origin"].toString();
            require((it.key()==origin||oldId(it.key()))&&b.messages.contains(origin)&&
                b.messages[origin]==row["source"].toString()&&dirs.contains(row["folder"].toString()));
        }
    };
    valid(items.toObject(),false);
    if(state.contains("undo")){
        ++p.undos;
        auto undo=state.take("undo").toObject();
        auto before=undo["before"].toObject(),after=undo["after"].toObject();
        auto rules=undo["rules"].toString();
        require(undo.size()==4&&oldId(undo["run"].toString())&&undo["rules"].isString()&&
            (rules.isEmpty()||b.history.contains(rules))&&!after.isEmpty()&&before.keys()==after.keys()&&before!=after);
        valid(before,true);valid(after,false);
        for(auto it=after.begin();it!=after.end();++it)require(items.toObject().value(it.key())==it.value());
    }
    if(state.contains("seen")){
        auto seen=state.take("seen");require(seen.isObject());
        for(auto id:seen.toObject())require(oldId(id.toString()));
    }
    require(state.isEmpty());
}
void validate(Box& b,Plan& p,const Tree& original){
    Object dirs;
    if(b.managed){
        for(const auto& n:mail::topNames)if(n!="User")dirs[text(n)]="managed:"+b.owner+":"+text(n);
    }else{
        auto prefix=str(b.owner)+"/";
        for(const auto& [name,item]:original){
            if(!directory(item)||!name.starts_with(prefix))continue;
            auto rel=name.substr(prefix.size()),top=rel.substr(0,rel.find('/'));
            if(std::find(mail::topNames.begin(),mail::topNames.end(),top)==mail::topNames.end())continue;
            dirs[text(rel)]=stamp(item);b.physical[text(rel)]=stamp(item);
        }
    }
    QSet<QString> ids;
    for(auto it=b.folders.begin();it!=b.folders.end();++it){
        auto n=it.key();auto id=it.value().toString();
        require(n.contains('/')&&!dirs.contains(n)&&dirs.contains(n.section('/',0,-2))&&
            n.count('/')<64&&n.toUtf8().size()<=4095&&mail::native_detail::safePart(str(n.section('/',-1)))&&
            oldId(id)&&!ids.contains(id));
        dirs[n]=id;ids.insert(id);++p.folders;
    }
    validateState(b,dirs,p);
    const auto& book=b.book;if(book.isEmpty())return;
    Object bindings;QSet<QString> rules;
    for(auto v:book["rules"].toArray()){
        auto rule=v.toObject();auto id=rule["id"].toString();
        require(!id.isEmpty()&&!rules.contains(id));rules.insert(id);
        if(rule["excluded"].toBool()||!rule["error"].toString().isEmpty())continue;
        require(gg::validate(rule,dirs.keys()).isEmpty());
        for(auto value:rule["actions"].toArray()){
            auto action=value.toObject();
            if(action["type"]=="move"||action["type"]=="copy"){
                auto name=action["value"].toString();require(dirs.contains(name));bindings[name]=dirs[name];
            }
        }
    }
    require(book["bindings"]==bindings);
}
void readBox(Box& b,Plan& p,const fs::path& source,const Tree& t,const Backup& archiveIndex){
    auto base=profile/"accounts"/str(b.key);QString version;
    auto archivedSeries=base/"meta";
    if(p.restore){
        auto it=archiveIndex.values.find("box/"+b.key);require(it!=archiveIndex.values.end());
        auto values=it->second;require(values.size()==3);
        auto body=[&](const char* name){
            require(values[name].isNull()||values[name].isObject());
            return archived(source,t,archiveIndex,archivedSeries,values[name].toObject());
        };
        b.folders=body("folders");b.state=body("state");version=body("rules")["version"].toString();
    }else{
        if(t.contains((base/"folders.json").native()))b.folders=load(source,t,base/"folders.json");
        if(t.contains((base/"state.json").native())){
            b.state=load(source,t,base/"state.json");require(!b.state.isEmpty());
        }
        if(t.contains((base/"rules/current.json").native())){
            auto current=load(source,t,base/"rules/current.json");
            version=current["version"].toString();require(current.size()==1&&!version.isEmpty());
        }
    }
    while(!version.isEmpty()){
        // Reserve one further version for rebinding with automatic actions suspended.
        require(oldId(version)&&!b.history.contains(version)&&b.history.size()<9999);
        Object data;
        if(p.restore){
            auto it=archiveIndex.values.find("rule/"+b.key+"/"+version);
            require(it!=archiveIndex.values.end());data=archived(source,t,archiveIndex,archivedSeries,it->second);
        }else data=load(source,t,base/"rules"/str(version)/"rules.json");
        require(data["version"]==version&&data["format"]==1&&data["owner"]==b.owner&&
            data["rules"].isArray()&&data["previous"].isString()&&data["bindings"].isObject());
        if(b.history.empty())b.book=data;
        b.history.emplace(version,data);++p.rules;
        version=data["previous"].toString();
    }
    messages(source,b,p);validate(b,p,p.restore?archiveIndex.previous:t);
}
}

struct Evidence {
    fs::path source,target,config,data;
    Tree original,outputs,copy;
    std::map<QString,Box> boxes;
    Object manifest,marker,plan,parent,device;
    QString installation;
    bool resume=false,restore=false;
};

namespace {
bool overlaps(const fs::path& a,const fs::path& b){
    auto i=a.begin(),j=b.begin();
    while(i!=a.end()&&j!=b.end()&&*i==*j){++i;++j;}
    return i==a.end()||j==b.end();
}
void separated(const fs::path& a,const fs::path& b){
    require(a.is_absolute()&&a.has_filename()&&b.is_absolute()&&b.has_filename()&&!overlaps(a,b));
    for(const auto& path:{a,b})for(const auto& part:path.relative_path())require(mail::native_detail::safePart(part.native()));
    for(const auto& [one,other]:{std::pair(a,b),std::pair(b,a)}){
        if(!present(one))continue;
        const auto id=Directory(one).identity();
        for(auto path=other;path.has_filename();path=path.parent_path())
            if(present(path))require(Directory(path).identity()!=id);
    }
}
Object localProof(const Evidence& e,const Directory& root,const Object& planRef,const QString& i){
    auto o=e.marker;o["installationId"]=i;o["root"]=identity(root);o["plan"]=planRef;
    o["marker"]=gen::fileRef(root.path()/marker,uuid(o["profileId"]));
    return o;
}
std::unique_ptr<io::ReadLock> guardSource(const Evidence& e){
    if(e.source.empty()||e.restore||!present(e.source/profile/"write.lock"))return {};
    return std::make_unique<io::ReadLock>(Directory(e.source/profile,false,true));
}
void checkSource(const Evidence& e){
    if(!e.source.empty())require(walk(e.data,!e.restore)==e.original,Code::Reconfirm);
}
void collectAccounts(Plan& p,Evidence& e){
    auto& t=e.original;Backup index;
    if(p.restore){
        index=backupIndex(p.source,t);
        require(!index.values.contains("unresolved"),Code::Conflict);
        auto it=index.values.find("catalog");require(it!=index.values.end());
        e.manifest=archived(e.data,t,index,profile/"catalog",it->second["manifest"].toObject());
        require(e.manifest["profileId"]==markerData(e.data)["profileId"]);
    }else if(t.contains((profile/"manifest.json").native())){
        e.manifest=load(e.data,t,profile/"manifest.json",4*pageLimit);
        require(!e.manifest.isEmpty());
    }
    if(e.manifest.isEmpty())e.manifest={{"format",1},{"revision",1},{"mailboxes",Array{}},{"profileId",p.profileId}};
    else require(e.manifest["profileId"]!=p.profileId);
    const auto registered=catalog::decode(e.data,e.manifest);
    e.manifest["profileId"]=p.profileId;
    catalog::decode(e.target,e.manifest);
    QSet<QString> distinct;
    auto add=[&](const QString& owner,bool managed){
        auto norm=owner.normalized(QString::NormalizationForm_KC).toCaseFolded();
        require(!distinct.contains(norm)&&catalog::validName(str(owner)));
        distinct.insert(norm);p.accounts.append(owner);
        Box b;b.managed=managed;b.owner=owner;b.key=managed?owner:catalog::key(str(owner));
        auto key=b.key;require(e.boxes.emplace(key,std::move(b)).second);
    };
    if(p.source.empty()){
        add("Local",false);
        e.copy["Local"]={};
        for(const auto& n:mail::topNames)if(n!="User"){e.copy["Local/"+n]={};++p.folders;}
        return;
    }
    for(const auto& [n,item]:t){
        if(!n.empty()&&n.find('/')==std::string::npos&&n!=".ggmail"&&n!=marker&&n!=oldMarker){
            require(directory(item));add(text(n),false);
        }
        if(!n.empty()&&n!=oldMarker&&n!=marker&&n!=".ggmail"&&!n.starts_with(".ggmail/"))e.copy[n]=item;
    }
    for(const auto& m:registered){
        if(!m.managed()){
            require(e.boxes.contains(catalog::key(*m.legacyName))&&!distinct.contains(m.accountId));continue;
        }
        add(m.accountId,true);
        auto drafts=(profile/"accounts"/str(m.accountId)/"drafts").native();
        require(t.contains(drafts)&&directory(t.at(drafts)));
        for(const auto& [n,item]:t)if(n==drafts||n.starts_with(drafts+"/")){
            if(n!=drafts)require(!directory(item));
            e.copy[n]=item;
        }
    }
    if(!p.restore){
        const auto prefix=(profile/"accounts").native()+"/";
        for(const auto& [n,item]:t)if(n.starts_with(prefix)){
            auto rest=n.substr(prefix.size());
            auto key=text(rest.substr(0,rest.find('/')));
            require(e.boxes.contains(key));
            auto name=text(rest).section('/',1);
            if(name=="drafts"||name.startsWith("drafts/"))require(e.boxes.at(key).managed);
            if(name.startsWith("rules/")&&name.endsWith("/rules.json")){
                require(oldId(name.section('/',1,1)));
            }
        }
    }
    for(auto& [key,b]:e.boxes)readBox(b,p,e.data,t,index);
    if(!p.restore){
        const auto base=(profile/"accounts").native()+"/";
        for(const auto& [n,item]:t)if(n.starts_with(base)&&n.ends_with("/rules.json")){
            const auto path=text(n.substr(base.size()));
            const auto& history=e.boxes.at(path.section('/',0,0)).history;
            if(!history.contains(path.section('/',2,2)))++p.excluded;
        }
    }
}
}
Plan plan(const fs::path& source,const fs::path& target,const fs::path& config){
    separated(target,config);
    if(!source.empty()){separated(source,target);separated(source,config);}
    Plan p;auto ev=std::make_shared<Evidence>();auto& e=*ev;
    p.source=e.source=source;p.target=e.target=target;p.config=e.config=config;
    Directory parent(target.parent_path());e.parent=identity(parent);
    auto kind=detect(target);
    require(kind==Format::Empty||kind==Format::Missing||kind==Format::Preparing,Code::Conflict);
    p.resume=e.resume=kind==Format::Preparing;
    if(kind!=Format::Missing)e.outputs=walk(target);
    e.marker=p.resume?markerData(target):Object{{"format",2},{"profileId",uid()},{"groupId",uid()}};
    p.profileId=uuid(e.marker["profileId"]);p.groupId=uuid(e.marker["groupId"]);
    require(p.profileId!=p.groupId);
    if(present(config)){
        e.device=identity(Directory(config,false,true));e.installation=deviceId(config);
    }else require(!p.resume,Code::Reconfirm);
    if(!source.empty()){
        p.restore=e.restore=present(source/archive);
        if(!p.restore)require(detect(source)==Format::Legacy);
        else require(!present(source/oldMarker)&&!present(source/marker));
        e.data=p.restore?source/"mail":source;
    }
    auto lock=guardSource(e);
    if(!source.empty())e.original=walk(e.data,!p.restore);
    collectAccounts(p,e);
    for(const auto& [n,item]:e.original)if(!directory(item)){
        ++p.files;const auto bytes=item["bytes"].toInteger();
        require(bytes>=0&&p.bytes<=quint64(std::numeric_limits<qint64>::max()-bytes));
        p.bytes+=bytes;
    }
    e.plan=e.marker;
    e.plan["source"]=source.empty()?"new":p.restore?"backup":"legacy";
    e.plan["digest"]=fingerprint(e.original);
    e.plan["count"]=qint64(e.original.size());e.plan["bytes"]=qint64(p.bytes);
    if(p.resume){
        auto planPath=idFile(target/profile/"migration",p.groupId);
        require(record(planPath)==e.plan,Code::Reconfirm);
        const auto proof=localProof(e,Directory(target),gen::fileRef(planPath,p.groupId),e.installation);
        require(record(config/"profiles"/str(p.profileId)/"migration.json")==proof,Code::Reconfirm);
    }
    const auto available=fs::space(target.parent_path()).available;
    require(available>=p.bytes,Code::Resource);
    checkSource(e);if(lock)lock->check();
    parent.check();p.evidence=std::move(ev);return p;
}

namespace {
Directory destination(const fs::path& path,const Tree& observed){
    Directory parent(path.parent_path());
    if(observed.empty())return parent.exclusiveChild(path.filename().native());
    require(walk(path)==observed,Code::Reconfirm);
    return parent.child(path.filename().native());
}
void verifyCopies(const Evidence& e,const Tree& received){
    auto now=walk(e.target);
    for(const auto& [n,item]:received)require(now.contains(n)&&now.at(n)==item,Code::Reconfirm);
    for(const auto& [n,item]:now){
        if(n.empty()||n==marker||n==".ggmail")continue;
        if(!n.starts_with(".ggmail/")||n.find("/drafts/")!=std::string::npos)
            require(received.contains(n),Code::Conflict);
    }
    for(const auto& [key,b]:e.boxes){
        Box confirmed=b;confirmed.messages.clear();Plan counts;
        messages(e.target,confirmed,counts);require(confirmed.messages==b.messages,Code::Conflict);
    }
}
Tree copyData(const Evidence& e,const Directory& y,const Checkpoint& hook){
    auto accounts=Directory(e.target/profile,false,true).child("accounts",true);
    auto receipts=y.child("copies",true);
    Tree received;
    auto copy=[&](const std::string& n,const Object& item){
        const auto path=e.target/n;
        const auto proof=receipts.path()/(str(digest(QByteArray::fromStdString(n)))+".json");
        Object actual;
        if(present(path)){
            require(e.resume&&present(proof),Code::Conflict);
            actual=directory(item)?identity(Directory(path,false,true)):scanFile(path);
            require(contents(actual)==contents(item),Code::Conflict);
            if(!directory(item))gen::syncFile(path);
            gen::syncDirectory(path.parent_path());
        }else{
            require(!present(proof),Code::Reconfirm);
            actual=clone(e.data/n,path,item);
        }
        auto r=e.marker;r["path"]=text(n);r["item"]=actual;
        pin(proof,r,uuid(e.marker["groupId"]),e.resume);
        received[n]=actual;
        step(hook,"after-copy-item");
    };
    for(const auto& [k,b]:e.boxes)copy((profile/"accounts"/str(k)).native(),{});
    for(const auto& [n,item]:e.copy)copy(n,item);
    require(names(accounts).size()==e.boxes.size());
    accounts.check();receipts.check();verifyCopies(e,received);return received;
}
Object rebound(const Box& box,const Tree& received,QStringList& summary){
    auto book=box.book;if(book.isEmpty())return {};
    auto mapping=book["bindings"].toObject();
    for(auto it=mapping.begin();it!=mapping.end();++it)if(box.physical.contains(it.key())){
        const auto path=str(box.owner+"/"+it.key());
        require(received.contains(path)&&directory(received.at(path)));
        const auto target=stamp(received.at(path));
        summary.append(box.owner+"/"+it.key()+"  "+it.value().toString()+" → "+target);
        it.value()=target;
    }
    book["bindings"]=mapping;book["autoIn"]=false;book["autoOut"]=false;
    book["previous"]=book["version"].toString();book.remove("version");
    return book;
}
gen::Stream stream(const fs::path& root,const fs::path& y,const QString& p,const QString& i,const QString& name){
    auto base=root/profile;
    if(name=="catalog")base/="catalog";
    else base=base/"accounts"/str(name.section('/',1))/"meta";
    return {base,y.empty()?fs::path{}:y/"checks",p,i,name};
}
Object makeBox(const Box& box,Object current,const Plan& p,const Directory& y,const QString& i,
              const std::function<void()>& check,const Checkpoint& hook,Array& rows){
    auto s=stream(p.target,y.path(),p.profileId,i,"box/"+box.key);
    auto before=gen::inspect(s,true);
    if(!current.isEmpty())current["version"]=before.empty()?uid():gen::body(s,before,"rules")["version"].toString();
    if(before.empty()){
        require(!present(s.path),Code::Conflict);
        gen::Change change;change.groupId=p.groupId;change.id=uid();
        change.evidence={{"root",identity(Directory(p.target))},{"base",identity(Directory(s.path.parent_path()))}};
        if(!box.folders.isEmpty())change.objects["folders"]=box.folders;
        if(!box.state.isEmpty())change.objects["state"]=box.state;
        if(!current.isEmpty())change.objects["rules"]=current;
        change.validate=check;change.checkpoint=hook;
        before=gen::commit(s,before,change);
    }else require(p.resume,Code::Conflict);
    auto result=gen::inspect(s,true);
    require(result.commits.size()==1&&result.head()["kind"]=="init"&&result.head()["groupId"]==p.groupId&&
        gen::body(s,result,"folders")==box.folders&&gen::body(s,result,"state")==box.state&&
        gen::body(s,result,"rules")==current,Code::Reconfirm);
    auto ref=result.ref(true);
    rows.append(Object{{"key",box.key},{"name",box.owner},{"origin",ref}});
    for(const auto& [id,data]:box.history){
        auto file=s.path/"objects"/(str(id)+".json");
        Object obj;
        if(p.resume&&present(file)){obj=gen::fileRef(file,id);gen::syncFile(file);}
        else obj=gen::appendNew(file,data,id,hook);
        require(gen::readObject(s,obj)==data,Code::Conflict);
        rows.append(Object{{"key",box.key},{"rule",obj}});
    }
    return ref;
}
void syncParents(const fs::path& path,const fs::path& last){
    for(auto d=path;;d=d.parent_path()){
        gen::syncDirectory(d);if(d==last)break;require(d.has_filename());
    }
}
}

void execute(const Plan& p,Checkpoint hook){
    require(bool(p.evidence));const auto& e=*p.evidence;
    require(p.source==e.source&&p.target==e.target&&p.config==e.config&&p.profileId==e.marker["profileId"]&&
        p.groupId==e.marker["groupId"]&&p.resume==e.resume&&p.restore==e.restore,Code::Reconfirm);
    auto sourceLock=guardSource(e);checkSource(e);
    Directory parent(p.target.parent_path());
    require(identity(parent)==e.parent,Code::Reconfirm);
    auto root=destination(p.target,e.outputs);
    require(gen::space(p.target,quint64(e.plan["bytes"].toInteger()),0)!=gen::Capacity::Stop,Code::Resource);
    if(e.device.isEmpty())require(!present(p.config),Code::Reconfirm);
    else require(identity(Directory(p.config,false,true))==e.device&&deviceId(p.config)==e.installation,Code::Reconfirm);
    if(!p.resume){
        step(hook,"before-marker");root.check();require(names(root).empty(),Code::Conflict);
        gen::appendNew(p.target/marker,e.marker,p.profileId);
        step(hook,"after-marker");root.check();require(names(root)==std::vector<std::string>{marker},Code::Conflict);
    }
    require(markerData(p.target)==e.marker&& !present(p.target/profile/"ready.json"),Code::Conflict);
    auto makeChild=[&](const Directory& d,const char* name){return p.resume?d.child(name):d.exclusiveChild(name);};
    auto d=makeChild(makeChild(makeChild(root,".ggmail"),"profiles"),"default");
    auto dir=makeChild(d,"migration");
    const auto planRef=pin(idFile(dir.path(),p.groupId),e.plan,p.groupId,p.resume);
    auto dl=std::make_unique<io::WriteLock>(d);
    prepareDevice(p.config,hook);
    Directory x(p.config,false,true);auto xl=std::make_unique<io::WriteLock>(x);
    const auto i=deviceId(p.config);
    require(e.installation.isEmpty()||(i==e.installation&&identity(x)==e.device),Code::Reconfirm);
    auto y=makeChild(x.child("profiles",true),str(p.profileId).c_str());
    const auto proof=localProof(e,root,planRef,i);
    pin(y.path()/"migration.json",proof,p.groupId,p.resume);
    auto check=[&]{
        parent.check();root.check();dir.check();d.check();x.check();y.check();dl->check();xl->check();
        if(sourceLock)sourceLock->check();
        require(markerData(p.target)==e.marker&&deviceId(p.config)==i&&
            gen::fileRef(p.target/marker,p.profileId)==proof["marker"]&&
            !present(d.path()/"ready.json"),Code::Reconfirm);
    };
    step(hook,"after-plan");check();
    const auto copied=copyData(e,y,hook);check();step(hook,"after-copy");
    QStringList comparison;std::map<QString,Object> reboundBooks;
    for(const auto& [k,b]:e.boxes)reboundBooks[k]=rebound(b,copied,comparison);
    if(!comparison.isEmpty()){
        xl.reset();dl.reset();sourceLock.reset();
        require(p.confirmBindings&&p.confirmBindings(comparison),Code::Reconfirm);
        sourceLock=guardSource(e);
        dl=std::make_unique<io::WriteLock>(d);xl=std::make_unique<io::WriteLock>(x);
        check();verifyCopies(e,copied);
    }
    checkSource(e);check();
    Array rows;
    for(const auto& [n,item]:e.original)rows.append(Object{{"path",text(n)},{"item",item}});
    std::map<QString,Object> origins;
    auto initialize=[&](bool managed){
        auto boxes=y.child("boxes",true);
        for(const auto& [key,b]:e.boxes)if(b.managed==managed){
            auto file=boxes.path()/(str(key)+".json");
            if(present(file))require(p.resume&&present(account(p.target,b).parent_path())&&
                present(d.path()/"accounts"/str(key)/"meta"),Code::Reconfirm);
            auto receipt=e.marker;receipt["key"]=key;receipt["installationId"]=i;
            receipt["base"]=identity(Directory(d.path()/"accounts"/str(key),false,true));
            pin(file,receipt,p.groupId,p.resume);
            check();
            origins[key]=makeBox(b,reboundBooks.at(key),p,y,i,check,hook,rows);
            step(hook,managed?"after-managed-box":"after-legacy-box");
        }
    };
    initialize(false);
    const auto ledger=initializeCatalog(p.target,p.config,e.manifest,p.groupId,origins,[&]{initialize(true);},hook);
    check();step(hook,"after-catalog");
    const auto planPath=idFile(dir.path(),p.groupId);
    Object summary=e.marker;summary["plan"]=planRef;
    summary["pages"]=pages(dir.path(),e.marker,rows);
    auto index=uid();
    auto ready=e.marker;ready["ledger"]=ledger;
    ready["inventory"]=gen::appendNew(idFile(dir.path(),index),summary,index);
    auto verify=[&]{
        checkSource(e);verifyCopies(e,copied);
        require(record(planPath)==e.plan&&gen::fileRef(planPath,p.groupId)==planRef&&
            record(y.path()/"migration.json")==proof&&deviceId(p.config)==i,Code::Conflict);
        require(readRef(dir.path(),ready["inventory"].toObject())==summary&&
            readPages(dir.path(),e.marker,summary["pages"].toObject())==rows,Code::Conflict);
        for(const auto& [key,ref]:origins){
            auto s=stream(p.target,y.path(),p.profileId,i,"box/"+key);
            require(gen::inspect(s,true).ref(true)==ref,Code::Conflict);
        }
        auto l=stream(p.target,y.path(),p.profileId,i,"catalog");
        require(gen::inspect(l,true).ref(true)==ledger,Code::Conflict);
        dl->check();xl->check();root.check();x.check();d.check();y.check();
    };
    step(hook,"before-ready");check();verify();
    gen::appendNew(d.path()/"ready.json",ready,p.groupId,[&](const char* phase){
        if(std::string_view(phase)=="before-object-link"){check();verify();}
        if(std::string_view(phase)=="after-object-link")step(hook,"after-ready-link");
    });
    try{
        step(hook,"after-ready-sync");
        gen::syncFile(d.path()/"ready.json");gen::syncFile(x.path()/"ready.json");
        gen::syncFile(x.path()/"installation.json");gen::syncFile(p.target/marker);
        syncParents(dir.path(),p.target);syncParents(y.path(),x.path());
        require(!::fsync(parent.fd()),Code::Uncertain);parent.check();
        verify();
        auto selected=inventory(p.target);
        require(selected.ready==ready&&selected.origins==origins&&markerData(p.target)==e.marker,Code::Uncertain);
        catalog::Session opened(p.target,p.config,true);
        opened.readDevice(true);
        for(const auto& box:opened.boxes)opened.evidence(box,true);
    }catch(...){throw Error(Code::Uncertain);}
}
void create(const fs::path& target,const fs::path& config){execute(plan({},target,config));}

void verifyReady(const fs::path& root,const fs::path& config){
    separated(root,config);
    Directory mail(root,false,true),data(root/profile,false,true),settings(config,false,true);
    const auto d=data.path();
    const auto dl=scanFile(d/"write.lock"),xl=scanFile(config/"write.lock");
    io::WriteLock dataLock(data),settingsLock(settings);
    require(scanFile(d/"write.lock")==dl&&scanFile(config/"write.lock")==xl,Code::Reconfirm);
    const auto before=inventory(root);
    const auto p=uuid(before.ready["profileId"]);
    const auto dir=d/"migration";
    for(const auto& file:{root/marker,d/"ready.json",config/"installation.json",config/"ready.json"})
        gen::syncFile(file);
    for(const auto& name:names(Directory(dir,false,true)))gen::syncFile(dir/name);
    syncParents(dir,root);
    catalog::Session session(root,config,true);session.readDevice(true);
    syncParents(session.y,config);
    for(const auto& [key,name]:before.owners){
        const auto selected=std::find_if(session.boxes.begin(),session.boxes.end(),[&](const auto& box){
            return box.base.filename()==str(key);
        });
        if(selected==session.boxes.end()){
            require(hexKey(key));
            session.evidence(catalog::mailbox(root,p,{},str(name)),true);
        }else session.evidence(*selected,true);
        const auto s=session.stream("box/"+key);
        const auto b=gen::inspect(s,true);
        require(!b.head().isEmpty());
        validateRuleRestores(root,name,s,b);
        if(auto it=before.rules.find(key);it!=before.rules.end())for(auto& [version,ref]:it->second){
            gen::syncFile(s.path/"objects"/(str(version)+".json"));
            auto rule=gen::readObject(s,ref);
            require(rule["owner"]==name&&rule["version"]==version);
        }
    }
    settingsLock.check();dataLock.check();mail.check();data.check();settings.check();
    require(inventory(root).ready==before.ready&&deviceId(config)==session.installation,Code::Reconfirm);
}

void backup(const fs::path& source,const fs::path& target,Checkpoint hook){
    separated(source,target);
    Directory src(source,false,true);
    io::ReadLock lock(Directory(source/profile,false,true));
    auto head=projection(src);
    auto kind=detect(target);require(kind==Format::Empty||kind==Format::Missing,Code::Conflict);
    const auto before=walk(source);
    Tree empty;if(kind==Format::Empty)empty=walk(target);
    auto dest=destination(target,empty);
    auto mail=dest.exclusiveChild("mail"),index=dest.exclusiveChild("index");
    Array rows;
    const auto p=uuid(head["profileId"]);
    for(const auto& [n,info]:before){
        src.check();dest.check();mail.check();lock.check();
        if(!n.empty())clone(source/n,mail.path()/n,info);
        rows.append(Object{{"path",text(n)},{"item",info}});
    }
    // Unresolved series are still copied in full. They cannot be selected for restore.
    auto current=[&](const QString& name){
        auto s=stream(source,{},p,{},name);
        auto snapshot=gen::inspect(s);auto values=snapshot.values();
        rows.append(Object{{"stream",name},{"values",values}});
        return snapshot;
    };
    try{
        auto imported=inventory(source);
        current("catalog");
        for(const auto& key:names(Directory(source/profile/"accounts",false,true))){
            auto k=text(key);require(uuid4(k)||hexKey(k));
            auto b=current("box/"+k);
            validateRuleRestores(source,imported.owners.contains(k)?imported.owners.at(k):k,
                                 stream(source,{},p,{},"box/"+k),b);
            auto rules=imported.rules[k];
            for(const auto& commit:b.commits){
                auto r=commit["values"].toObject()["rules"].toObject();
                if(!r.isEmpty())rules[r["id"].toString()]=r;
            }
            for(const auto& [v,r]:rules)rows.append(Object{{"stream","rule/"+k+"/"+v},{"values",r}});
        }
    }catch(const Error& error){
        if(error.code==Code::Resource||error.code==Code::Io||error.code==Code::Busy)throw;
        rows.append(Object{{"stream","unresolved"},{"values",Object{{"blocked",true}}}});
    }
    auto summary=head;
    summary["pages"]=pages(index.path(),head,rows);
    step(hook,"before-backup-ready");
    require(walk(source)==before,Code::Reconfirm);
    auto copy=walk(mail.path());require(copy.size()==before.size(),Code::Conflict);
    for(const auto& [n,info]:before)require(copy.contains(n)&&contents(copy.at(n))==contents(info),Code::Conflict);
    src.check();dest.check();mail.check();index.check();lock.check();
    gen::appendNew(target/archive,summary,uid());
    require(backupIndex(target,copy).previous==before,Code::Uncertain);
}
}
