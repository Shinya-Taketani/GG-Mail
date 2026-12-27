#include "filestore.hpp"
#include <QTemporaryDir>
#include <sys/file.h>
#include <sys/resource.h>
#include <chrono>
#include <future>
#include <iostream>

// Artificial, local mail only. Use the same managed-root marker as the importer.
namespace {
using namespace gg;
#define CHECK(x) do { if (!(x)) throw std::runtime_error("check failed at line " + std::to_string(__LINE__)); } while(false)
template<class F> bool refused(F f) {
    try { f(); }
    catch (const std::exception&) { return true; }
    return false;
}
const std::string first = "\f! r:1 t:1\r\nX-TuruKame-Charset: UTF-8\r\nSubject: 見積書\r\n"
                          "From: Test <team@example.invalid>\r\nReply-To: reply@example.invalid\r\n"
                          "X-Attach: 受信添付/test.bin\r\n\r\n本文\r\n";
const std::string sent = "\f! w:1 t:2\r\nX-TuruKame-Charset: UTF-8\r\nSubject: 見積書\r\n"
                         "Reply-To: reply@example.invalid\r\n\r\nSent message\r\n";
const std::string other = "\f! r:2 t:3\r\nSubject: Other\r\n\r\nNo match\r\n";
const Query inbox{"受信",false,{}};
const Query recursive{"受信",true,{}};

void writeMock(const fs::path& p, const std::string& text) {
    fs::create_directories(p.parent_path());
    std::ofstream out(p, std::ios::binary);
    out << text;
    out.close();
    CHECK(out.good());
}
Obj rule() {
    return {{"name","Reply rule"},{"id",uuid()},{"direction","both"},{"mode","both"},
            {"enabled",true},{"next",false},
            {"condition",Obj{{"field","reply-to"},{"op","eq"},{"value","reply@example.invalid"}}},
            {"actions",Arr{Obj{{"type","move"},{"value","受信/見積"}},
                           Obj{{"type","copy"},{"value","受信/控え"}},
                           Obj{{"type","mark"},{"value","1"}},
                           Obj{{"type","memo"},{"value","要返答"}}}}};
}
QList<Row> load(const Account& a, QString folder="受信") {
    int errors = 0;
    auto result = a.rows({folder,false,{}},errors);
    CHECK(!errors);
    return result;
}
Preview preview(const Account& a, const Query& q) {
    Job job;
    auto p=a.trial(q,a.book(),job);
    CHECK(!p.cancelled && job.count==job.total);
    return p;
}
void fixture(const fs::path& account) {
    writeMock(account/"受信添付/test.bin", "fixture-bytes");
    writeMock(account/"受信/inbox.txt", first+first+other);
    writeMock(account/"受信/既存/old.txt",first);
    writeMock(account/"送信済み/sent.txt",sent);
    fs::create_directories(account/"受信/見積");
    fs::create_directories(account/"受信/控え");
}
void verifySource(const Account& a) {
    CHECK(mail::draft_detail::readFile(a.account/"受信/inbox.txt",4096)==first+first+other);
    CHECK(mail::draft_detail::readFile(a.account/"受信添付/test.bin",4096)=="fixture-bytes");
    CHECK(mail::draft_detail::readFile(a.account/"送信済み/sent.txt",4096)==sent);
    CHECK(fs::is_empty(a.account/"受信/見積"));
    CHECK(fs::is_empty(a.account/"受信/控え"));
}

void manual(const Account& a, const Account& b) {
    const auto root=a.account.parent_path();
    auto book=a.book();
    CHECK(book["rules"].toArray().isEmpty() && !book["autoIn"].toBool() && !book["autoOut"].toBool());
    book["rules"]=Arr{rule()};
    Job job;
    const auto proposed=a.trial(inbox,book,job);
    CHECK(proposed.matched==2 && proposed.items.size()==3 && proposed.changed==2);
    CHECK(!fs::exists(root/".ggmail"));
    verifySource(a);
    a.save(book);
    CHECK(!fs::exists(a.base/"state.json"));
    CHECK(a.history().size()==1 && b.history().isEmpty() && a.base!=b.base);
    const auto rows=load(a);
    CHECK(rows.size()==3 && rows[0].id!=rows[1].id); // identical messages, different occurrence
    CHECK(preview(a,recursive).matched==3);
    Query selection=inbox;
    selection.ids.insert(rows[1].id);
    const auto one=preview(a,selection);
    CHECK(one.changed==1 && one.items.size()==1 && one.items[0].id==rows[1].id);
    CHECK(refused([&]{ a.apply(proposed,job); })); // approval changed the generation
    auto forged=one;
    forged.items[0].plan.after["folder"]="ゴミ箱";
    CHECK(refused([&]{ a.apply(forged,job); }));
    Job cancelled;
    cancelled.cancel=true;
    CHECK(a.trial(recursive,a.book(),cancelled).cancelled);
    CHECK(a.apply(one,cancelled).cancelled && a.state().isEmpty());
    CHECK(a.apply(one,job).committed==1);
    CHECK(refused([&]{ a.apply(one,job); }));
    Account reopened(a.account);
    const auto current=load(reopened), moved=load(reopened,"受信/見積"), copies=load(reopened,"受信/控え");
    CHECK(current.size()==2 && current[0].id==rows[0].id);
    CHECK(moved.size()==1 && moved[0].id==rows[1].id && moved[0].state["mark"].toBool());
    CHECK(copies.size()==1 && copies[0].id!=moved[0].id && copies[0].state["memo"]=="要返答");
    CHECK(copies[0].msg.body==rows[1].msg.body && copies[0].msg.attachments==rows[1].msg.attachments);
    CHECK(copies[0].msg.attachments.size()==1 && !copies[0].msg.missing);
    CHECK(load(b).size()==3 && b.state().isEmpty() && b.book()["rules"].toArray().isEmpty());
    verifySource(reopened);
    CHECK(reopened.undo()>0);
    CHECK(load(a).size()==3 && load(a,"受信/見積").isEmpty() && load(a,"受信/控え").isEmpty());
    CHECK(refused([&]{ a.undo(); }));
    verifySource(a);
}
void versions(const Account& a) {
    Job job;
    const auto firstBook=a.book();
    auto unapproved = firstBook;
    unapproved["rules"]=Arr{};
    const auto oldPreview=preview(a,inbox);
    a.save(unapproved);
    CHECK(refused([&]{ a.apply(oldPreview,job); }));
    CHECK(refused([&]{ a.save(firstBook); }));
    auto history=a.history();
    CHECK(history.size()==2 && a.book(history[1])==firstBook && a.book(history[0])==a.book());
    CHECK(refused([&]{ (void)a.book("../../other"); }));
    CHECK(preview(a,inbox).matched==0);
    auto restored=firstBook;
    restored["version"]=history[0];
    a.save(restored);
    CHECK(a.history().size()==3 && preview(a,inbox).matched==2);
    const auto current=a.book();
    auto pending=current;
    auto unresolved=rule();
    unresolved["error"]="missing";
    pending["rules"]=Arr{unresolved};
    pending["autoIn"]=true;
    CHECK(refused([&]{ a.save(pending); }));
    CHECK(a.book()==current);

    const auto p=preview(a,inbox);
    writeMock(a.account/"受信/inbox.txt",first+other+other);
    CHECK(refused([&]{ a.apply(p,job); }));
    writeMock(a.account/"受信/inbox.txt",first+first+other);
    fs::rename(a.account/"受信/見積",a.account/"受信/退避");
    fs::create_directory(a.account/"受信/見積");
    CHECK(refused([&]{ a.apply(p,job); }));
    CHECK(refused([&]{ (void)preview(a,inbox); }));
    fs::rename(a.account/"受信/見積",a.account/"受信/別件");
    fs::rename(a.account/"受信/退避",a.account/"受信/見積");
    CHECK(preview(a,inbox).matched==2);
    CHECK(refused([&]{ a.createFolder("../Other"); }));
    a.createFolder("受信/新規");
    CHECK(a.folders().contains("受信/新規") && !fs::exists(a.account/"受信/新規"));
    CHECK(refused([&]{ a.createFolder("受信/新規"); }));
    verifySource(a);
}

void automatic(const Account& a) {
    using Event=Account::Event;
    auto idIn=load(a).first().id;
    auto idSent=load(a,"送信済み").first().id;
    auto event=[&](Event kind,const QString& id) {return a.onCommit(kind,id,"synthetic").committed;};
    CHECK(!event(Event::NewInbox,idIn) && !event(Event::AcceptedSent,idSent));
    auto book=a.book();
    book["autoIn"]=true;
    book["autoOut"]=true;
    a.save(book);
    const auto original=a.state();
    for(auto kind:{Event::InitialSync,Event::Resync,Event::Draft,Event::Copy,Event::Pending})
        CHECK(!event(kind,idIn));
    CHECK(a.state()==original);
    CHECK(event(Event::NewInbox,idIn)==1);
    CHECK(!event(Event::NewInbox,idIn));
    CHECK(load(a,"受信/控え").size()==1);
    CHECK(a.undo()>0 && !event(Event::NewInbox,idIn));
    CHECK(load(a).size()==3 && load(a,"受信/控え").isEmpty());
    CHECK(!event(Event::Draft,idSent) && !event(Event::Pending,idSent));
    CHECK(event(Event::AcceptedSent,idSent)==1);
    CHECK(!event(Event::AcceptedSent,idSent));
    CHECK(load(a,"送信済み").isEmpty() && load(a,"受信/控え").size()==1);
    CHECK(a.undo()>0 && !event(Event::AcceptedSent,idSent));
    CHECK(load(a,"送信済み").size()==1);
    verifySource(a);
}

// R06: cancel an in-progress worker, not just an already-cancelled request.
// Record timings for this run rather than making machine speed a pass criterion.
void cancellation(const fs::path& parent) {
    using namespace std::chrono;
    const auto root=parent/"load-test";
    mail::initialize(root);
    Account a(root/"Local");
    std::string block;
    for (int i=0;i<100;++i) block+=other;
    for (int i=0;i<100;++i) writeMock(a.account/"受信"/(std::to_string(i)+".txt"),block);
    Arr rules;
    for (int n=0;n<100;++n) {
        auto candidate=rule();
        candidate["name"]=QString::number(n);
        candidate["actions"]=Arr{Obj{{"type","mark"},{"value","1"}}};
        rules.append(candidate);
    }
    const Obj book{{"rules",rules}};
    Job job;
    const auto start=steady_clock::now();
    auto worker=std::async(std::launch::async,[&]{return a.trial(inbox,book,job);});
    while (job.count.load()==0 && worker.wait_for(milliseconds(1))!=std::future_status::ready) {}
    const auto cancelStart=steady_clock::now();
    job.cancel=true;
    const auto result=worker.get();
    const auto end=steady_clock::now();
    CHECK(job.total==100 && job.count>=1 && result.cancelled);
    CHECK(result.items.size()>=100 && result.items.size()<10000 && !fs::exists(root/".ggmail"));
    struct rusage usage{};
    CHECK(getrusage(RUSAGE_SELF,&usage)==0);
    std::cout<<"R06 synthetic=10000 rules=100 examined="<<result.items.size()
             <<" elapsed_ms="<<duration_cast<milliseconds>(end-start).count()
             <<" cancel_us="<<duration_cast<microseconds>(end-cancelStart).count()
             <<" peak_rss_kib="<<usage.ru_maxrss<<'\n';
}

void boundaries(const Account& a, const fs::path& parent) {
    const auto old=a.book();
    {
        mail::draft_detail::Fd held(mail::draft_detail::directory(a.base));
        CHECK(::flock(held.value,LOCK_EX|LOCK_NB)==0);
        CHECK(refused([&]{ a.save(old); }));
        CHECK(refused([&]{ a.createFolder("受信/Busy"); }));
    }
    CHECK(old==a.book());
    const auto outsider=parent/"outside";
    fs::create_directories(outsider);
    const auto second=parent/"second";
    mail::initialize(second);
    fs::create_directory_symlink(outsider,second/".ggmail");
    Account linked(second/"Local");
    CHECK(refused([&]{ linked.save(linked.book()); }));
    CHECK(fs::is_empty(outsider));
    const auto unmarked=parent/"raw";
    fixture(unmarked/"R");
    Account ro(unmarked/"R");
    CHECK(load(ro).size()==3);
    CHECK(refused([&]{ ro.save(ro.book()); }));
    CHECK(!fs::exists(unmarked/".ggmail"));
}
} // namespace

int main() {
    try {
        QTemporaryDir temp;
        CHECK(temp.isValid());
        fs::path parent(temp.path().toStdString());
        auto root=parent/"MailData";
        mail::initialize(root);
        fixture(root/"アカウントA");
        fixture(root/"アカウントB");
        Account a(root/"アカウントA"),b(root/"アカウントB");
        manual(a,b);
        versions(a);
        automatic(a);
        boundaries(a,parent);
        cancellation(parent);
        std::cout<<"PASS: staged filtering, durability, rollback, event deduplication, isolation\n";
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << ex.what() << '\n';
        return 1;
    }
}
