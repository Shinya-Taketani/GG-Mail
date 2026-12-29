#include "registry_io.hpp"
#include "generation_store.hpp"
#include <map>
#include "draft.hpp"
#include "native.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <QUuid>
#include <cmath>
#include <cstring>
#include <sys/file.h>

namespace gg::registry {
bool uuid4(const QString& s) {
    const auto id=QUuid(s);
    return s.size()==36 && id.toString(QUuid::WithoutBraces)==s &&
        id.version()==QUuid::Random && id.variant()==QUuid::DCE;
}
QString newId() {
    if(const auto injected=mail::runtime::injectedId())return QString::fromStdString(*injected);
    return QUuid::createUuid().toString(QUuid::WithoutBraces);
}

QJsonObject strictObject(const QByteArray& bytes) {
    return generation::parse(bytes,4*1024*1024);
}
}
namespace gg::generation {
using namespace registry;
Object parse(const QByteArray& bytes,qsizetype limit) {
    require(!bytes.isEmpty() && bytes.size()<=limit && !bytes.startsWith("\xef\xbb\xbf"));
    try { mail::draft_detail::checkUtf8({bytes.constData(),std::size_t(bytes.size())},false); }
    catch(...) { throw Error(Code::Invalid); }
    // Validate decoded keys before constructing the document's JSON objects.
    struct Parser {
        const QByteArray& b; qsizetype i=0;
        void ws(){while(i<b.size() && (b[i]==' '||b[i]=='\t'||b[i]=='\r'||b[i]=='\n'))++i;}
        bool take(char c){if(i<b.size()&&b[i]==c){++i;return true;}return false;}
        void need(char c){require(take(c));}
        unsigned hex(){unsigned n=0;for(int j=0;j<4;++j){require(i<b.size());char c=b[i++];
            int d=c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;
            require(d>=0);n=n*16+unsigned(d);}return n;}
        QString string(){
            need('"');QString out;auto start=i;
            while(i<b.size()){
                auto c=static_cast<unsigned char>(b[i++]);
                if(c=='"'){out+=QString::fromUtf8(b.constData()+start,i-start-1);return out;}
                require(c>=32);
                if(c!='\\')continue;
                out+=QString::fromUtf8(b.constData()+start,i-start-1);require(i<b.size());
                const auto e=b[i++];
                switch(e){
                case '"':out+='"';break;case '\\':out+='\\';break;case '/':out+='/';break;
                case 'b':out+='\b';break;case 'f':out+='\f';break;case 'n':out+='\n';break;
                case 'r':out+='\r';break;case 't':out+='\t';break;
                case 'u':{auto a=hex();
                    if(a>=0xd800&&a<=0xdbff){need('\\');need('u');auto z=hex();require(z>=0xdc00&&z<=0xdfff);out+=QChar(ushort(a));out+=QChar(ushort(z));}
                    else {require(a<0xdc00||a>0xdfff);out+=QChar(ushort(a));}break;}
                default:throw Error(Code::Invalid);
                }start=i;
            }throw Error(Code::Invalid);
        }
        void value(int depth){
            ws();require(i<b.size()&&depth<=64);
            if(take('{')){QSet<QString> keys;ws();if(take('}'))return;
                for(;;){auto k=string();require(!keys.contains(k));keys.insert(k);ws();need(':');value(depth+1);ws();if(take('}'))return;need(',');ws();}}
            if(take('[')){ws();if(take(']'))return;for(;;){value(depth+1);ws();if(take(']'))return;need(',');}}
            if(b[i]=='"'){string();return;}
            auto start=i;while(i<b.size()&&b[i]!=','&&b[i]!=']'&&b[i]!='}'&&b[i]!=' '&&b[i]!='\t'&&b[i]!='\r'&&b[i]!='\n')++i;
            require(i>start); // Exact literal and number grammar is checked below.
        }
    } parser{bytes};
    parser.ws();require(parser.i<bytes.size()&&bytes[parser.i]=='{');parser.value(1);parser.ws();
    require(parser.i==bytes.size());
    QJsonParseError error;
    const auto doc=QJsonDocument::fromJson(bytes,&error);
    require(error.error==QJsonParseError::NoError&&doc.isObject());
    return doc.object();
}
}

