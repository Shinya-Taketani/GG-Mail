#include "generation_store.hpp"
#include "generation_fixture.hpp"
#include "adapters/catalog.hpp"
#include <QTemporaryDir>
#include <QJsonDocument>
#include <array>
#include <cerrno>
#include <exception>
#include <fstream>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <sys/socket.h>
#include <sys/wait.h>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>
#include <fcntl.h>
#include <signal.h>

using namespace gg::generation;
using namespace gg::registry;
namespace {
#define CHECK(...) do{if(!(__VA_ARGS__))throw std::runtime_error(__FILE__ ":"+std::to_string(__LINE__)+" " #__VA_ARGS__);}while(0)
template<class F> bool rejectsWith(Code code,F f){
    try{f();return false;}catch(const Error& e){return e.code==code;}
}
std::string bytes(const fs::path& p){
    std::ifstream in(p);CHECK(in);return std::string(std::istreambuf_iterator<char>(in),{});
}
void put(const fs::path& p,const std::string& b){
    int f=::open(p.c_str(),O_CREAT|O_EXCL|O_WRONLY|O_NOFOLLOW,0600);
    CHECK(f>=0);
    auto written=::write(f,b.data(),b.size());
    auto closed=::close(f);
    CHECK(written==ssize_t(b.size())&&!closed);
}
struct stat statOf(const fs::path& p){struct stat st{};CHECK(!::lstat(p.c_str(),&st));return st;}
struct IdentityAndBytes {
    dev_t device;
    ino_t inode;
    std::string data;
    bool operator==(const IdentityAndBytes&)const=default;
};
using Files=std::map<fs::path,IdentityAndBytes>;
Files persisted(const Stream& stream);
IdentityAndBytes evidence(const fs::path& p){
    const auto st=statOf(p);
    CHECK(S_ISREG(st.st_mode)&&st.st_nlink==1&&st.st_uid==::geteuid()&&(st.st_mode&07777)==0600);
    auto content=bytes(p);CHECK(content.size()==size_t(st.st_size));
    return {st.st_dev,st.st_ino,std::move(content)};
}
struct Witness{
    fs::path path;
    IdentityAndBytes saved;
    explicit Witness(fs::path p):path(p),saved(evidence(p)){}
    bool present()const{
        if(!fs::exists(path))return false;
        const auto st=statOf(path);
        return S_ISREG(st.st_mode)&&st.st_dev==saved.device&&st.st_ino==saved.inode;
    }
    bool intact()const{return fs::exists(path)&&saved.data==bytes(path);}
};
struct Probe {
    fs::path target,parent;
    int actor=0,hit=0,calls=0,objects=0,objectCalls=0;
    bool different=false,stop=false,after=false;
    bool linked=false;
    std::optional<Witness> other;
    dev_t device=0;
    ino_t own=0;
    std::string expected;
    int error=0;
    std::exception_ptr failure;
};
Probe* probe=nullptr;
template<class F> std::optional<Code> observed(Probe& p,F action){
    struct Reset{~Reset(){probe=nullptr;}} reset;
    probe=&p;
    std::optional<Code> error;
    try{action();}catch(const Error& e){error=e.code;}
    if(p.failure)std::rethrow_exception(p.failure);
    return error;
}
struct Fixture {
    QTemporaryDir temp;
    fs::path root=temp.path().toStdString();
    Stream stream;
    Snapshot first;
    bool box;
    Change update(int n=2)const{
        Change c;c.id=newId();
        if(box)c.objects["folders"]=Object{{"受信/Synthetic"+QString::number(n),newId()}};
        else c.objects["manifest"]=Object{{"format",1},{"profileId",stream.profileId},{"revision",n},{"mailboxes",QJsonArray{}}};
        return c;
    }
    Fixture(bool b):box(b){
        CHECK(temp.isValid()&&root.is_absolute());
        auto k=QString(64,'1');
        auto d=root/".ggmail/profiles/default";
        stream={b?d/"accounts"/k.toStdString()/"meta":d/"catalog",root/"device/checks",newId(),newId(),b?"box/"+k:"catalog"};
        first=commit(stream,{},update(1));
    }
    fs::path path(QString id,const char* category="commits")const{return stream.path/category/(id.toStdString()+".json");}
    fs::path old()const{return path(first.heads.first());}
    void move(QString id,bool hide){
        for(auto k:{"intents","commits","outcomes"}){
            auto p=path(id,k),q=root/(std::string(k)+id.toStdString());
            fs::rename(hide?p:q,hide?q:p);
        }
    }
};
void boundary(){
    int hits=0,correct=0,wrong=0,removed=0,lost=0,falseSuccess=0,retained=0,interrupted=0,raw=0;
    int preempted=0,preemptedSuccess=0,stopped=0,stoppedOwn=0,objects=0,objectCalls=0;
    for(bool b:{false,true})for(int a:{0,1,2})for(bool different:{false,true})for(bool stop:{false,true}){
        Fixture f(b);const auto old=persisted(f.stream);auto c=f.update();
        if(different){
            if(b)c.objects["folders"]=Object{{"受信/Alternate",newId()}};
            else{
                auto next=c.objects.value("manifest").toObject();
                next["mailboxes"]=QJsonArray{Object{{"accountId",newId()},{"kind","legacy"},{"legacyName","Local"}}};
                c.objects["manifest"]=next;
            }
        }
        Probe p{f.path(c.id)};p.actor=a;p.different=different;p.stop=stop;
        const auto error=observed(p,[&]{commit(f.stream,f.first,c);});
        const bool ok=!error;
        CHECK(p.hit==1&&p.own&&p.calls>=1&&p.objects==1&&p.other.has_value()==(a!=0));
        hits+=p.hit;raw+=p.calls;objects+=p.objects;objectCalls+=p.objectCalls;
        const bool exists=fs::exists(p.target);
        const bool link=exists&&statOf(p.target).st_dev==p.device&&statOf(p.target).st_ino==p.own;
        const bool ours=link&&evidence(p.target).data==p.expected;
        if(p.other){removed+=!p.other->present();lost+=!p.other->intact();}
        if(!ours&&(p.linked||(exists&&(!p.other||p.other->path!=p.target||!p.other->present()))))++wrong;
        if(a==2&&!stop){++preempted;preemptedSuccess+=ok;}
        if(stop){++stopped;stoppedOwn+=link;}
        if(ok&&(!ours||stop||a==2))++falseSuccess;
        if(ours&&ok)++correct;
        if(stop&&!link)++interrupted;
        const auto now=persisted(f.stream);
        CHECK(old.size()==5);
        for(const auto& [path,value]:old)CHECK(now.at(path)==value);
        ++retained;
        CHECK(ok==(!stop&&a!=2)&&link==ok&&p.linked==ok);
        if(ok){
            auto reopened=inspect(f.stream,true);
            CHECK(reopened.commits.size()==2&&reopened.heads==QStringList{c.id});
            CHECK(reopened.ref()==fileRef(p.target,c.id)&&reopened.head()["parents"].toArray()==QJsonArray{f.first.ref()});
            auto key=b?"folders":"manifest";
            CHECK(body(f.stream,reopened,key)==c.objects.value(key).toObject());
        }else{
            CHECK(error==(stop?Code::Io:Code::Conflict));
            if(a==2)CHECK(rejectsWith(Code::Conflict,[&]{inspect(f.stream);}));
            else{
                auto pending=inspect(f.stream);
                CHECK(!exists&&pending.refs==f.first.refs&&pending.heads==f.first.heads&&pending.pending==QStringList{c.id});
            }
        }
    }
    std::cout<<"G1-01 hits="<<hits<<" commitLinkCalls="<<raw<<" commitFallbacks="<<raw-hits
        <<" objects="<<objects<<" objectLinkCalls="<<objectCalls<<" correct="<<correct<<" old="<<retained
        <<" wrong="<<wrong<<" deleted="<<removed<<" lost="<<lost<<" falseSuccess="<<falseSuccess<<" interrupted="<<interrupted
        <<" preempted="<<preempted<<" preemptedSuccess="<<preemptedSuccess<<" stopped="<<stopped<<" stoppedOwn="<<stoppedOwn<<std::endl;
    CHECK(hits==24&&objects==24&&correct==8&&retained==24&&!wrong&&!removed&&!lost&&!falseSuccess&&interrupted==12);
    CHECK(preempted==4&&preemptedSuccess==0&&stopped==12&&stoppedOwn==0);
    int cases=0;
    for(bool b:{false,true})for(bool different:{false,true})for(bool after:{false,true}){
        Fixture f(b);auto c=f.update();
        Probe p{f.path(c.id),f.old()};p.different=different;p.after=after;
        CHECK(observed(p,[&]{commit(f.stream,f.first,c);})==Code::Uncertain);
        CHECK(p.hit==1&&p.other&&p.other->present()&&p.other->intact());
        CHECK(rejectsWith(Code::Conflict,[&]{inspect(f.stream).head();}));
        ++cases;
    }
    Fixture f(true);auto c=f.update();int exchanged=0;
    c.checkpoint=[&](const char* stage){
        if(std::string_view(stage)=="before-commit-link"){
            ++exchanged;
            fs::rename(f.stream.path/"commits",f.root/"old");
            fs::create_directory(f.stream.path/"commits");
        }
    };
    CHECK(rejectsWith(Code::Reconfirm,[&]{commit(f.stream,f.first,c);})&&exchanged==1&&cases==8&&fs::is_empty(f.stream.path/"commits"));
    std::cout<<"G1-02 parent="<<cases<<" directory=1 falseSuccess=0 adopted=0\n";
}
// One dedicated channel per child. Closing the parent endpoint also releases
// a child waiting at a checkpoint when the parent cannot complete the check.
struct Channel {
    int parent=-1,child=-1;
    Channel(){
        int pair[2];
        CHECK(::socketpair(AF_UNIX,SOCK_SEQPACKET|SOCK_CLOEXEC,0,pair)==0);
        parent=pair[0];child=pair[1];
    }
    Channel(const Channel&)=delete;
    static void closeEnd(int& fd){if(fd>=0){::close(fd);fd=-1;}}
    ~Channel(){closeEnd(parent);closeEnd(child);}
    static bool sendPoint(int fd,std::string_view name){
        ssize_t n;
        do{n=::send(fd,name.data(),name.size(),MSG_NOSIGNAL);}while(n<0&&errno==EINTR);
        return n==ssize_t(name.size());
    }
    static bool received(int fd,std::string_view expected){
        char buf[64];
        ssize_t n;
        do{n=::recv(fd,buf,sizeof buf,MSG_TRUNC);}while(n<0&&errno==EINTR);
        return n>0&&size_t(n)<=sizeof buf&&std::string_view(buf,size_t(n))==expected;
    }
};
struct Child {
    pid_t pid;
    int status=-1;
    bool reaped=false;
    explicit Child(pid_t id):pid(id){CHECK(pid>0);}
    Child(const Child&)=delete;
    pid_t wait(){
        pid_t got;
        do{got=::waitpid(pid,&status,0);}while(got<0&&errno==EINTR);
        reaped=got==pid||(got<0&&errno==ECHILD);
        return got;
    }
    ~Child(){
        if(!reaped){
            // Only an outstanding, positive child PID owned by this scope.
            ::kill(pid,SIGKILL);
            wait();
        }
    }
};
void race(){
    Fixture f(true);
    io::Directory dir(f.stream.path);
    Channel channel;
    auto pid=::fork();
    if(!pid){
        Channel::closeEnd(channel.parent);
        if(!Channel::received(channel.child,"locked"))_exit(7);
        try{io::WriteLock guard(dir);commit(f.stream,f.first,f.update());_exit(2);}
        catch(const Error& e){_exit(e.code==Code::Busy?0:3);}
        catch(...){_exit(4);}
    }
    Channel::closeEnd(channel.child);
    Child competitor(pid);
    {
        io::WriteLock guard(dir);
        const bool sent=Channel::sendPoint(channel.parent,"locked");
        Channel::closeEnd(channel.parent);
        const auto got=competitor.wait();
        CHECK(sent&&got==pid&&WIFEXITED(competitor.status)&&WEXITSTATUS(competitor.status)==0);
        commit(f.stream,f.first,f.update());
    }
    CHECK(rejectsWith(Code::Conflict,[&]{commit(f.stream,f.first,f.update());}));
    std::cout<<"G1-03 two processes committed=1 busy=1 stale=conflict\n";
}
void branches(){
    for(int when:{0,1,2}){
        Fixture f(true);
        auto a=f.update(),b=f.update(3),c=f.update(4);
        for(auto item:{a,b,c}){
            commit(f.stream,f.first,item);
            f.move(item.id,true);
        }
        f.move(a.id,false);f.move(b.id,false);
        auto two=inspect(f.stream);CHECK(two.heads.size()==2);
        CHECK(rejectsWith(Code::Conflict,[&]{commit(f.stream,two,f.update());}));
        Change r;r.kind="resolve";r.chosen=b.id;
        if(when){
            int restored=0;
            if(when==2)r.checkpoint=[&](const char* step){
                if(std::string_view(step)=="after-commit-link"){f.move(c.id,false);++restored;}
            };
            if(when==1)f.move(c.id,false);
            CHECK(rejectsWith(when==1?Code::Conflict:Code::Uncertain,[&]{commit(f.stream,two,r);}));
            CHECK(restored==(when==2?1:0));
            CHECK(fs::exists(f.path(c.id))&&fs::exists(f.path(a.id))&&fs::exists(f.path(b.id)));
        }else{
            auto done=commit(f.stream,two,r);
            CHECK(done.head()["parents"].toArray().size()==2&&done.head()["chosen"]==b.id&&done.commits.size()==4);
            CHECK(verify(f.stream,a.id)==Result::Historical);
            fs::rename(f.old(),f.root/"absent");
            CHECK(rejectsWith(Code::Invalid,[&]{inspect(f.stream);}));
        }
    }
    std::cout<<"G1-04 siblings=2 thirdBefore=conflict thirdAfter=protected allParents=2 missing=blocked\n";
}
// A check record is private to this installation. It precedes the intent
// and is not evidence that the operation was committed.
enum class Published { None, Body, Proof, Intent, Commit, Outcome };
struct StopPoint {
    std::string_view name;
    Published last;
    Result expected;
};
constexpr std::array<StopPoint,12> stops{{
    {"before-object-link",  Published::None,    Result::NotSaved},
    {"after-object-link",   Published::Body,    Result::NotSaved},
    {"after-object-sync",   Published::Body,    Result::NotSaved},
    {"before-intent-link",  Published::Proof,   Result::NotSaved},
    {"after-intent-link",   Published::Intent,  Result::Pending},
    {"after-intent-sync",   Published::Intent,  Result::Pending},
    {"before-commit-link",  Published::Intent,  Result::Pending},
    {"after-commit-link",   Published::Commit,  Result::Uncertain},
    {"after-commit-sync",   Published::Commit,  Result::Uncertain},
    {"before-outcome-link", Published::Commit,  Result::Uncertain},
    {"after-outcome-link",  Published::Outcome, Result::Current},
    {"after-outcome-sync",  Published::Outcome, Result::Current}
}};
Files persisted(const Stream& stream){
    Files files;
    for(const auto& dir:{stream.path/"objects",stream.checks,stream.path/"intents",
                         stream.path/"commits",stream.path/"outcomes"}){
        for(const auto& entry:fs::directory_iterator(dir)){
            const auto& p=entry.path();
            const auto added=files.emplace(p,evidence(p)).second;
            CHECK(added);
        }
    }
    return files;
}
void recheck(const Fixture& f,const Change& c,const StopPoint& point,const Files& original,const Files& stopped){
    const auto& stream=f.stream;
    CHECK(persisted(stream)==stopped);
    auto added=stopped;
    for(const auto& [p,record]:original){
        CHECK(added.at(p)==record);
        added.erase(p);
    }
    auto checkRecord=[&](const fs::path& p,Published phase){
        const auto removed=added.erase(p);
        CHECK(removed==size_t(point.last>=phase));
    };
    checkRecord(stream.checks/f.path(c.id).filename(),Published::Proof);
    checkRecord(f.path(c.id,"intents"),Published::Intent);
    checkRecord(f.path(c.id),Published::Commit);
    checkRecord(f.path(c.id,"outcomes"),Published::Outcome);
    CHECK(added.size()==size_t(point.last>=Published::Body));
    const bool committed=point.last>=Published::Commit;
    const auto snap=inspect(stream,true);
    CHECK(snap.commits.size()==(committed?2:1));
    CHECK(snap.heads==(committed?QStringList{c.id}:f.first.heads));
    CHECK(snap.pending==(point.expected==Result::Pending?QStringList{c.id}:QStringList{}));
    CHECK(snap.uncertain==(point.expected==Result::Uncertain?QStringList{c.id}:QStringList{}));
    if(!added.empty()){
        const auto& [file,value]=*added.begin();
        CHECK(file.parent_path()==stream.path/"objects");
        CHECK(parse(QByteArray::fromStdString(value.data))==c.objects.value("folders").toObject());
        if(committed){
            const auto record=snap.commits.value(c.id);
            CHECK(record["parents"].toArray()==QJsonArray{f.first.ref()});
            CHECK(record["values"].toObject()["folders"].toObject()==fileRef(file,QString::fromStdString(file.stem().string())));
        }
    }
    if(!committed)CHECK(snap.refs==f.first.refs);
    CHECK(verify(stream,c.id)==point.expected);
    CHECK(persisted(stream)==stopped);
}
template<class Write,class Capture,class Read>
void interruptAndReopen(std::string_view stage,Write write,Capture capture,Read read){
    Channel channel;
    const auto pid=::fork();
    if(pid==0){
        Channel::closeEnd(channel.parent);
        try{
            write([&](const char* name){
                if(stage!=name)return;
                if(!Channel::sendPoint(channel.child,name))_exit(9);
                // Wait for the parent to stop this child. EOF is never success.
                Channel::received(channel.child,"");
                _exit(10);
            });
            _exit(8);
        }catch(const Error& e){std::cerr<<"writer "<<stage<<" registry="<<int(e.code)<<std::endl;_exit(7);}
        catch(const std::exception& e){std::cerr<<"writer "<<stage<<": "<<e.what()<<std::endl;_exit(7);}
        catch(...){_exit(7);}
    }
    Channel::closeEnd(channel.child);
    Child writer(pid);
    const bool reached=Channel::received(channel.parent,stage);
    if(!reached){
        Channel::closeEnd(channel.parent);
        const auto waited=writer.wait();
        std::cerr<<"checkpoint missed stage="<<stage<<" writer="<<pid<<" waited="<<waited
                 <<" raw="<<writer.status<<std::endl;
        CHECK(reached);
    }
    const auto stopped=capture();
    const bool sent=::kill(pid,SIGKILL)==0;
    if(!sent)Channel::closeEnd(channel.parent);
    const auto waited=writer.wait();
    Channel::closeEnd(channel.parent);
    const bool signaled=waited==pid&&WIFSIGNALED(writer.status);
    const int actual=signaled?WTERMSIG(writer.status):-1;
    std::cout<<"G1-05 stage="<<stage<<" writer="<<pid<<" notified="<<reached
             <<" sent="<<sent<<" waited="<<waited<<" raw="<<writer.status<<" signal="<<actual<<std::endl;
    CHECK(reached&&sent&&waited==pid&&signaled&&actual==SIGKILL);

    const auto readerPid=::fork();
    if(readerPid==0){
        try{read(stopped);_exit(0);}
        catch(const Error& e){std::cerr<<"recheck "<<stage<<" registry="<<int(e.code)<<std::endl;_exit(20);}
        catch(const std::exception& e){std::cerr<<"recheck "<<stage<<": "<<e.what()<<std::endl;_exit(20);}
        catch(...){_exit(21);}
    }
    Child reader(readerPid);
    const auto checked=reader.wait();
    const bool normal=checked==readerPid&&WIFEXITED(reader.status);
    const int result=normal?WEXITSTATUS(reader.status):-1;
    std::cout<<"G1-05 stage="<<stage<<" reader="<<readerPid<<" waited="<<checked<<" raw="<<reader.status
             <<" signal="<<(checked==readerPid&&WIFSIGNALED(reader.status)?WTERMSIG(reader.status):-1)
             <<" recheckExit="<<result<<std::endl;
    CHECK(checked==readerPid&&normal&&result==0);
}

#include "registration_stop_cases.hpp"
#include "generation_operation_cases.hpp"

void crashAt(const StopPoint& point){
    Fixture f(true);auto c=f.update();
    const auto original=persisted(f.stream);
    CHECK(original.size()==5);
    Files stopped;
    interruptAndReopen(point.name,[&](const auto& checkpoint){
        c.checkpoint=checkpoint;
        commit(f.stream,f.first,c);
    },[&]{stopped=persisted(f.stream);return stopped;},
    [&](const Files& files){recheck(f,c,point,original,files);});
    if(point.expected==Result::Pending)CHECK(verify(f.stream,c.id,false,true)==Result::NotSaved);
    if(point.expected==Result::Uncertain){
        auto other=f.stream;other.installationId=newId();
        CHECK(rejectsWith(Code::Invalid,[&]{verify(other,c.id,true);}));
        CHECK(persisted(f.stream)==stopped);
        CHECK(verify(f.stream,c.id,true)==Result::Current);
    }
    auto final=persisted(f.stream);
    auto previous=final;
    if(point.expected==Result::Pending||point.expected==Result::Uncertain){
        const auto end=f.path(c.id,"outcomes");
        const auto record=parse(QByteArray::fromStdString(previous.at(end).data));
        CHECK(record["status"]==(point.expected==Result::Pending?"aborted":"done"));
        previous.erase(end);
    }
    CHECK(previous==stopped);
    const bool committed=point.last>=Published::Commit;
    CHECK(verify(f.stream,c.id)==(committed?Result::Current:Result::NotSaved));
    const auto snap=inspect(f.stream,true);
    CHECK(snap.commits.size()==(committed?2:1));
    CHECK(snap.heads==(committed?QStringList{c.id}:f.first.heads));
    CHECK(body(f.stream,snap,"folders")==(committed?c.objects.value("folders").toObject():body(f.stream,f.first,"folders")));
    CHECK(persisted(f.stream)==final);
}
void crashes(){
    std::set<std::string> missing;
    for(std::string phase:{"object","intent","commit","outcome"}){
        missing.insert("before-"+phase+"-link");
        missing.insert("after-"+phase+"-link");
        missing.insert("after-"+phase+"-sync");
    }
    int count=0;
    for(const auto& point:stops){
        const auto present=missing.erase(std::string(point.name));
        CHECK(present==1);
        crashAt(point);
        ++count;
    }
    CHECK(missing.empty()&&count==12);
    int combinations=0,blocked=0;
    for(bool i:{false,true})for(bool c:{false,true})for(int o:{0,1,2}){
        Fixture f(true);auto item=f.update();commit(f.stream,f.first,item);
        if(!i)fs::rename(f.path(item.id,"intents"),f.root/"intent");
        if(!c)fs::rename(f.path(item.id),f.root/"commit");
        auto end=f.path(item.id,"outcomes");
        if(o==0)fs::rename(end,f.root/"done");
        if(o==2){
            auto obj=parse(QByteArray::fromStdString(bytes(end)));
            fs::rename(end,f.root/"done");obj["status"]="aborted";obj["commit"]=QJsonValue::Null;
            appendNew(end,obj,item.id);
        }
        const bool bad=!i?(c||o!=0):(o==1?!c:o==2&&c);
        const auto records=persisted(f.stream);
        if(bad)CHECK(rejectsWith(Code::Invalid,[&]{inspect(f.stream);}));
        else{
            const auto expected=c?(o==1?Result::Current:Result::Uncertain)
                                 :(i&&o==0?Result::Pending:Result::NotSaved);
            CHECK(verify(f.stream,item.id)==expected);
        }
        CHECK(persisted(f.stream)==records);
        ++combinations;blocked+=bad;
    }
    CHECK(combinations==12&&blocked==7);
    std::cout<<"G1-05 SIGKILL="<<count<<" restart="<<count<<" combinations="<<combinations<<" protected="<<blocked<<std::endl;
}
void faults(){
    for(int error:{ENOSPC,EMFILE,EIO,EACCES,EOPNOTSUPP}){
        Fixture f(false);auto c=f.update();Probe p{f.path(c.id)};p.error=error;
        CHECK(observed(p,[&]{commit(f.stream,f.first,c);})==Code::Io);
        CHECK(p.hit==1);
        CHECK(verify(f.stream,c.id,false,true)==Result::NotSaved);
        CHECK(inspect(f.stream).ref()==f.first.ref());
    }
    Fixture f(true);
    auto old=f.old();fs::rename(old,f.root/"file");fs::create_symlink(f.root/"file",old);
    CHECK(rejectsWith(Code::Permission,[&]{inspect(f.stream);}));
    for(int size:{1,4,128}){
        int limit=size*1024*1024;
        QByteArray b="{\"x\":\""+QByteArray(limit-8,'a')+"\"}";
        CHECK(b.size()==limit&&parse(b,limit).size()==1);
        CHECK(rejectsWith(Code::Invalid,[&]{parse(b+" ",limit);}));
    }
    CHECK(rejectsWith(Code::Invalid,[]{parse(R"({"a":1,"\u0061":2})");}));
    CHECK(rejectsWith(Code::Invalid,[]{parse("\xef\xbb\xbf{}");}));
    for(int n:{63,64}){
        QByteArray deep="{\"a\":"+QByteArray(n,'[')+QByteArray(n,']')+"}";
        if(n==64)CHECK(rejectsWith(Code::Invalid,[&]{parse(deep);}));
        else CHECK(parse(deep).contains("a"));
    }
    constexpr quint64 m=1024*1024;
    CHECK(capacity(65*m,100*m,100,m,79999)==Capacity::Normal);
    CHECK(capacity(65*m,100*m,100,m,80000)==Capacity::Warn);
    CHECK(capacity(65*m,100*m,100,m,100000)==Capacity::Stop);
    CHECK(capacity(64*m,100*m,100,m,1)==Capacity::Stop);
    CHECK(capacity(64*m,100*m,100,m,100000,true)!=Capacity::Stop);
    CHECK(capacity(64*m,100*m,0,m,1,true)==Capacity::Stop);
    std::cout<<"G1-06 faults=5 symlink=blocked limits=1,4,128MiB depth=64 duplicate=blocked capacity=checked\n";
}
}
extern "C" int __real_linkat(int,const char*,int,const char*,int);
extern "C" int __wrap_linkat(int src,const char* name,int dst,const char* dest,int flags) try {
    auto real=[&]{return __real_linkat(src,name,dst,dest,flags);};
    if(!probe)return real();
    auto& p=*probe;
    auto descriptor=[](int fd){return fs::path("/proc/self/fd")/std::to_string(fd);};
    const auto directory=fs::read_symlink(descriptor(dst));
    if(directory==p.target.parent_path().parent_path()/"objects"){
        ++p.objectCalls;
        if(flags==AT_EMPTY_PATH&&!*name)++p.objects;
        else CHECK(p.objectCalls==2&&src==AT_FDCWD&&flags==AT_SYMLINK_FOLLOW);
        return real();
    }
    if(directory!=p.target.parent_path()||p.target.filename()!=dest)return real();
    auto swap=[&]{
        auto data=bytes(p.parent);
        // Keep the displaced file outside commits so its name cannot itself
        // trigger a parse failure and mask a missed identity change.
        fs::rename(p.parent,p.parent.parent_path().parent_path()/"parent.held");
        put(p.parent,p.different?"{}":data);p.other.emplace(p.parent);
    };
    ++p.calls;
    if(p.hit){
        CHECK(p.calls==2&&src==AT_FDCWD&&flags==AT_SYMLINK_FOLLOW);
        struct stat actual{};
        CHECK(!::stat(name,&actual)&&actual.st_dev==p.device&&actual.st_ino==p.own&&actual.st_nlink==0);
    }else{
        ++p.hit;
        struct stat before{};
        CHECK(*name==0&&flags==AT_EMPTY_PATH&&!::fstat(src,&before)&&before.st_nlink==0);
        p.device=before.st_dev;p.own=before.st_ino;p.expected=bytes(descriptor(src));
        if(!p.parent.empty()&&!p.after)swap();
        if(p.actor){
            auto path=p.actor==2?p.target:p.target.parent_path().parent_path()/"decoy";
            put(path,p.different?"{}":p.expected);p.other.emplace(path);
        }
        if(p.stop||p.error){errno=p.error?p.error:EINTR;return -1;}
    }
    int result=real();
    p.linked=!result;
    if(!result&&!p.parent.empty()&&p.after)swap();
    return result;
}catch(...){
    // Never unwind across linkat. Surface the original exception at observed().
    if(probe&&!probe->failure)probe->failure=std::current_exception();
    errno=EIO;
    return -1;
}
int main(){
    ::umask(0077);
    try{boundary();race();branches();crashes();faults();registrationStops();operationStops();}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 1;}
}
