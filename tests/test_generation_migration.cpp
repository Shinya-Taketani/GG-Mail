#include "generation_fixture.hpp"
#include "legacy_fixture.hpp"
#include "adapters/catalog.hpp"
#include "migration.hpp"
#include <QJsonDocument>
#include <iostream>

// Arm once, after ready is linked. Match only its pinned directory, so the
// file sync and the terminal's ready sync still run through the kernel.
static struct stat syncTarget{};
static bool armed=false,injected=false;
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int fd){
    struct stat st{};
    if(armed&&!::fstat(fd,&st)&&S_ISDIR(st.st_mode)&&
       st.st_dev==syncTarget.st_dev&&st.st_ino==syncTarget.st_ino){
        injected=true;armed=false;errno=EIO;return -1;
    }
    return __real_fsync(fd);
}

namespace {
using namespace gg;
using generation_fixture::tree;
using generation_fixture::bytes;
namespace m=migration2;
using registry::Code;
using registry::Error;
using registry::StorageLocator;
#define CHECK(expr) do{if(!(expr))throw std::runtime_error("migration check failed at line "+std::to_string(__LINE__));}while(false)
const fs::path profile=".ggmail/profiles/default";
const auto k=registry::catalog::key("Local");
const std::string record="\f! r:1 t:1\r\nX-TuruKame-Charset: UTF-8\r\nSubject: New\r\nFrom: a@example.invalid\r\n"
    "X-Attach: 受信添付/file.bin\r\nX-Html: 受信HTML/page.htm\r\n\r\nbody\r\n";
struct Case {
    QTemporaryDir temporary;
    fs::path dir,source,target,config;
    Case(){
        CHECK(temporary.isValid());dir=temporary.path().toStdString();
        source=dir/"old";target=dir/"new";config=dir/"config";
        mail::initialize(source);
    }
    m::Plan plan()const{return m::plan(source,target,config);}
};
void put(const fs::path& file,const std::string& body){
    registry::io::Directory d(file.parent_path(),true);
    mail::draft_detail::Fd fd(::openat(d.fd(),file.filename().c_str(),O_WRONLY|O_CLOEXEC|O_CREAT|O_EXCL,0600));
    CHECK(::write(fd.value,body.data(),body.size())==ssize_t(body.size()));
}
void object(const fs::path& file,const Obj& data){put(file,QJsonDocument(data).toJson(QJsonDocument::Compact).toStdString());}
template<class F> bool refused(Code expected,F&& fn){
    try{fn();}catch(const Error& error){
        if(error.code!=expected)throw;
        return true;
    }
    return false;
}
void interrupt(const m::Plan& p,std::string_view stage){
    bool reached=false;
    CHECK(refused(Code::Interrupted,[&]{m::execute(p,[&](const char* point){
        if(point==stage){reached=true;throw Error(Code::Interrupted);}
    });}));
    CHECK(reached&&!fs::exists(p.target/profile/"ready.json"));
}

void freshAndLegacy(){
    Case c;
    const auto old=tree(c.source);
    {
        auto locator=std::make_shared<StorageLocator>(c.source,c.config);
        Account a(c.source/"Local",locator);
        CHECK(!a.writable()&&refused(Code::Reconfirm,[&]{a.createFolder("受信/new");}));
        CHECK(tree(c.source)==old&&!fs::exists(c.config));
    }
    mail::makeFolder(c.target);CHECK(m::detect(c.target)==m::Format::Empty);
    m::create(c.target,c.config);
    CHECK(m::detect(c.target)==m::Format::Ready&&!fs::exists(c.target/".mailfiles-v1"));
    CHECK(mail::children(c.target/"Local",true).size()==5);
    const auto inventory=m::inventory(c.target);CHECK(inventory.origins.size()==1&&inventory.origins.contains(k));
    StorageLocator locator(c.target,c.config);
    auto local=generation_fixture::local(locator);
    CHECK(!local.registered&&local.writable&&local.accountId.isEmpty()&&local.base.filename()==k.toStdString());
    auto before=tree(c.target);mail::initialize(c.target);
    CHECK(!mail::managed(c.target));
    bool blocked=false;
    try{mail::createDraft(c.target,c.target/"Local",{});}
    catch(const Error&){throw;}
    catch(const std::runtime_error& e){blocked=std::string_view(e.what())=="Invalid mail directory";}
    CHECK(blocked);
    CHECK(tree(c.target)==before&&tree(c.source)==old);
    fs::rename(c.target/"Local",c.dir/"detached");mail::makeFolder(c.target/"Local");
    const auto exchanged=tree(c.target);
    CHECK(!generation_fixture::local(locator).writable&&tree(c.target)==exchanged);
    auto foreign=c.dir/"foreign";registry::prepareDevice(foreign);
    fs::rename(local.base/"meta",c.dir/"missing");
    const auto missing=tree(c.target);
    StorageLocator other(c.target,foreign);
    CHECK(!generation_fixture::local(other).writable&&tree(c.target)==missing);
}
void resumeMixed(int count,bool reverse){
    Case c;Arr boxes;const auto oldP=uuid();QStringList ids;
    boxes.append(Obj{{"accountId",uuid()},{"legacyName","Local"},{"kind","legacy"}});
    for(int n=0;n<count;++n){
        const auto a=uuid();ids<<a;
        auto drafts=c.source/profile/"accounts"/a.toStdString()/"drafts";
        registry::io::Directory d(drafts,true,true);
        mail::Message msg;msg.subject="managed";msg.body="old";
        mail::saveDraft(drafts,msg);
        Obj row{{"accountId",a},{"kind","managed"},{"legacyName",QJsonValue::Null}};
        if(reverse)boxes.prepend(row);else boxes.append(row);
    }
    object(c.source/profile/"manifest.json",{{"format",1},{"profileId",oldP},{"revision",12},{"mailboxes",boxes}});
    const auto original=tree(c.source);
    auto plan=c.plan();CHECK(!plan.resume&&plan.profileId!=oldP&&plan.drafts==quint64(count));
    interrupt(plan,"after-managed-box");
    auto foreign=c.dir/"other";registry::prepareDevice(foreign);
    auto midway=tree(c.target);CHECK(refused(Code::Permission,[&]{m::plan(c.source,c.target,foreign);}));
    CHECK(tree(c.target)==midway);
    auto again=c.plan();CHECK(again.resume&&again.groupId==plan.groupId&&again.profileId==plan.profileId);
    m::execute(again);
    CHECK(tree(c.source)==original);
    registry::catalog::Session s(c.target,c.config);s.readDevice();
    CHECK(s.profile==plan.profileId&&s.manifest["revision"]==12&&s.manifest["mailboxes"].toArray()==boxes);
    CHECK(s.boxes.size()==size_t(count+1)&&s.origins.size()==s.boxes.size());
    StorageLocator locator(c.target,c.config);const auto listed=locator.list();
    CHECK(ids.size()==count&&listed.size()==size_t(count+1));
    for(const auto& id:ids){
        auto item=std::find_if(listed.begin(),listed.end(),[&](const auto& box){return box.accountId==id;});
        CHECK(item!=listed.end()&&item->writable&&item->managed());
        auto files=mail::children(item->drafts,false);CHECK(files.size()==1);
        auto old=c.source/files.front().lexically_relative(c.target);
        CHECK(!fs::equivalent(old,files.front())&&bytes(old)==bytes(files.front()));
    }
}
void failures(){
    Case c;auto source=c.source/"Local/受信/file.txt";put(source,record.substr(0,record.find("X-Attach:"))+"\r\nbody");
    CHECK(refused(Code::Invalid,[&]{m::plan(c.source,c.source,c.config);}));
    CHECK(refused(Code::Invalid,[&]{m::plan(c.source,c.source/"sub",c.config);}));
    auto alias=c.dir/"alias";fs::create_directory_symlink(c.source,alias);
    CHECK(refused(Code::Permission,[&]{m::plan(c.source,alias,c.config);}));
    auto prep=c.plan();interrupt(prep,"after-marker");
    CHECK(m::detect(c.target)==m::Format::Preparing&&refused(Code::Reconfirm,[&]{c.plan();}));
    c.target=c.dir/"mix";
    bool late=false;
    CHECK(refused(Code::Conflict,[&]{m::execute(c.plan(),[&](std::string_view step){
        if(step=="after-marker"){put(c.target/".mailfiles-v1","mailfiles-v1\n");late=true;}
    });}));
    CHECK(late&&m::detect(c.target)==m::Format::Blocked&&!fs::exists(c.target/profile));
    c.target=c.dir/"stop";bool changed=false;
    CHECK(refused(Code::Reconfirm,[&]{m::execute(c.plan(),[&](std::string_view step){
        if(step=="after-copy"){
            fs::rename(source,c.dir/"removed");put(source,bytes(c.dir/"removed").toStdString());changed=true;
        }
    });}));
    CHECK(changed&&!fs::exists(c.target/profile/"ready.json")&&refused(Code::Reconfirm,[&]{c.plan();}));
    c.target=c.dir/"lost";interrupt(c.plan(),"after-copy");
    auto dest=c.target/"Local/受信/file.txt";
    fs::rename(dest,c.dir/"detached");put(dest,bytes(source).toStdString());auto prior=tree(c.target);
    const auto resume=c.plan();
    CHECK(resume.resume&&refused(Code::Conflict,[&]{m::execute(resume);})&&tree(c.target)==prior);
    c.target=c.dir/"sync";
    const auto result=generation_fixture::rejected([&]{m::execute(c.plan(),[&](std::string_view step){
        if(step=="after-ready-link"){
            CHECK(!::lstat((c.target/profile).c_str(),&syncTarget));
            armed=true;
        }
    });});
    CHECK(injected&&!armed&&result==Code::Uncertain&&fs::exists(c.target/profile/"ready.json"));
    CHECK(refused(Code::Conflict,[&]{c.plan();}));
    auto contents=tree(c.target);
    m::verifyReady(c.target,c.config);
    CHECK(contents==tree(c.target)&&m::detect(c.target)==m::Format::Ready);
    c.target=c.dir/"collision";
    mail::makeFolder(c.source/".ggmail-v2.json");
    CHECK(m::detect(c.source)==m::Format::Blocked&&refused(Code::Invalid,[&]{c.plan();}));
    CHECK(!fs::exists(c.target));
}
QString stamp(const fs::path& p){
    auto v=registry::io::Directory(p).identity();return v.device+"-"+v.inode;
}
void history(){
    Case c;
    auto local=c.source/"Local",base=c.source/profile/"accounts"/k.toStdString();
    put(local/"受信添付/file.bin",std::string("data\0",5));put(local/"受信HTML/page.htm","<p>test</p>");
    put(local/"受信/file.txt",record+record);mail::makeFolder(local/"受信/Billing");
    mail::Message draft;draft.subject="draft";draft.body="test";mail::saveDraft(local/"草稿",draft);
    Source source{"Local","New\n\t\"From:\" が \"a\" を含む\n\t→ \"Billing\"に移動する\n",{}};
    auto parsed=parse(source.bytes,{"受信","受信/Billing"},"UTF-8");
    Migration import({},source,parsed);auto older=import.candidate();auto first=uuid(),second=uuid();
    older["format"]=1;older["version"]=first;older["previous"]="";older["owner"]="Local";
    older["bindings"]=Obj{{"受信/Billing",stamp(local/"受信/Billing")}};
    older["autoIn"]=true;
    auto newer=older;newer["version"]=second;newer["previous"]=first;
    auto rule=older["rules"].toArray().first().toObject();rule["name"]="renamed";newer["rules"]=Arr{rule};
    object(base/"rules"/first.toStdString()/"rules.json",older);
    object(base/"rules"/second.toStdString()/"rules.json",newer);
    object(base/"rules/current.json",{{"version",second}});
    auto virtualId=uuid();object(base/"folders.json",{{"受信/Virtual",virtualId}});
    auto origin=hash(QString("受信/file.txt").toUtf8()+'\0'+hash(QByteArray::fromStdString(record)).toUtf8()+":1");
    auto run=uuid(),copy=uuid();
    Obj item{{"source","受信/file.txt"},{"folder","受信/Virtual"},{"origin",origin}};
    Obj items{{copy,item}};
    Obj state{{"format",1},{"owner","Local"},{"version",run},{"seen",Obj{{"event",run}}},{"items",items},
        {"undo",Obj{{"run",run},{"rules",second},{"before",Obj{{copy,QJsonValue::Null}}},{"after",items}}}};
    object(base/"state.json",state);
    auto before=tree(c.source);auto p=c.plan();
    CHECK(p.rules==2&&p.messages==3&&p.drafts==1&&p.html==2&&p.attachments==2&&p.states==1&&p.undos==1);
    int confirmations=0;
    p.confirmBindings=[&](const QStringList& summary){++confirmations;return summary.size()==1;};
    m::execute(p);CHECK(confirmations==1&&tree(c.source)==before);
    auto inv=m::inventory(c.target);
    CHECK(inv.rules.at(k).size()==2);
    auto loc=std::make_shared<StorageLocator>(c.target,c.config);
    Account a(c.target/"Local",loc);
    CHECK(a.writable()&&a.history().size()==3&&a.book(first)==older&&a.book(second)==newer);
    CHECK(a.state()==state&&a.folders()["受信/Virtual"]==virtualId);
    CHECK(!a.book()["autoIn"].toBool()&&!a.book()["autoOut"].toBool());
    CHECK(a.book()["bindings"].toObject()["受信/Billing"]==stamp(a.account/"受信/Billing"));
    int errors=0;auto rows=a.rows({"受信",false},errors);
    CHECK(!errors&&rows.size()==2&&rows[1].id==origin&&rows[0].id!=origin);
    CHECK(a.rows({"受信/Virtual",false},errors).size()==1&&!errors);
    auto prior=a.book()["version"].toString();
    a.save(a.book(),first,a.confirmChange());
    auto restored=a.book();
    CHECK(restored["previous"]==prior&&restored["rules"]==older["rules"]&&!restored["autoIn"].toBool());
    const auto id=restored["version"].toString();
    CHECK(registry::uuid4(id)&&id!=first&&id!=second&&id!=prior&&!restored["autoOut"].toBool());
    CHECK(a.book(first)==older&&a.book(second)==newer&&restored["owner"]==older["owner"]);
    CHECK(a.state()==state&&a.folders()["受信/Virtual"]==virtualId&&a.history().size()==4);
    CHECK(Migration(restored,source,parsed).identical);
    auto last=generation::inspect(generation_fixture::stream(a)).head();
    CHECK(last["kind"]=="restore"&&last["restoredFrom"].toObject()["type"]=="importedRule");
    CHECK(last["restoredFrom"].toObject()["ref"].toObject()==inv.rules.at(k).at(first));
    auto preserved=tree(c.target);
    auto archive=c.dir/"backup";m::backup(c.target,archive);
    CHECK(tree(c.target)==preserved&&!fs::exists(archive/"mail/installation.json"));
    auto to=m::plan(archive,c.dir/"rebuilt",c.dir/"another");
    CHECK(to.restore&&to.profileId!=p.profileId&&to.rules==4);
    to.confirmBindings=p.confirmBindings;m::execute(to);
    CHECK(confirmations==2&&tree(c.target)==preserved);
    Account b(to.target/"Local",std::make_shared<StorageLocator>(to.target,to.config));
    CHECK(b.writable()&&b.state()==state&&b.history().size()==5&&b.book(first)==older);
    for(const auto& n:{"受信/file.txt","受信添付/file.bin","受信HTML/page.htm"}){
        CHECK(bytes(b.account/n)==bytes(local/n)&&!fs::equivalent(b.account/n,local/n));
    }
    CHECK(b.undo(b.confirmUndo())==1&&b.state()["items"].toObject().isEmpty());
    CHECK(!b.state().contains("undo")&&b.state()["seen"]==state["seen"]&&a.state()==state);
    CHECK(tree(c.source)==before&&mail::managed(c.source));
    CHECK(mail::readFolder({local,local/"受信"}).messages.size()==2);
    put(archive/"mail/extra","changed");
    CHECK(refused(Code::Invalid,[&]{m::plan(archive,c.dir/"bad",c.config);}));
}
}
int main(int argc,char** argv){
    QCoreApplication app(argc,argv);
    try{
        freshAndLegacy();failures();
        for(int n=1;n<=3;++n)for(bool reverse:{false,true})resumeMixed(n,reverse);
        std::cout<<"G1-07 fresh, read-only legacy, replacement, interruption and mixed 1..3 forward/reverse passed\n";
        history();
        std::cout<<"G1-08 old marker, dual records, attachment, HTML, drafts, two imported rules, restore and undo passed\n";
    }catch(const Error& e){std::cerr<<"migration registry code "<<int(e.code)<<'\n';return 1;}
    catch(const std::exception& e){std::cerr<<e.what()<<'\n';return 2;}
}
