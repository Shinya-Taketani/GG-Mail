#pragma once
#include "atomic_draft_review.hpp"
#include "adapters/registry_io.hpp"
#include "filestore.hpp"
#include <QJsonDocument>

namespace atomic_registry_review {
namespace fs=std::filesystem;
using namespace atomic_draft_review;
using gg::registry::Code;
using gg::registry::Error;
inline void filestorePublication() {
    int cases=0,normal=0,interrupted=0,uncertain=0,preserved=0;
    for(bool existing:{false,true})for(bool same:{false,true})for(int phase=0;phase<4;++phase){
        Fixture f;const auto root=f.root/"mail";mail::initialize(root);
        auto locator=std::make_shared<gg::registry::StorageLocator>(root,f.root/"config/gg-mail");
        if(existing){gg::Account seed(root/"Local",locator);seed.createFolder("受信/Existing");}
        const auto base=root/".ggmail/profiles/default/accounts"/gg::hash(QByteArray("Local")).toStdString();
        const auto final=base/"folders.json";const auto old=existing?bytes(final):std::string();
        fs::path foreign;std::string replacement;bool injected=false,namedTemporary=false;int outcome=0;
        const auto boundary=phase==2?"after-rename":phase==3?"after-dir-sync":"before-rename";
        gg::Account selected(root/"Local",locator,[&](const char* stage){
            if(injected||std::string_view(stage)!=boundary)return;
            fs::path candidate;if(phase>=2)candidate=final;
            else for(const auto& entry:fs::directory_iterator(base))if(entry.path().extension()==".tmp")candidate=entry.path();
            namedTemporary=!candidate.empty()&&phase<2;
            if(candidate.empty()){check(phase<2);replacement=same?anonymousBytes(f.root):"Foreign synthetic bytes";foreign=base/".foreign.tmp";}
            else {replacement=same?bytes(candidate):"Foreign synthetic bytes";foreign=candidate;fs::rename(candidate,f.root/"retained");}
            put(foreign,replacement);injected=true;if(phase==1)throw Error(Code::Interrupted);
        });
        try{selected.createFolder("受信/New");outcome=1;++normal;}
        catch(const Error& error){if(error.code==Code::Uncertain){outcome=3;++uncertain;}else {check(error.code==Code::Interrupted);outcome=2;++interrupted;}}
        check(injected&&!namedTemporary&&fs::exists(foreign)&&bytes(foreign)==replacement);++preserved;
        if(phase==0)check(outcome==1&&selected.folders().contains("受信/New"));
        else if(phase==1)check(outcome==2&&(existing?bytes(final)==old:!fs::exists(final)));
        else check(outcome==3);
        ++cases;
    }
    check(cases==16&&normal==4&&interrupted==4&&uncertain==8&&preserved==16);
    std::cout<<"review03-4 filestore-JSON: cases="<<cases<<" own-commit="<<normal<<" interrupted="<<interrupted
        <<" uncertain="<<uncertain<<" foreign-preserved="<<preserved<<" foreign-committed=0 foreign-deleted=0\n";
}
inline void statePublication() {
    int cases=0,normal=0,interrupted=0,uncertain=0,preserved=0;
    for(bool existing:{false,true})for(bool same:{false,true})for(int phase=0;phase<4;++phase){
        Fixture f;const auto root=f.root/"mail";mail::initialize(root);
        auto locator=std::make_shared<gg::registry::StorageLocator>(root,f.root/"config/gg-mail");
        gg::Account seed(root/"Local",locator);seed.save(seed.book());
        if(existing){gg::Job job;auto p=seed.trial({"受信"},seed.book(),job,true);p.event="initial-event";seed.apply(p,job);}
        const auto base=seed.base,final=base/"state.json";const auto old=existing?bytes(final):std::string();
        fs::path foreign;std::string replacement;bool injected=false,namedTemporary=false;int outcome=0;
        const auto boundary=phase==2?"after-rename":phase==3?"after-dir-sync":"before-rename";
        gg::Account selected(root/"Local",locator,[&](const char* stage){
            if(injected||std::string_view(stage)!=boundary)return;
            fs::path candidate;if(phase>=2)candidate=final;
            else for(const auto& entry:fs::directory_iterator(base))if(entry.path().extension()==".tmp")candidate=entry.path();
            namedTemporary=!candidate.empty()&&phase<2;
            const gg::Obj other{{"format",1},{"owner","Local"},{"items",gg::Obj{}},{"version",gg::uuid()},
                {"seen",gg::Obj{{"foreign-state-event",gg::uuid()}}}};
            if(candidate.empty()){check(phase<2);replacement=same?anonymousBytes(f.root):QJsonDocument(other).toJson(QJsonDocument::Compact).toStdString();foreign=base/".foreign.tmp";}
            else{replacement=same?bytes(candidate):QJsonDocument(other).toJson(QJsonDocument::Compact).toStdString();foreign=candidate;fs::rename(candidate,f.root/"retained-state");}
            put(foreign,replacement);injected=true;if(phase==1)throw Error(Code::Interrupted);
        });
        try{gg::Job job;auto p=selected.trial({"受信"},selected.book(),job,true);p.event="selected-event";selected.apply(p,job);outcome=1;++normal;}
        catch(const Error& error){if(error.code==Code::Uncertain){outcome=3;++uncertain;}else{check(error.code==Code::Interrupted);outcome=2;++interrupted;}}
        check(injected&&!namedTemporary&&fs::exists(foreign)&&bytes(foreign)==replacement);++preserved;
        if(phase==0)check(outcome==1&&selected.state()["seen"].toObject().contains("selected-event"));
        else if(phase==1)check(outcome==2&&(existing?bytes(final)==old:!fs::exists(final)));
        else{check(outcome==3);auto restart=std::make_shared<gg::registry::StorageLocator>(root,f.root/"config/gg-mail");check(!gg::Account(root/"Local",restart).state().isEmpty());}
        ++cases;
    }
    check(cases==16&&normal==4&&interrupted==4&&uncertain==8&&preserved==16);
    std::cout<<"review04-F3 state.json: cases="<<cases<<" own-commit="<<normal<<" interrupted="<<interrupted
        <<" uncertain="<<uncertain<<" foreign-preserved="<<preserved<<" foreign-committed=0 foreign-deleted=0\n";
}
inline void run() {
    int cases=0,normal=0,interrupted=0,uncertain=0,preserved=0,wrong=0;
    for(bool existing:{false,true})for(bool same:{false,true})for(int phase=0;phase<4;++phase){
        Fixture f;gg::registry::io::Directory directory(f.folder,false,true);const auto final=f.folder/"sample.json";
        const QByteArray old="{\"format\":1}\n";if(existing)put(final,old.toStdString());
        fs::path foreign,retained;std::string replacement;bool injected=false,namedTemporary=false;int outcome=0;
        const auto boundary=phase==2?"after-rename":phase==3?"after-dir-sync":"before-rename";
        try {directory.write("sample.json",{{"format",2}},existing?std::optional<QByteArray>(old):std::nullopt,[&](const char* stage){
            if(injected||std::string_view(stage)!=boundary)return;
            fs::path selected;if(phase>=2)selected=final;
            else for(const auto& entry:fs::directory_iterator(f.folder))if(entry.path().extension()==".tmp")selected=entry.path();
            namedTemporary=!selected.empty()&&phase<2;
            if(selected.empty()){check(phase<2);replacement=same?anonymousBytes(f.root):"Foreign synthetic bytes";foreign=f.folder/".foreign.tmp";}
            else {replacement=same?bytes(selected):"Foreign synthetic bytes";retained=f.root/"retained";foreign=selected;fs::rename(selected,retained);}
            put(foreign,replacement);injected=true;if(phase==1)throw Error(Code::Interrupted);
        });outcome=1;++normal;}
        catch(const Error& error){if(error.code==Code::Uncertain){outcome=3;++uncertain;}else {check(error.code==Code::Interrupted);outcome=2;++interrupted;}}
        check(injected&&!namedTemporary&&fs::exists(foreign)&&bytes(foreign)==replacement);++preserved;
        if(phase==0){check(outcome==1);if(gg::registry::strictObject(QByteArray::fromStdString(bytes(final)))!=QJsonObject{{"format",2}})++wrong;}
        else if(phase==1){check(outcome==2);check(existing?bytes(final)==old.toStdString():!fs::exists(final));}
        else check(outcome==3);
        ++cases;
    }
    int collisions=0;
    for(bool existing:{false,true})for(bool same:{false,true}){
        Fixture f;gg::registry::io::Directory directory(f.folder,false,true);const auto final=f.folder/"sample.json";
        const QByteArray old="{\"format\":1}\n";if(existing)put(final,old.toStdString());const auto other=same?old.toStdString():"Foreign synthetic value";
        bool injected=false,rejected=false;try{directory.write("sample.json",{{"format",2}},existing?std::optional<QByteArray>(old):std::nullopt,[&](const char* stage){
            if(!injected&&std::string_view(stage)=="before-rename"){if(existing)fs::rename(final,f.root/"retained-old");put(final,other);injected=true;}
        });}catch(const Error& error){rejected=error.code==Code::Conflict;}
        check(injected&&rejected&&bytes(final)==other);++collisions;
    }
    check(cases==16&&normal==4&&interrupted==4&&uncertain==8&&preserved==16&&wrong==0&&collisions==4);
    std::cout<<"review03-4 JSON: cases="<<cases<<" own-commit="<<normal<<" interrupted="<<interrupted<<" uncertain="<<uncertain
        <<" foreign-preserved="<<preserved<<" foreign-committed="<<wrong<<" foreign-deleted=0 new-existing=2 collisions="<<collisions<<'\n';
    filestorePublication();
    statePublication();
}
}