namespace gg::registry::io {
int checkedDescriptor(int descriptor){
    if(descriptor<0)throw Error(errno==EMFILE||errno==ENFILE?Code::Resource:Code::Permission);
    return descriptor;
}
namespace {
using mail::draft_detail::Fd;
void component(const std::string& s){require(mail::native_detail::safePart(s));}
void directoryMode(const struct stat& s, bool leaf,uid_t rootOwner){
    require(S_ISDIR(s.st_mode) && (s.st_uid==::geteuid()||s.st_uid==rootOwner),Code::Permission);
    // Trust the pinned filesystem root's owner (also valid in a user namespace).
    // Its sticky temporary parent is permitted; the child must be owned and pinned.
    const bool sticky=s.st_uid==rootOwner&&(s.st_mode&S_ISVTX);
    require(!(s.st_mode&0022)||sticky,Code::Permission);
    if(leaf)require(s.st_uid==::geteuid()&&!(s.st_mode&0077),Code::Permission);
}
void fileMode(int fd){struct stat s{};require(!::fstat(fd,&s)&&S_ISREG(s.st_mode)&&s.st_nlink==1&&s.st_uid==::geteuid()&&!(s.st_mode&0077),Code::Permission);}
Identity ident(const struct stat& s){return {QString::number(qulonglong(s.st_dev)),QString::number(qulonglong(s.st_ino))};}
}
Directory::Directory(const fs::path& path,bool create,bool privateLeaf):path_(path),privateLeaf_(privateLeaf){
    require(path.is_absolute()&&path!=path.root_path()&&path.native().find('\0')==std::string::npos);
    Fd current(checkedDescriptor(::open("/",O_RDONLY|O_DIRECTORY|O_CLOEXEC)));
    struct stat anchor{};require(!::fstat(current.value,&anchor));const auto rootOwner=anchor.st_uid;
    fs::path privateStart,walked="/";
    if(privateLeaf)for(const auto& part:path.relative_path()){
        walked/=part;if(part==".ggmail"||part=="gg-mail"||part=="gg-mail-v2")privateStart=walked;
    }
    walked="/";
    bool privateTree=false;
    for(const auto& part:path.relative_path()){
        component(part.native());
        struct stat parent{};require(!::fstat(current.value,&parent));directoryMode(parent,false,rootOwner);
        created_=false;
        if(create){if(!::mkdirat(current.value,part.c_str(),0700)){created_=true;require(!::fsync(current.value),Code::Uncertain);}else require(errno==EEXIST,Code::Permission);}
        int raw=::openat(current.value,part.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC);
        Fd next(checkedDescriptor(raw));struct stat s{};require(!::fstat(next.value,&s));
        walked/=part;privateTree=privateTree||walked==privateStart;
        directoryMode(s,privateTree||(privateLeaf && part==path.filename()),rootOwner);std::swap(current.value,next.value);
    }
    fd_=current.value;current.value=-1;
}
Directory::Directory(Directory&& o) noexcept:fd_(o.fd_),path_(std::move(o.path_)),privateLeaf_(o.privateLeaf_),created_(o.created_){o.fd_=-1;}
Directory& Directory::operator=(Directory&& o) noexcept {if(this!=&o){if(fd_>=0)::close(fd_);fd_=o.fd_;path_=std::move(o.path_);privateLeaf_=o.privateLeaf_;created_=o.created_;o.fd_=-1;}return *this;}
Directory::~Directory(){if(fd_>=0)::close(fd_);}
Directory Directory::duplicate() const {
    Directory result(checkedDescriptor(::fcntl(fd_,F_DUPFD_CLOEXEC,0)),path_,privateLeaf_);result.created_=created_;return result;
}
Identity Directory::identity() const {struct stat s{};require(!::fstat(fd_,&s));return ident(s);}
void Directory::check() const {Directory named(path_,false,privateLeaf_);require(named.identity()==identity(),Code::Reconfirm);}
Directory Directory::child(const std::string& name,bool create,const std::function<void(const Directory&)>& onCreated) const {
    component(name);check();bool created=false;
    if(create){if(!::mkdirat(fd_,name.c_str(),0700))created=true;else require(errno==EEXIST,Code::Permission);}
    int raw=checkedDescriptor(::openat(fd_,name.c_str(),O_RDONLY|O_DIRECTORY|O_NOFOLLOW|O_CLOEXEC));
    Fd next(raw);struct stat s{};require(!::fstat(next.value,&s));directoryMode(s,true,::geteuid());
    Directory out(next.value,path_/name,true);next.value=-1;out.created_=created;
    if(created){if(onCreated)onCreated(out);require(!::fsync(fd_),Code::Uncertain);check();out.check();}
    return out;
}
Directory Directory::exclusiveChild(const std::string& name,const std::function<void(const Directory&)>& onCreated) const {
    component(name);check();require(!::mkdirat(fd_,name.c_str(),0700),Code::Conflict);
    auto out=child(name);out.created_=true;
    if(onCreated)onCreated(out);require(!::fsync(fd_),Code::Uncertain);check();out.check();return out;
}
void Directory::publishChild(const Directory& staged,const std::string& finalName,const Checkpoint& hook) const {
    const auto temporary=staged.path().filename().native();component(temporary);component(finalName);
    require(staged.path().parent_path()==path_,Code::Invalid);
    if(hook)hook("before-publish");check();staged.check();
    require(!::renameat2(fd_,temporary.c_str(),fd_,finalName.c_str(),RENAME_NOREPLACE),Code::Conflict);
    try {
        if(hook)hook("after-publish");
        auto published=child(finalName);require(published.identity()==staged.identity(),Code::Reconfirm);
        if(hook)hook("before-publish-sync");
        published.check();
        require(!::fsync(fd_),Code::Uncertain);
    }catch(...){throw Error(Code::Uncertain);}
}
std::optional<QByteArray> Directory::read(const std::string& name) const {
    component(name);check();struct stat before{};
    if(::fstatat(fd_,name.c_str(),&before,AT_SYMLINK_NOFOLLOW)){require(errno==ENOENT,Code::Permission);return {};}
    require(S_ISREG(before.st_mode),Code::Permission);
    int raw=checkedDescriptor(::openat(fd_,name.c_str(),O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC));Fd file(raw);fileMode(file.value);
    struct stat s{};require(!::fstat(file.value,&s)&&s.st_dev==before.st_dev&&s.st_ino==before.st_ino,Code::Conflict);
    require(s.st_size>=0&&s.st_size<=4*1024*1024);QByteArray out;char buf[16384];
    for(;;){auto n=::read(file.value,buf,sizeof buf);if(n<0&&errno==EINTR)continue;require(n>=0&&out.size()+n<=4*1024*1024);if(!n)break;out.append(buf,n);}
    fileMode(file.value);struct stat after{};require(!::fstat(file.value,&after));
    require(out.size()==s.st_size&&s.st_size==after.st_size&&s.st_mtim.tv_sec==after.st_mtim.tv_sec&&
        s.st_mtim.tv_nsec==after.st_mtim.tv_nsec&&s.st_ctim.tv_sec==after.st_ctim.tv_sec&&s.st_ctim.tv_nsec==after.st_ctim.tv_nsec,Code::Conflict);
    return out;
}
void Directory::write(const std::string& name,const QJsonObject& object,const std::optional<QByteArray>& expected,const Checkpoint& hook) const {
    component(name);check();require(!expected,Code::Conflict);
    generation::appendNew(path_/name,object,newId(),hook);
    check();
}

namespace {
thread_local std::map<fs::path,int> writers;
void checkLock(const fs::path& path,int fd){
    Directory dir(path,false,true);
    fileMode(fd);
    require(mail::draft_detail::sameFileAt(dir.fd(),"write.lock",fd),Code::Reconfirm);
}
}
WriteLock::WriteLock(const Directory& dir):path_(dir.path()){
    dir.check();
    fd_=checkedDescriptor(::openat(dir.fd(),"write.lock",O_RDWR|O_CREAT|O_NOFOLLOW|O_CLOEXEC|O_NONBLOCK,0600));
    try{
        check();
        require(!::flock(fd_,LOCK_EX|LOCK_NB),Code::Busy);
        require(!::fsync(dir.fd()),Code::Io);
        check();
        writers.emplace(path_,fd_);
    }catch(...){::close(fd_);throw;}
}
void WriteLock::check() const {checkLock(path_,fd_);}
WriteLock::~WriteLock(){writers.erase(path_);::close(fd_);}
ReadLock::ReadLock(const Directory& dir):path_(dir.path()){
    dir.check();
    if(writers.contains(path_)){check();return;}
    fd_=checkedDescriptor(::openat(dir.fd(),"write.lock",O_RDONLY|O_NONBLOCK|O_NOFOLLOW|O_CLOEXEC));
    try{
        check();
        require(!::flock(fd_,LOCK_SH|LOCK_NB),Code::Busy);
        check();
    }catch(...){::close(fd_);throw;}
}
void ReadLock::check() const {checkLock(path_,fd_<0?writers.at(path_):fd_);}
ReadLock::~ReadLock(){if(fd_>=0)::close(fd_);}
}
