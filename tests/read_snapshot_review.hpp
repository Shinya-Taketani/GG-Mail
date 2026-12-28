#pragma once
#include "atomic_registry_review.hpp"

namespace read_snapshot_review {
using namespace atomic_draft_review;
using namespace gg;
struct FixtureWithAccount {
    Fixture fixture;
    fs::path root;
    std::shared_ptr<registry::StorageLocator> locator;
    FixtureWithAccount():root(fixture.root/"mail"),locator(){mail::initialize(root);locator=std::make_shared<registry::StorageLocator>(root,fixture.root/"config/gg-mail");}
    Account account(registry::Checkpoint hook={}){return Account(root/"Local",locator,std::move(hook));}
};
inline void event(Account& account,const QString& id){Job job;auto preview=account.trial({"受信"},account.book(),job,true);preview.event=id;account.apply(preview,job);}
inline std::string encoded(const Obj& object){return QJsonDocument(object).toJson(QJsonDocument::Compact).toStdString();}
inline Obj foreignState(){return {{"format",1},{"owner","Local"},{"items",Obj{}},{"version",uuid()},{"seen",Obj{{"foreign-event",uuid()}}}};}
inline Obj markerRule(){return {{"id",uuid()},{"name","Synthetic marker"},{"direction","both"},{"mode","both"},{"enabled",true},{"next",false},
    {"condition",Obj{{"field","subject"},{"op","contains"},{"value","Synthetic"}}},{"actions",Arr{Obj{{"type","mark"},{"value","1"}}}}};}
inline void run(){int cases=0,conflicts=0,preserved=0;
    for(bool folders:{false,true})for(bool existing:{false,true})for(const auto phase:{"before-write","before-rename"}){
        FixtureWithAccount fixture;auto seed=fixture.account();seed.save(seed.book());
        if(existing){if(folders)seed.createFolder("受信/Initial");else event(seed,"initial-event");}
        const auto file=seed.base/(folders?"folders.json":"state.json");const auto replacement=encoded(folders?Obj{{"受信/Foreign",uuid()}}:foreignState());bool injected=false,rejected=false;
        auto selected=fixture.account([&](const char* stage){if(!injected&&std::string_view(stage)==phase){put(file,replacement);injected=true;}});
        try{if(folders)selected.createFolder("受信/Second");else event(selected,"selected-event");}
        catch(const registry::Error& error){rejected=error.code==registry::Code::Conflict;}
        check(injected&&rejected&&bytes(file)==replacement);++conflicts;++preserved;
        auto reopened=fixture.account();check(folders?reopened.folders().contains("受信/Foreign"):reopened.state()["seen"].toObject().contains("foreign-event"));
        // Conflicts do not turn normal updates into a permanently disabled path.
        if(folders){reopened.createFolder("受信/Second");check(reopened.folders().contains("受信/Foreign")&&reopened.folders().contains("受信/Second"));}
        else{event(reopened,"selected-event");check(reopened.state()["seen"].toObject().contains("foreign-event")&&reopened.state()["seen"].toObject().contains("selected-event"));}
        ++cases;
        std::cout<<"review04-F1 file="<<(folders?"folders.json":"state.json")<<" existing="<<existing<<" phase="<<phase<<" conflict=1 foreign-preserved=1 retry=1\n";
    }
    int identityCases=0;
    for(bool folders:{false,true})for(bool sameBytes:{false,true}){
        FixtureWithAccount fixture;auto seed=fixture.account();seed.save(seed.book());if(folders)seed.createFolder("受信/Initial");else event(seed,"initial-event");
        const auto file=seed.base/(folders?"folders.json":"state.json");const auto initial=bytes(file);const auto replacement=sameBytes?initial:encoded(folders?Obj{{"受信/Foreign",uuid()}}:foreignState());bool hit=false,rejected=false;
        auto selected=fixture.account([&](const char* stage){if(!hit&&std::string_view(stage)=="before-write"){if(sameBytes)fs::rename(file,fixture.fixture.root/"original");put(file,replacement);hit=true;}});
        try{if(folders)selected.createFolder("受信/Second");else event(selected,"selected-event");}catch(const registry::Error& error){rejected=error.code==registry::Code::Conflict;}
        check(hit&&rejected&&bytes(file)==replacement);++identityCases;
    }
    int undoCases=0,currentCases=0;
    for(const auto phase:{"before-write","before-rename"}){
        FixtureWithAccount fixture;auto seed=fixture.account();put(seed.account/"受信/synthetic.txt","\f! r:1\r\nSubject: Synthetic\r\n\r\nBody\r\n");
        auto rules=seed.book();rules["rules"]=Arr{markerRule()};seed.save(rules);Job job;const auto preview=seed.trial({"受信"},seed.book(),job);check(preview.changed==1&&seed.apply(preview,job).committed==1);
        auto foreign=seed.state();foreign["seen"]=Obj{{"foreign-undo",uuid()}};foreign["version"]=uuid();const auto replacement=encoded(foreign);const auto file=seed.base/"state.json";bool hit=false,rejected=false;
        auto selected=fixture.account([&](const char* stage){if(!hit&&std::string_view(stage)==phase){put(file,replacement);hit=true;}});
        try{selected.undo();}catch(const registry::Error& error){rejected=error.code==registry::Code::Conflict;}
        check(hit&&rejected&&bytes(file)==replacement);auto retry=fixture.account();check(retry.undo()==1&&retry.state()["seen"].toObject().contains("foreign-undo"));++undoCases;
    }
    for(const auto phase:{"before-write","before-rename"}){
        FixtureWithAccount fixture;auto seed=fixture.account();seed.save(seed.book());const auto first=seed.book()["version"].toString();seed.save(seed.book());
        const auto final=seed.base/"rules/current.json";const auto replacement=encoded(Obj{{"version",first}});int reached=0;bool rejected=false;
        auto selected=fixture.account([&](const char* stage){if(std::string_view(stage)==phase&&++reached==2)put(final,replacement);});
        try{selected.save(selected.book());}catch(const registry::Error& error){rejected=error.code==registry::Code::Conflict;}
        check(reached==2&&rejected&&bytes(final)==replacement);auto retry=fixture.account();check(retry.book()["version"]==first);retry.save(retry.book());check(retry.history().size()==2);++currentCases;
    }
    int ruleInterruptions=0;
    for(const auto phase:{"before-rename","after-rename","after-dir-sync"}){
        FixtureWithAccount fixture;auto seed=fixture.account();seed.save(seed.book());const auto original=seed.book()["version"].toString();int reached=0;bool stopped=false;
        auto selected=fixture.account([&](const char* stage){if(std::string_view(stage)==phase&&++reached==2)throw registry::Error(registry::Code::Interrupted);});
        try{selected.save(selected.book());}catch(const registry::Error& error){stopped=error.code==(std::string_view(phase)=="before-rename"?registry::Code::Interrupted:registry::Code::Uncertain);}
        check(reached==2&&stopped);auto restarted=fixture.account();const auto current=restarted.book()["version"].toString();
        check(std::string_view(phase)=="before-rename"?current==original:current!=original);check(restarted.history().size()==(current==original?1:2));++ruleInterruptions;
    }
    // Filtering sidecars keep their 128 MiB contract; registry JSON stays 4 MiB.
    FixtureWithAccount large;auto account=large.account();account.save(account.book());auto state=foreignState();state["synthetic-padding"]=QString(5*1024*1024,QChar('x'));put(account.base/"state.json",encoded(state));event(account,"large-state-event");check(account.state()["synthetic-padding"].toString().size()==5*1024*1024);
    check(cases==8&&conflicts==8&&preserved==8&&identityCases==4&&undoCases==2&&currentCases==2&&ruleInterruptions==3);
    std::cout<<"review04-F1 cases="<<cases<<" conflicts="<<conflicts<<" foreign-lost=0 wrong-success=0 identity-content="<<identityCases<<" undo="<<undoCases<<" current="<<currentCases<<" rule-interruptions="<<ruleInterruptions<<" filter-limit-over4MiB=1\n";
}
}
