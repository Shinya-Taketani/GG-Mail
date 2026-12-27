#pragma once
#include "filestore.hpp"
#include <QTemporaryDir>
#include <fstream>
#include <map>
#include <set>

namespace review_account_write {
inline void check(bool condition) { if(!condition) throw std::runtime_error("account write review assertion failed"); }
struct Fixture {
    QTemporaryDir temporary;
    std::filesystem::path root,config;
    std::shared_ptr<gg::registry::StorageLocator> locator;
    Fixture() {
        check(temporary.isValid());const std::filesystem::path parent=temporary.path().toStdString();
        root=parent/"mail";config=parent/"config/gg-mail";mail::initialize(root);
        locator=std::make_shared<gg::registry::StorageLocator>(root,config);
    }
};
inline std::map<std::string,std::string> files(const std::filesystem::path& path) {
    std::map<std::string,std::string> result;
    if(!std::filesystem::exists(path))return result;
    for(const auto& item:std::filesystem::recursive_directory_iterator(path))if(item.is_regular_file()) {
        const auto name=item.path().lexically_relative(path).native();
        if(name=="write.lock")continue;
        std::ifstream stream(item.path(),std::ios::binary);
        result.emplace(name,std::string(std::istreambuf_iterator<char>(stream),{}));
    }
    return result;
}
inline std::set<std::string> directories(const std::filesystem::path& path) {
    std::set<std::string> result;
    for(const auto& item:std::filesystem::recursive_directory_iterator(path))if(item.is_directory())
        result.insert(item.path().lexically_relative(path).native());
    return result;
}
template<class F> inline bool refused(F operation) {try{operation();return false;}catch(...){return true;}}
inline mail::Message message() {mail::Message result;result.subject="Synthetic selected target";result.body="Keep this input";return result;}
inline void replace(Fixture& fixture) {
    std::filesystem::rename(fixture.root/"Local",fixture.root/"retained");
    mail::makeFolder(fixture.root/"Local");
    for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(fixture.root/"Local"/name);
}
inline void staleSelection() {
    Fixture fixture;auto selected=std::make_shared<gg::Account>(fixture.root/"Local",fixture.locator);
    const auto token=selected->storage.token;const auto original=files(selected->account);
    replace(fixture);const auto replacement=files(fixture.root/"Local");
    check(fixture.locator->resolve(fixture.root/"Local").token!=token);
    const bool writable=selected->writable();
    const bool draftRefused=refused([&]{selected->createDraft(message());});
    const bool rulesRefused=refused([&]{selected->save(selected->book());});
    const bool folderRefused=refused([&]{selected->createFolder("受信/Unexpected");});
    check(!writable&&draftRefused&&rulesRefused&&folderRefused);
    check(files(fixture.root/"retained")==original&&files(fixture.root/"Local")==replacement);
}
inline void normalRetainedSelection() {
    Fixture fixture;auto selected=std::make_shared<gg::Account>(fixture.root/"Local",fixture.locator);
    const auto content=message();const auto saved=selected->createDraft(content);
    check(saved.parent_path()==fixture.root/"Local/草稿");
    check(files(fixture.root/"Local/草稿").size()==1);
    check(mail::readDraft(saved).body==content.body);
}
inline void lockedTargetExchange() {
    for(const auto stage:{"after-lock","before-write","before-rename"})for(int operation=0;operation<5;++operation) {
        Fixture fixture;gg::Account setup(fixture.root/"Local",fixture.locator);
        {std::ofstream stream(setup.account/"受信/synthetic.txt",std::ios::binary);
            stream<<"\f! r:1\r\nFrom: billing@example.invalid\r\nSubject: Bill\r\n\r\nSynthetic\r\n";check(bool(stream));}
        setup.createFolder("受信/Target");
        auto parsed=gg::parse("Bill\n\t\"From:\" が \"billing@example.invalid\" を含む\n\t→ \"Target\"に移動する\n",setup.folders().keys());
        check(parsed.error.isEmpty()&&parsed.rules.size()==1);auto rules=setup.book();rules["rules"]=parsed.rules;setup.save(rules);
        gg::Job job;auto preview=setup.trial({"受信"},setup.book(),job);check(preview.changed==1);
        check(setup.apply(preview,job).committed==1);
        if(operation!=4){check(setup.undo()==1);preview=setup.trial({"受信"},setup.book(),job);}
        const auto beforeMail=files(setup.account),beforeSidecars=files(setup.base);
        const auto beforeDirectories=directories(setup.base);bool exchanged=false;
        gg::Account selected(setup.account,fixture.locator,[&](const char* point){
            if(!exchanged&&std::string(point)==stage){replace(fixture);exchanged=true;}
        });
        const auto book=selected.book();
        const bool denied=refused([&]{
            if(operation==0)selected.createDraft(message());
            if(operation==1)selected.save(book);
            if(operation==2)selected.createFolder("受信/Unexpected");
            if(operation==3)selected.apply(preview,job);
            if(operation==4)selected.undo();
        });
        check(exchanged&&denied&&!selected.writable());
        check(files(fixture.root/"retained")==beforeMail&&files(fixture.root/"Local").empty());
        check(files(setup.base)==beforeSidecars);
        check(directories(setup.base)==beforeDirectories);
    }
}
inline void sidecarEntityExchange() {
    for(bool managed:{false,true}) {
        Fixture fixture;auto candidate=managed?fixture.locator->newMailbox():fixture.locator->resolve(fixture.root/"Local");
        const auto mailbox=fixture.locator->registerMailbox(candidate.token,0);gg::Account selected(mailbox.account,fixture.locator);
        const auto saved=selected.createDraft(message());const auto oldDrafts=files(saved.parent_path());
        const auto oldSidecars=files(selected.base);const auto held=selected.base.parent_path()/"retained-sidecars";
        std::filesystem::rename(selected.base,held);std::filesystem::create_directory(selected.base);
        if(managed)std::filesystem::create_directory(selected.base/"drafts");
        check(!selected.writable()&&refused([&]{selected.createDraft(message());}));
        check(files(held)==oldSidecars&&files(selected.base).empty());
        if(!managed)check(files(saved.parent_path())==oldDrafts);
    }
}
inline void draftFolderExchange() {
    Fixture fixture;bool exchanged=false;
    gg::Account selected(fixture.root/"Local",fixture.locator,[&](const char* stage){
        if(!exchanged&&std::string(stage)=="before-rename") {
            std::filesystem::rename(fixture.root/"Local/草稿",fixture.root/"Local/retained-drafts");
            mail::makeFolder(fixture.root/"Local/草稿");exchanged=true;
        }
    });
    check(refused([&]{selected.createDraft(message());})&&exchanged);
    check(files(fixture.root/"Local/草稿").empty()&&files(fixture.root/"Local/retained-drafts").empty());
}
inline void rulesGenerationCollision() {
    Fixture fixture;gg::Account selected(fixture.root/"Local",fixture.locator);
    selected.save(selected.book());const auto book=selected.book();
    const auto original=files(selected.base);const auto structure=directories(selected.base);
    auto sources=std::make_shared<mail::runtime::Sources>(mail::runtime::Sources{
        [id=book["version"].toString().toStdString()]{return id;},[]{return std::time_t(946684800);}});
    mail::runtime::Scope scope(sources);
    bool conflict=false;
    try{selected.save(book);}catch(const gg::registry::Error& error){conflict=error.code==gg::registry::Code::Conflict;}
    check(conflict&&files(selected.base)==original&&directories(selected.base)==structure&&selected.book()==book);
}
inline void run() {staleSelection();normalRetainedSelection();lockedTargetExchange();sidecarEntityExchange();draftFolderExchange();rulesGenerationCollision();}
}
