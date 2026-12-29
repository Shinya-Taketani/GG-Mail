#include "legacy_fixture.hpp"
#include "application/storage_locator.hpp"
#include "adapters/registry_io.hpp"
#include "filestore.hpp"
#include "account_write_review.hpp"
#include "registry_review_cases.hpp"
#include "atomic_registry_review.hpp"
#include "read_snapshot_review.hpp"
#include "final_boundary_review.hpp"
#include <QCoreApplication>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <fstream>
#include <iostream>
#include <csignal>
#include <future>
#include <sys/resource.h>
#include <sys/wait.h>

using namespace gg::registry;
namespace {
#define CHECK(x) do { if(!(x)) throw __LINE__; } while(false)
struct Box {
    QTemporaryDir temp;
    fs::path parent,root,config;
    Box(){CHECK(temp.isValid());parent=temp.path().toStdString();root=parent/"mail";config=parent/"config/gg-mail";mail::initialize(root);}
    std::shared_ptr<StorageLocator> locator(Checkpoint hook={}){return std::make_shared<StorageLocator>(root,config,newId,std::move(hook));}
    fs::path d() const {return root/".ggmail/profiles/default";}
};
QByteArray bytes(const fs::path& p){auto b=mail::draft_detail::readFile(p,5*1024*1024);return QByteArray(b.data(),qsizetype(b.size()));}
void put(const fs::path& p,const QByteArray& b){std::ofstream f(p,std::ios::binary);f.write(b.constData(),b.size());f.close();CHECK(bool(f));}
template<class F> Code rejects(F f){try{f();}catch(const Error& e){return e.code;}throw __LINE__;}
template<class F> void refuses(F f){bool refused=false;try{f();}catch(...){refused=true;}CHECK(refused);}
Mailbox local(StorageLocator& l){for(auto m:l.list())if(m.legacyName==std::optional<std::string>("Local"))return m;throw __LINE__;}
QJsonObject manifest(const Box& b){return strictObject(bytes(b.d()/"manifest.json"));}

void deterministicRuntime(){
    CHECK(!mail::runtime::injectedTime());
    {
        auto counter=std::make_shared<std::atomic<qulonglong>>(0);
        auto sources=std::make_shared<mail::runtime::Sources>(mail::runtime::Sources{
            [counter]{return QString("00000000-0000-4000-8000-%1").arg(counter->fetch_add(1)+1,12,16,QChar('0')).toStdString();},
            []{return std::time_t(946684800);}});
        mail::runtime::Scope scope(sources);
        refuses([&]{mail::runtime::Scope duplicate(sources);});
        const auto worker=std::async(std::launch::async,[]{return gg::uuid();}).get();CHECK(uuid4(worker));
        Box b;auto loc=b.locator();gg::Account legacy(b.root/"Local",loc);
        mail::Message m;m.subject="Synthetic";m.body="Clock and ID sources";
        const auto first=legacy.createDraft(m),second=legacy.createDraft(m);
        CHECK(first!=second&&bytes(first).contains("Date: Sat, 01 Jan 2000 00:00:00 +0000\r\n"));
        const auto draftId=first.stem().native().substr(6);
        CHECK(draftId.size()==32&&draftId.find_first_not_of("0123456789ABCDEF")==std::string::npos);
        auto book=legacy.book();legacy.save(book);CHECK(legacy.book()["time"]=="2000-01-01T00:00:00.000Z");
        const auto saved=loc->registerMailbox(local(*loc).token,0);CHECK(uuid4(saved.accountId));
        const auto managed=loc->registerMailbox(loc->newMailbox().token,1);
        const auto draft=gg::Account(managed.account,loc).createDraft(m);
        CHECK(bytes(draft).contains("Date: Sat, 01 Jan 2000 00:00:00 +0000\r\n"));
        CHECK(mail::readDraft(draft).body==m.body);
    }
    CHECK(!mail::runtime::injectedId()&&!mail::runtime::injectedTime());
}

void observationAndCancel(){
    Box b;auto loc=b.locator();CHECK(loc->view().revision==0&&!loc->view().needsReview);
    const auto first=local(*loc);CHECK(!first.registered&&uuid4(first.token));
    CHECK(local(*loc).token==first.token&&mail::folders(b.root).size()==5);
    {auto staged=loc->newMailbox();CHECK(uuid4(staged.token));}
    gg::Account a(first.account,loc);CHECK(a.folders().size()==5&&a.book()["rules"].toArray().isEmpty());
    gg::Job job;CHECK(a.trial({"受信"},a.book(),job).items.isEmpty());
    CHECK(!fs::exists(b.root/".ggmail")&&!fs::exists(b.config));
    const auto raw=b.parent/"unmarked";fs::create_directories(raw/"Old/受信");StorageLocator ro(raw,b.config);
    CHECK(!ro.list().front().writable);rejects([&]{ro.registerMailbox(ro.list().front().token,0);});
    CHECK(!fs::exists(raw/".ggmail")&&!fs::exists(b.config));
}
void registrationAndManaged(){
    Box b;auto loc=b.locator();const auto old=local(*loc);
    const auto registered=loc->registerMailbox(old.token,0);
    CHECK(registered.registered&&registered.writable&&uuid4(registered.accountId)&&uuid4(registered.profileId));
    CHECK(registered.base==b.d()/"accounts"/gg::hash(QByteArray("Local")).toStdString());
    CHECK(loc->list().size()==1&&loc->view().revision==1);
    auto restart=b.locator();auto again=restart->registerMailbox(registered.accountId,1);
    CHECK(again.accountId==registered.accountId&&again.profileId==registered.profileId);
    const auto candidate=restart->newMailbox();CHECK(!fs::exists(b.root/candidate.token.toStdString()));
    const auto fresh=restart->registerMailbox(candidate.token,1);
    CHECK(fresh.managed()&&fresh.owner==fresh.accountId&&fresh.writable&&fresh.accountId!=registered.accountId);
    CHECK(!fs::exists(fresh.account)&&fs::is_directory(fresh.drafts));
    gg::Account a(fresh.account,restart);CHECK(a.folders().size()==5);
    mail::Message m;m.subject="Synthetic draft";m.body="test";
    const auto file=a.createDraft(m);CHECK(file.parent_path()==fresh.drafts);
    int errors=0;CHECK(a.rows({"草稿"},errors).size()==1&&errors==0);
    auto empty=a.book();a.save(empty);CHECK(a.book()["owner"]==fresh.accountId);
    a.createFolder("受信/Example");CHECK(a.folders().contains("受信/Example"));
    CHECK(local(*restart).accountId==registered.accountId&&restart->list().size()==2);
    const auto y=b.config/"profiles"/fresh.profileId.toStdString();
    const auto accounts=strictObject(bytes(y/"accounts.json"));CHECK(accounts["revision"]==0&&accounts["accounts"].toArray().isEmpty());
    struct stat s{};for(const auto& p:{b.d(),b.config,y,fresh.drafts}){CHECK(!::stat(p.c_str(),&s)&&(s.st_mode&0777)==0700);}
    for(const auto& p:{b.d()/"manifest.json",b.config/"installation.json",y/"binding.json",y/"accounts.json",y/("managed-"+fresh.accountId.toStdString()+".json")})CHECK(!::stat(p.c_str(),&s)&&(s.st_mode&0777)==0600);
    CHECK(rejects([&]{restart->registerMailbox(fresh.accountId,0);})==Code::Conflict);
    fs::create_directories(fresh.account/"受信");
    for(const auto& box:restart->list())if(box.account==fresh.account)CHECK(box.needsReview&&!box.writable);
    CHECK(rejects([&]{restart->resolve(fresh.account);})==Code::Reconfirm);
}
void legacyHistoryAndUndo(){
    Box b;auto loc=b.locator();gg::Account a(b.root/"Local",loc);
    const auto file=a.account/"受信/synthetic.txt";
    put(file,"\f! r:1\r\nFrom: billing@example.invalid\r\nSubject: Bill\r\n\r\nSynthetic\r\n");
    const auto original=bytes(file);a.createFolder("受信/Billing");
    auto parsed=gg::parse("Bill\n\t\"From:\" が \"billing@example.invalid\" を含む\n\t→ \"Billing\"に移動する\n",a.folders().keys());
    CHECK(parsed.error.isEmpty()&&parsed.rules.size()==1);auto rules=a.book();rules["rules"]=parsed.rules;a.save(rules);
    gg::Job job;const auto plan=a.trial({"受信"},a.book(),job);CHECK(plan.changed==1);CHECK(a.apply(plan,job).committed==1);
    const auto state=bytes(a.base/"state.json"),folderData=bytes(a.base/"folders.json");const auto history=a.history();const auto base=a.base;
    int errors=0;const auto rows=a.rows({"受信/Billing"},errors);CHECK(rows.size()==1&&!errors);const auto mailId=rows[0].id;
    const auto selected=loc->registerMailbox(local(*loc).token,0);auto restart=b.locator();gg::Account reopened(selected.account,restart);
    CHECK(!a.writable()); // An editor opened before registration must refresh its identity.
    CHECK(reopened.base==base&&reopened.history()==history&&reopened.book()["owner"]=="Local");
    CHECK(bytes(base/"state.json")==state&&bytes(base/"folders.json")==folderData&&bytes(file)==original);
    CHECK(reopened.rows({"受信/Billing"},errors).front().id==mailId);
    CHECK(reopened.undo()==1&&reopened.rows({"受信"},errors).size()==1&&bytes(file)==original);
}
void interruptionRecovery(){
    for(bool managed:{false,true})for(const auto stop:{"after-manifest","after-accounts","before-binding","after-binding"}){
        Box b;const auto pid=::fork();CHECK(pid>=0);
        if(!pid){try{auto loc=b.locator([&](const char* stage){if(std::string(stage)==stop)::_exit(77);});
            auto target=managed?loc->newMailbox():local(*loc);loc->registerMailbox(target.token,0);::_exit(2);}catch(...){::_exit(3);}}
        int result=0;CHECK(::waitpid(pid,&result,0)==pid&&WIFEXITED(result)&&WEXITSTATUS(result)==77);
        const auto doc=manifest(b);const auto record=doc["mailboxes"].toArray().first().toObject();
        const auto a=record["accountId"].toString(),p=doc["profileId"].toString();auto restart=b.locator();
        if(managed||std::string(stop)!="after-binding"){CHECK(restart->view().needsReview);CHECK(rejects([&]{restart->registerMailbox(a,1);})==Code::Reconfirm);}
        auto repaired=restart->registerMailbox(restart->confirmMailbox(a,1));CHECK(repaired.accountId==a&&repaired.profileId==p&&repaired.writable);
        CHECK(manifest(b)["mailboxes"].toArray().size()==1&&restart->view().revision==1);
        auto twice=restart->registerMailbox(a,1,true);CHECK(twice.accountId==a&&twice.profileId==p);
    }
}
void interruptedManagedAppend(){
    for(const auto stop:{"after-manifest","after-accounts","before-binding","after-binding"}){
        Box b;auto loc=b.locator();loc->registerMailbox(local(*loc).token,0);
        const auto pid=::fork();CHECK(pid>=0);
        if(!pid){try{auto child=b.locator([&](const char* stage){if(std::string(stage)==stop)::_exit(77);});
            auto target=child->newMailbox();child->registerMailbox(target.token,1);::_exit(2);}catch(...){::_exit(3);}}
        int result=0;CHECK(::waitpid(pid,&result,0)==pid&&WIFEXITED(result)&&WEXITSTATUS(result)==77);
        auto restart=b.locator();CHECK(restart->view().needsReview);
        const auto a=manifest(b)["mailboxes"].toArray().last().toObject()["accountId"].toString();
        const auto stable=bytes(b.d()/"manifest.json");auto extra=restart->newMailbox();
        CHECK(rejects([&]{restart->registerMailbox(extra.token,2,true);})==Code::Reconfirm);
        CHECK(rejects([&]{restart->registerMailbox(local(*restart).accountId,2,true);})==Code::Reconfirm);
        CHECK(bytes(b.d()/"manifest.json")==stable);
        CHECK(rejects([&]{restart->registerMailbox(a,2);})==Code::Reconfirm);
        auto recovered=restart->registerMailbox(restart->confirmMailbox(a,2));CHECK(recovered.writable&&recovered.accountId==a&&restart->view().revision==2);
        CHECK(manifest(b)["mailboxes"].toArray().size()==2);
    }
}
void changedEntities(){
    Box b;auto loc=b.locator();const auto saved=loc->registerMailbox(local(*loc).token,0);
    const auto y=b.config/"profiles"/saved.profileId.toStdString();const auto binding=bytes(y/"binding.json");
    const auto clone=b.parent/"clone";fs::copy(b.root,clone,fs::copy_options::recursive);
    StorageLocator copied(clone,b.config);CHECK(copied.view().needsReview&&!copied.list().front().writable);
    rejects([&]{copied.registerMailbox(saved.accountId,1,true);});CHECK(bytes(y/"binding.json")==binding);
    fs::rename(b.root/"Local",b.root/"Local-old");fs::create_directories(b.root/"Local/受信");
    CHECK(loc->view().needsReview);rejects([&]{loc->registerMailbox(saved.accountId,1,true);});CHECK(bytes(y/"binding.json")==binding);
    fs::rename(b.root,b.parent/"original");mail::initialize(b.root);
    CHECK(loc->view().needsReview);rejects([&]{loc->registerMailbox(saved.accountId,1,true);});
}
void invalidCandidates(){
    Box b;auto loc=b.locator();fs::create_directories(b.root/"Office/受信");fs::create_directories(b.root/"office/受信");
    fs::create_directories(b.root/"CON/受信");fs::create_directories(b.root/".GGMAIL/受信");
    fs::create_directories(b.root/fs::path(std::string("bad\xff",4)));
    fs::create_directory_symlink(b.root/"Local",b.root/"linked");
    const auto list=loc->list();CHECK(list.size()==3);
    for(auto m:list)if(m.legacyName!=std::optional<std::string>("Local")){CHECK(m.needsReview);rejects([&]{loc->registerMailbox(m.token,0);});}
    CHECK(!fs::exists(b.root/".ggmail")&&!fs::exists(b.config));
    fs::remove_all(b.root/"Office");fs::remove_all(b.root/"office");
    fs::create_directories(b.root/fs::path("Caf\xc3\xa9")/"受信");fs::create_directories(b.root/fs::path("Cafe\xcc\x81")/"受信");
    for(auto m:loc->list())if(m.legacyName!=std::optional<std::string>("Local"))CHECK(m.needsReview);
    rejects([&]{StorageLocator bad(b.parent/"linked-root",b.config);});
    fs::create_directory_symlink(b.root,b.parent/"root-link");rejects([&]{StorageLocator bad(b.parent/"root-link",b.config);});
}
void strictJsonAndCorruption(){
    for(const QByteArray bad:{QByteArray("{\"a\":1,\"a\":2}"),QByteArray("{\"a\":1,\"\\u0061\":2}"),
        QByteArray("{\"o\":[{\"x\":1,\"\\u0078\":2}]}"),QByteArray("{\"x\":\"\\ud800\"}"),QByteArray("{\"x\":\"\xc0\xaf\"}"),
        QByteArray("{\"x\":01}"),QByteArray("{\"x\":true,}"),QByteArray(4*1024*1024+1,' '),QByteArray("[]")})rejects([&]{strictObject(bad);});
    CHECK(strictObject("{\"text\":\"\\ud83d\\ude03\",\"a\":[null,true,1.2]}").size()==2);
    Box b;auto loc=b.locator();auto saved=loc->registerMailbox(local(*loc).token,0);
    const auto original=bytes(b.d()/"manifest.json");auto bad=strictObject(original);bad["unknown"]=1;put(b.d()/"manifest.json",QJsonDocument(bad).toJson());
    CHECK(loc->view().needsReview);rejects([&]{loc->registerMailbox(saved.accountId,1,true);});CHECK(bytes(b.d()/"manifest.json")!=original);
    put(b.d()/"manifest.json",original);
    fs::remove(b.config/"installation.json");CHECK(loc->view().needsReview);rejects([&]{loc->registerMailbox(saved.accountId,1,true);});CHECK(!fs::exists(b.config/"installation.json"));
    Box unbound;io::Directory config(unbound.config,true,true);
    config.write("installation.json",{{"format",1},{"installationId",newId()}},{});
    fs::remove(unbound.config/"installation.json");auto retry=unbound.locator();
    CHECK(rejects([&]{retry->registerMailbox(local(*retry).token,0);})==Code::Reconfirm);
    CHECK(!fs::exists(unbound.config/"installation.json")&&!fs::exists(unbound.d()/"manifest.json"));
}
void schemaFailureMatrix(){
    const std::vector<std::function<void(QJsonObject&)>> corrupt={
        [](auto& o){o["format"]=2;},[](auto& o){o["revision"]=0;},
        [](auto& o){o["format"]=true;},[](auto& o){o["revision"]="1";},[](auto& o){o.remove("profileId");},
        [](auto& o){o["revision"]=2147483648.0;},[](auto& o){o["profileId"]=o["profileId"].toString().toUpper();},
        [](auto& o){auto a=o["mailboxes"].toArray();a.append(a.first());o["mailboxes"]=a;},
        [](auto& o){QJsonArray a;auto value=o["mailboxes"].toArray().first();for(int i=0;i<1025;++i)a.append(value);o["mailboxes"]=a;},
        [](auto& o){auto a=o["mailboxes"].toArray();auto m=a[0].toObject();m["legacyName"]="../Local";a[0]=m;o["mailboxes"]=a;},
        [](auto& o){auto a=o["mailboxes"].toArray();auto m=a[0].toObject();m["extra"]=true;a[0]=m;o["mailboxes"]=a;},
        [](auto& o){auto a=o["mailboxes"].toArray();auto m=a[0].toObject();m["kind"]="managed";a[0]=m;o["mailboxes"]=a;},
    };
    for(const auto& change:corrupt){
        Box b;auto loc=b.locator();auto saved=loc->registerMailbox(local(*loc).token,0);
        auto o=manifest(b);change(o);put(b.d()/"manifest.json",QJsonDocument(o).toJson());const auto bad=bytes(b.d()/"manifest.json");
        CHECK(loc->view().needsReview);rejects([&]{loc->registerMailbox(saved.accountId,1,true);});CHECK(bytes(b.d()/"manifest.json")==bad);
    }
    for(const auto kind:{"binding-root","binding-legacy","binding-profile","accounts-revision","accounts-unknown","installation-format"}){
        Box b;auto loc=b.locator();auto saved=loc->registerMailbox(local(*loc).token,0);const auto good=bytes(b.d()/"manifest.json");
        const auto y=b.config/"profiles"/saved.profileId.toStdString();fs::path file;
        const std::string which=kind;
        if(which.starts_with("binding"))file=y/"binding.json";
        else if(which.starts_with("accounts"))file=y/"accounts.json";
        else file=b.config/"installation.json";
        auto o=strictObject(bytes(file));
        if(which=="binding-root"){auto r=o["root"].toObject();r["inode"]="0";o["root"]=r;}
        if(which=="binding-legacy"){auto a=o["legacy"].toArray();auto l=a[0].toObject();l["inode"]="0";a[0]=l;o["legacy"]=a;}
        if(which=="binding-profile")o["profileId"]=newId();
        if(which=="accounts-revision")o["revision"]=1;
        if(which=="accounts-unknown")o["unknown"]=true;
        if(which=="installation-format")o["format"]=2;
        put(file,QJsonDocument(o).toJson());const auto bad=bytes(file);
        CHECK(loc->view().needsReview);rejects([&]{loc->registerMailbox(saved.accountId,1,true);});CHECK(bytes(file)==bad&&bytes(b.d()/"manifest.json")==good);
    }
    Box b;int count=0;StorageLocator deterministic(b.root,b.config,[&]{++count;return QString("00000000-0000-4000-8000-%1").arg(count,12,10,QChar('0'));});
    auto selected=deterministic.registerMailbox(local(deterministic).token,0);CHECK(uuid4(selected.profileId)&&uuid4(selected.accountId));
    const auto last=selected.accountId;
    StorageLocator repeated(b.root,b.config,[=]{return last;});rejects([&]{repeated.newMailbox();repeated.newMailbox();});
}
void concurrentRegistration(){
    for(bool managed:{false,true}){
        Box b;int ready[2],gate[2][2];CHECK(!::pipe(ready)&&!::pipe(gate[0])&&!::pipe(gate[1]));pid_t children[2];
        for(int i=0;i<2;++i){children[i]=::fork();CHECK(children[i]>=0);
            if(!children[i]){try{
                auto loc=b.locator([&](const char* stage){if(std::string(stage)=="before-lock"){
                    char signal='r';if(::write(ready[1],&signal,1)!=1||::read(gate[i][0],&signal,1)!=1)::_exit(3);}});
                auto target=managed?loc->newMailbox():local(*loc);loc->registerMailbox(target.token,0);::_exit(0);
            }catch(const Error& e){::_exit(e.code==Code::Conflict?12:4);}catch(...){::_exit(5);}}
        }
        char signal;CHECK(::read(ready[0],&signal,1)==1&&::read(ready[0],&signal,1)==1);
        CHECK(::write(gate[0][1],"g",1)==1);int first=0;CHECK(::waitpid(children[0],&first,0)==children[0]&&WIFEXITED(first)&&WEXITSTATUS(first)==0);
        const auto before=bytes(b.d()/"manifest.json");CHECK(::write(gate[1][1],"g",1)==1);
        int second=0;CHECK(::waitpid(children[1],&second,0)==children[1]&&WIFEXITED(second)&&WEXITSTATUS(second)==12);
        CHECK(bytes(b.d()/"manifest.json")==before&&manifest(b)["mailboxes"].toArray().size()==1);
        for(int fd:{ready[0],ready[1],gate[0][0],gate[0][1],gate[1][0],gate[1][1]})::close(fd);
    }
}
void changedDuringCommit(){
    for(const auto boundary:{"before-rename","after-manifest","before-binding"}){
        Box b;auto first=b.locator();auto saved=first->registerMailbox(local(*first).token,0);
        const auto bindingFile=b.config/"profiles"/saved.profileId.toStdString()/"binding.json";
        const auto binding=bytes(bindingFile);bool swapped=false;
        auto loc=b.locator([&](const char* stage){if(!swapped&&std::string(stage)==boundary){
            fs::rename(b.root/"Local",b.root/"held");fs::create_directories(b.root/"Local/受信");swapped=true;}});
        auto target=loc->newMailbox();rejects([&]{loc->registerMailbox(target.token,1);});
        CHECK(swapped&&bytes(bindingFile)==binding&&loc->view().needsReview);
    }
}
void permissionsLocksAndAtomicity(){
    Box b;io::Directory dir(b.d(),true,true);const auto path=b.d()/"sample.json";
    dir.write("sample.json",{{"format",1}},{});const auto old=bytes(path);
    for(const auto stage:{"before-write","before-file-sync","before-rename","after-rename","before-dir-sync"}){
        put(path,old);const auto code=rejects([&]{dir.write("sample.json",{{"format",2}},old,[&](const char* p){if(std::string(p)==stage)throw Error(Code::Interrupted);});});
        const bool after=std::string(stage)=="after-rename"||std::string(stage)=="before-dir-sync";
        CHECK(code==(after?Code::Uncertain:Code::Interrupted));CHECK((bytes(path)==old)==!after);
    }
    fs::create_hard_link(path,b.d()/"hard.json");rejects([&]{dir.read("sample.json");});fs::remove(b.d()/"hard.json");
    ::chmod(path.c_str(),0644);CHECK(rejects([&]{dir.read("sample.json");})==Code::Permission);::chmod(path.c_str(),0600);
    fs::create_symlink(path,b.d()/"link.json");rejects([&]{dir.read("link.json");});
    CHECK(!::mkfifo((b.d()/"pipe.json").c_str(),0600));rejects([&]{dir.read("pipe.json");});
    {io::WriteLock held(dir);auto loc=b.locator();CHECK(rejects([&]{loc->registerMailbox(local(*loc).token,0);})==Code::Busy);}
    CHECK(!fs::exists(b.d()/"manifest.json"));
    const auto badParent=b.parent/"writable";fs::create_directory(badParent);::chmod(badParent.c_str(),0777);
    rejects([&]{io::Directory bad(badParent/"child",true,true);});CHECK(!fs::exists(badParent/"child"));
    put(path,old);const auto pid=::fork();CHECK(pid>=0);
    if(!pid){::signal(SIGXFSZ,SIG_IGN);struct rlimit limit{1,1};if(::setrlimit(RLIMIT_FSIZE,&limit))::_exit(2);
        try{dir.write("sample.json",{{"format",3}},old);::_exit(3);}catch(const Error& e){::_exit(e.code==Code::Io?0:4);}catch(...){::_exit(5);}}
    int status=0;CHECK(::waitpid(pid,&status,0)==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0&&bytes(path)==old);
}
}
int main(int argc,char** argv){
    ::umask(0077);QCoreApplication app(argc,argv);
    try{review_account_write::run();registry_review_cases::runAll();atomic_registry_review::run();read_snapshot_review::run();final_boundary_probe::run();deterministicRuntime();observationAndCancel();registrationAndManaged();legacyHistoryAndUndo();interruptionRecovery();interruptedManagedAppend();changedEntities();invalidCandidates();strictJsonAndCorruption();schemaFailureMatrix();concurrentRegistration();changedDuringCommit();permissionsLocksAndAtomicity();}
    catch(int line){std::cerr<<"account_store failed at line "<<line<<'\n';return 1;}
    catch(const Error& e){std::cerr<<"account_store registry error category "<<int(e.code)<<'\n';return 1;}
    catch(...){std::cerr<<"account_store failed\n";return 1;}
    std::cout<<"PASS account_store: observation, registration, stable identities, legacy undo, restart, isolation and failures\n";
}
