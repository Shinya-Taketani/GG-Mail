#include "adapters/catalog.hpp"
#include "application/storage_locator.hpp"
#include "filestore.hpp"
#include "generation_migration.hpp"
#include "generation_fixture.hpp"
#include "legacy_fixture.hpp"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <algorithm>
#include <cerrno>
#include <csignal>
#include <exception>
#include <fcntl.h>
#include <fstream>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <new>
#include <stdexcept>
#include <string_view>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

using namespace gg::registry;
namespace {
namespace gen=gg::generation;
#define CHECK(x) do { if(!(x)) throw __LINE__; } while(false)
QByteArray bytes(const fs::path& p){auto b=mail::draft_detail::readFile(p,5*1024*1024);return QByteArray(b.data(),qsizetype(b.size()));}
void put(const fs::path& p,const QByteArray& b){std::ofstream f(p,std::ios::binary);f.write(b.constData(),b.size());f.close();CHECK(bool(f));}
void writeDocument(const fs::path& p,const QJsonObject& o){put(p,QJsonDocument(o).toJson());}
template<class F> Code rejects(F f){try{f();}catch(const Error& e){return e.code;}throw __LINE__;}
bool exited(pid_t pid,int expected){
    if(pid<=0)return false;
    int status=0;pid_t result;
    do{result=::waitpid(pid,&status,0);}while(result<0&&errno==EINTR);
    return result==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==expected;
}
Mailbox local(StorageLocator& l){for(auto m:l.list())if(m.legacyName==std::optional<std::string>("Local"))return m;throw __LINE__;}
struct Box {
    QTemporaryDir temp;
    fs::path parent,root,config;
    explicit Box(bool registered=false){
        CHECK(temp.isValid());parent=temp.path().toStdString();root=parent/"mail";config=parent/"config/gg-mail-v2";
        if(!registered){gg::migration2::create(root,config);return;}
        const auto source=parent/"old",d1=source/".ggmail/profiles/default";
        mail::initialize(source);fs::create_directories(d1);
        QJsonObject row{{"accountId",newId()},{"kind","legacy"},{"legacyName","Local"}};
        writeDocument(d1/"manifest.json",{{"format",1},{"revision",1},{"profileId",newId()},{"mailboxes",QJsonArray{row}}});
        gg::migration2::execute(gg::migration2::plan(source,root,config));
    }
    std::shared_ptr<StorageLocator> locator(Checkpoint hook={}) const {
        return std::make_shared<StorageLocator>(root,config,newId,std::move(hook));
    }
    fs::path d() const {return root/".ggmail/profiles/default";}
    fs::path y() const {return config/"profiles"/profile().toStdString();}
    QString profile() const {return strictObject(bytes(d()/"ready.json"))["profileId"].toString();}
    gen::Stream stream(const QString& name) const {
        const auto path=name=="catalog"?d()/"catalog":name.startsWith("box/")?
            d()/"accounts"/name.mid(4).toStdString()/"meta":y()/name.toStdString();
        return {path,y()/"checks",profile(),name=="catalog"?QString{}:deviceId(config),name};
    }
    fs::path bodyPath(const QString& name,const QString& key) const {
        auto st=stream(name);auto id=gen::inspect(st).values()[key].toObject()["id"].toString();
        return st.path/"objects"/(id.toStdString()+".json");
    }
    fs::path manifestPath() const {return bodyPath("catalog","manifest");}
};
QJsonObject manifest(const Box& b){return strictObject(bytes(b.manifestPath()));}
struct Failure {
    bool enabled=false;
    int hits=0;
    fs::path parent;
    int descriptor=-1;
} fault;
std::function<void(int)> syncObserver;
}
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd){
    if(syncObserver)syncObserver(fd);
    if(fault.enabled){
        struct stat x{},y{};
        if(fd==fault.descriptor||(!::fstat(fd,&x)&&!::stat(fault.parent.c_str(),&y)&&x.st_dev==y.st_dev&&x.st_ino==y.st_ino)){
            ++fault.hits;errno=EIO;return -1;
        }
    }
    return __real_fsync(fd);
}
namespace {
Mailbox unfinished(const Box& b,int revision,const std::string& boundary="writing-managed-completion"){
    int hits=0;
    auto locator=b.locator([&](const char* s){if(boundary==s){++hits;throw Error(Code::Interrupted);}});
    CHECK(rejects([&]{locator->registerMailbox(locator->newMailbox().token,revision);})==Code::Interrupted);
    CHECK(hits==1);
    auto listed=b.locator()->list();
    auto it=std::find_if(listed.begin(),listed.end(),[](const Mailbox& m){return m.managed()&&m.needsReview;});
    CHECK(it!=listed.end()&&uuid4(it->accountId)&&!it->writable);
    CHECK(std::count_if(listed.begin(),listed.end(),[](const Mailbox& m){return m.managed()&&m.needsReview;})==1);
    return *it;
}
void completionSyncFailure(){
    for(bool recovery:{false,true})for(bool reopened:{false,true}){
        Box b(true);
        Mailbox target;
        if(recovery)target=unfinished(b,1);
        fault={};
        bool publishing=false;
        auto loc=b.locator([&](const char* stage){
            if(std::string_view(stage)=="writing-managed-completion"){
                publishing=true;
                auto rows=manifest(b)["mailboxes"].toArray();CHECK(rows.size()==2);
                auto id=rows.last().toObject()["accountId"].toString();CHECK(uuid4(id));
                fault.parent=b.y()/"managed"/id.toStdString()/"commits";
            }
            if(publishing&&std::string_view(stage)=="after-commit-link"){
                CHECK(!fs::is_empty(fault.parent));fault.enabled=true;
            }
        });
        auto initial=rejects([&]{
            if(recovery)loc->registerMailbox(loc->confirmMailbox(target.accountId,2));
            else loc->registerMailbox(loc->newMailbox().token,1);
        });
        CHECK(initial==Code::Uncertain&&fault.hits==1);
        if(reopened)loc=b.locator();
        const auto listed=loc->list();CHECK(listed.size()==2&&listed.at(1).managed());
        target=listed.at(1);CHECK(target.needsReview&&!target.writable&&fault.hits==1);
        auto receipt=loc->confirmMailbox(target.accountId,2);
        CHECK(rejects([&]{loc->registerMailbox(receipt);})==Code::Io);
        CHECK(fault.hits>1);const auto failures=fault.hits;
        const auto st=b.stream("managed/"+target.accountId),box=b.stream("box/"+target.accountId);
        const auto records=gen::inspect(st);CHECK(records.uncertain.size()==1&&records.commits.size()==1);
        const auto original=gen::inspect(box);
        mail::Message msg;msg.subject="Synthetic";msg.body="G3";
        CHECK(rejects([&]{gg::Account(target.account,loc).createDraft(msg);})==Code::Reconfirm);
        CHECK(rejects([&]{gg::Account a(target.account,loc);a.save(a.book());})==Code::Reconfirm);
        CHECK(fs::is_empty(target.drafts)&&gen::inspect(box).refs==original.refs);
        CHECK(local(*loc).writable);auto other=gg::Account(local(*loc).account,loc).createDraft(msg);
        CHECK(mail::readDraft(other).body==msg.body&&fault.hits==failures);
        fault.enabled=false;
        CHECK(b.locator()->resolve(target.account).needsReview);
        auto recovered=loc->registerMailbox(loc->confirmMailbox(target.accountId,2));
        CHECK(recovered.writable&&recovered.accountId==target.accountId&&gen::inspect(st).refs==records.refs);
        auto draft=gg::Account(recovered.account,loc).createDraft(msg);
        CHECK(mail::readDraft(draft).body==msg.body&&mail::children(target.drafts,false).size()==1);
        CHECK(manifest(b)["mailboxes"].toArray().size()==2&&b.locator()->resolve(target.account).writable);
        std::cout<<"G3 recovery="<<recovery<<" reopened="<<reopened<<" first=Uncertain resyncEIO="<<failures-1
                 <<" registrations=0 drafts=0 rules=0 recoveredSameA=1 read=1"<<std::endl;
    }
}
void approvalChanges(){
    for(bool accounts:{false,true})for(auto stage:{"before-lock","after-lock","before-managed-area-sync",
                                                  "writing-managed-completion","before-commit-link"}){
        Box b(true);auto loc=b.locator();auto healthy=loc->registerMailbox(loc->newMailbox().token,1);
        auto target=unfinished(b,2);auto confirmation=loc->confirmMailbox(target.accountId,3);
        auto file=accounts?b.y()/"accounts.json":b.manifestPath();
        const auto approved=bytes(file);auto changed=strictObject(approved);
        if(accounts)changed["unknown"]=true;else{CHECK(changed["revision"]==3);changed["revision"]=4;}
        int hits=0;
        loc=b.locator([&](const char* hook){if(!hits&&std::string_view(hook)==stage){++hits;writeDocument(file,changed);}});
        const auto code=rejects([&]{loc->registerMailbox(confirmation);});
        CHECK(code==(accounts?Code::Reconfirm:Code::Conflict));
        CHECK(hits==1&&strictObject(bytes(file))==changed);
        auto path=b.y()/"managed"/target.accountId.toStdString()/"commits";
        CHECK(!fs::exists(path)||fs::is_empty(path));
        // A damaged catalog leaves just the observed Local folder. A damaged
        // accounts file leaves the catalog readable, including both managed rows.
        const auto blocked=b.locator()->list();
        CHECK(blocked.size()==(accounts?3u:1u));
        CHECK(std::count_if(blocked.begin(),blocked.end(),[&](const auto& m){return m.account==b.root/"Local";})==1);
        for(const auto& m:blocked)CHECK(m.needsReview&&!m.writable);
        put(file,approved);
        CHECK(!b.locator()->resolve(target.account).writable);
        CHECK(b.locator()->resolve(healthy.account).writable&&local(*b.locator()).writable);
        std::cout<<"G4 change="<<(accounts?"accounts":"manifest")<<" stage="<<stage
                 <<" injections="<<hits<<" approvalRevoked=1 proof=0 writable=0"<<std::endl;
    }
}
#include "registry_generation_cases.hpp"
#include "registry_publication_cases.hpp"
#include "account_write_generation_cases.hpp"
#include "registry_recovery_review.hpp"
}
int main(int argc,char** argv){
    ::umask(0077);QCoreApplication app(argc,argv);
    try{
        branchComparison();terminalSyncFailure();invalidatedCandidates();individualRecovery();
        std::cout<<"deterministicRuntime"<<std::endl;deterministicRuntime();
        std::cout<<"observationAndCancel"<<std::endl;observationAndCancel();
        std::cout<<"registrationAndManaged"<<std::endl;registrationAndManaged();
        std::cout<<"legacyHistoryAndUndo"<<std::endl;legacyHistoryAndUndo();
        std::cout<<"interruptionRecovery"<<std::endl;interruptionRecovery();
        std::cout<<"interruptedManagedAppend"<<std::endl;interruptedManagedAppend();
        std::cout<<"changedEntities"<<std::endl;changedEntities();
        std::cout<<"invalidCandidates"<<std::endl;invalidCandidates();
        std::cout<<"strictJsonAndCorruption"<<std::endl;strictJsonAndCorruption();
        std::cout<<"schemaFailureMatrix"<<std::endl;schemaFailureMatrix();
        std::cout<<"concurrentRegistration"<<std::endl;concurrentRegistration();
        std::cout<<"changedDuringCommit"<<std::endl;changedDuringCommit();
        std::cout<<"permissionsLocksAndAtomicity"<<std::endl;permissionsLocksAndAtomicity();
        std::cout<<"completionSyncFailure"<<std::endl;completionSyncFailure();
        std::cout<<"approvalChanges"<<std::endl;approvalChanges();
        std::cout<<"registryPublicationCases"<<std::endl;registryPublicationCases();
        std::cout<<"accountWriteGenerationCases"<<std::endl;accountWriteGenerationCases();
        std::cout<<"registryRecoveryReview"<<std::endl;registryRecoveryReview();
    }
    catch(int line){std::cerr<<"account_store failed at line "<<line<<'\n';return 1;}
    catch(const Error& e){std::cerr<<"account_store registry error category "<<int(e.code)<<'\n';return 1;}
    catch(...){std::cerr<<"account_store failed\n";return 1;}
    std::cout<<"PASS account_store"<<std::endl;
}
