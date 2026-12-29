#pragma once

// test_generation_recovery.cpp の合成アカウントと失敗報告を共有する。
namespace snapshot_cases {
using generation_fixture::tree;
using generation_fixture::rejected;
using atomic_draft_review::put;
using atomic_draft_review::anonymousBytes;

enum class Target { Registry, Folders, State, Undo, Rules };
void event(const Account& a,const QString& id){
    Job job;
    auto p=a.trial({"受信"},a.book(),job,true);
    p.event=id;
    const auto result=a.apply(p,job);
    CHECK(!result.cancelled&&result.operationId==p.operationId);
    CHECK(a.state()["seen"].toObject()[id]==p.operationId);
}
void retain(const generation_fixture::Tree& original,const fs::path& root){
    const auto now=tree(root);
    for(const auto& [key,value]:original)CHECK(now.at(key)==value);
}
std::string alternative(Target target){
    if(target==Target::Registry)return R"({"format":1})";
    const Obj other=target==Target::Folders?Obj{{"受信/Foreign",uuid()}}:
        Obj{{"format",1},{"owner","Local"},{"items",Obj{}},{"version",uuid()},
            {"seen",Obj{{"foreign-event",uuid()}}}};
    return QJsonDocument(other).toJson(QJsonDocument::Compact).toStdString();
}

// 旧 atomic_registry_review の3経路。既存版は別名で不変、新しい版は匿名FDから追加する。
void publication(Target target,const char* label){
    int normal=0,interrupted=0,uncertain=0,preserved=0,collisions=0;
    const bool raw=target==Target::Registry,folders=target==Target::Folders;
    for(bool existing:{false,true})for(bool same:{false,true})for(int phase=0;phase<(raw?5:4);++phase){
        const auto boundary=phase==2?"after-object-link":phase==3?"after-object-sync":"before-object-link";
        current={label,"ja",int(existing)*10+int(same)*5+phase,boundary};
        Folder f;
        auto seed=f.account();
        const auto s=stream(seed);
        const auto dir=raw?f.parent/"records":s.path/"objects";
        const Obj desired{{"format",2}};
        if(raw){
            CHECK(fs::create_directory(dir));
            if(existing){
                registry::io::Directory d(dir,false,true);
                d.write("older.json",{{"format",1}},{});
                const auto old=d.read("older.json");
                CHECK(old&&rejected([&]{d.write("older.json",desired,old);})==Code::Conflict);
                CHECK(d.read("older.json")==old);
            }
        }else{
            seed.save(seed.book());
            if(existing){
                if(folders)seed.createFolder("受信/Existing");
                else event(seed,"initial-event");
            }
        }
        const auto before=generation::inspect(s);
        const auto old=tree(dir);
        const auto source=bytes(f.source);
        generation_fixture::Tree injected;
        fs::path foreign;
        std::string own,replacement;
        int reached=0;
        auto inject=[&](const char* stage){
            if(std::string_view(stage)!=boundary)return;
            CHECK(++reached==1);
            const auto visible=tree(dir);
            if(phase==2||phase==3){
                CHECK(visible.size()==old.size()+1);
                for(const auto& [key,value]:visible)if(!old.contains(key)){
                    CHECK(foreign.empty());
                    foreign=dir/key;
                    own=value.second.toStdString();
                }
                CHECK(!foreign.empty());
                fs::rename(foreign,f.parent/"retained");
            }else{
                CHECK(visible==old);
                own=anonymousBytes(dir);
                foreign=dir/(phase==4?"new.json":".foreign.tmp");
            }
            CHECK(!own.empty()&&!fs::exists(foreign));
            replacement=same?own:alternative(target);
            CHECK((replacement==own)==same);
            put(foreign,replacement);
            injected=tree(dir);
            if(phase==1)throw registry::Error(Code::Interrupted);
        };
        std::optional<Code> error;
        try{
            if(raw)registry::io::Directory(dir,false,true).write("new.json",desired,{},inject);
            else{
                auto selected=f.account(inject);
                if(folders)selected.createFolder("受信/New");
                else event(selected,"selected-event");
            }
        }catch(const registry::Error& e){error=e.code;}
        CHECK(reached==1&&!injected.empty()&&bytes(f.source)==source);
        retain(old,dir);
        retain(injected,dir);
        CHECK(bytes(foreign).toStdString()==replacement);
        if(phase==4){
            CHECK(error==Code::Conflict&&tree(dir)==injected);
            ++collisions;
            continue;
        }
        ++preserved;
        if(phase==0){
            CHECK(!error&&tree(dir).size()==old.size()+2);
            ++normal;
        }else if(phase==1){
            CHECK(error==Code::Interrupted&&tree(dir)==injected);
            ++interrupted;
        }else{
            CHECK(error==Code::Uncertain&&tree(dir)==injected&&bytes(f.parent/"retained").toStdString()==own);
            ++uncertain;
        }
        if(raw){
            if(phase==0){
                CHECK(bytes(dir/"new.json").toStdString()==own);
                CHECK(registry::strictObject(bytes(dir/"new.json"))==desired);
            }else if(phase==1)CHECK(!fs::exists(dir/"new.json"));
        }else{
            const auto now=generation::inspect(s);
            CHECK(now.pending.isEmpty()&&now.uncertain.isEmpty());
            if(phase==0){
                CHECK(now.commits.size()==before.commits.size()+1);
                const auto id=now.values()[folders?"folders":"state"].toObject()["id"].toString();
                CHECK(bytes(dir/(id.toStdString()+".json")).toStdString()==own);
            }else CHECK(now.heads==before.heads&&now.refs==before.refs);
            auto reopened=f.account();
            const auto data=folders?reopened.folders():reopened.state()["seen"].toObject();
            CHECK(data.contains(folders?"受信/New":"selected-event")==(phase==0));
            CHECK(data.contains(folders?"受信/Existing":"initial-event")==existing);
            CHECK(!data.contains(folders?"受信/Foreign":"foreign-event"));
        }
    }
    CHECK(normal==4&&interrupted==4&&uncertain==8&&preserved==16&&collisions==(raw?4:0));
    std::cout<<label<<" own="<<normal<<" interrupted="<<interrupted<<" uncertain="<<uncertain
             <<" foreign-preserved="<<preserved<<" collisions="<<collisions<<'\n';
}

// 旧 read_snapshot_review の並行変更は、別操作で確定した世代を承認後に再公開する。
// ロックを保持したコールバック内で別の保存を開始しない。
void stale(Target target,bool existing,const char* boundary){
    current={"snapshot conflict","ja",2*int(target)+int(existing),boundary};
    Folder f;
    const auto source=bytes(f.source);
    auto seed=f.account();
    const bool folders=target==Target::Folders;
    if(target==Target::Undo){
        f.rules("move","受信/Done");
        CHECK(apply(seed).committed==1);
        const auto journal=seed.state()["undo"].toObject();
        event(seed,"foreign-undo");
        CHECK(!journal.isEmpty()&&seed.state()["undo"].toObject()==journal);
    }else{
        seed.save(seed.book());
        if(target==Target::Rules){
            const auto first=seed.book()["version"].toString();
            seed.save(seed.book());
            seed.save(seed.book(),first);
            CHECK(seed.history().size()==3);
        }else if(folders){
            if(existing)seed.createFolder("受信/Initial");
            seed.createFolder("受信/Foreign");
        }else{
            if(existing)event(seed,"initial-event");
            event(seed,"foreign-event");
        }
    }
    const auto s=stream(seed);
    const auto other=generation::inspect(s);
    const auto original=tree(s.path);
    const auto rules=seed.book(),state=seed.state(),names=seed.folders();
    CHECK(other.heads.size()==1);
    const auto name=other.heads.first().toStdString()+".json";
    auto transfer=[&](bool hide){
        for(auto part:{"intents","commits","outcomes"}){
            const auto file=s.path/part/name,held=f.parent/part;
            fs::rename(hide?file:held,hide?held:file);
        }
    };
    transfer(true);
    CHECK(generation::inspect(s).heads!=other.heads);
    int hits=0;
    auto selected=f.account([&](const char* stage){
        if(std::string_view(stage)!=boundary)return;
        CHECK(++hits==1);
        transfer(false);
    });
    auto error=rejected([&]{
        if(target==Target::Undo)selected.undo(selected.confirmUndo());
        else if(target==Target::Rules)selected.save(selected.book());
        else if(folders)selected.createFolder("受信/Second");
        else event(selected,"selected-event");
    });
    CHECK(hits==1&&error==Code::Conflict);
    const auto now=generation::inspect(s);
    const bool pending=std::string_view(boundary)=="before-commit-link";
    CHECK(now.refs==other.refs&&now.heads==other.heads);
    CHECK(now.uncertain.isEmpty()&&now.pending.size()==int(pending));
    if(pending)CHECK(f.account().verifyOperation(now.pending.first(),false,true)==Status::NotSaved);
    auto retry=f.account();
    CHECK(retry.book()==rules&&retry.state()==state&&retry.folders()==names);
    retain(original,s.path);
    if(target==Target::Undo){
        CHECK(count(retry,"受信/Done")==1&&retry.undo(retry.confirmUndo())==1);
        CHECK(count(retry)==1&&count(retry,"受信/Done")==0);
        CHECK(retry.state()["seen"]==state["seen"]&&!retry.state().contains("undo"));
    }else if(target==Target::Rules){
        CHECK(retry.history().size()==3);
        retry.save(retry.book());
        CHECK(retry.history().size()==4&&retry.book()["previous"]==rules["version"]);
    }else if(folders){
        retry.createFolder("受信/Second");
        const auto after=retry.folders();
        CHECK(after.contains("受信/Second")&&after.contains("受信/Initial")==existing);
        CHECK(after.contains("受信/Foreign")&&after["受信/Foreign"]==names["受信/Foreign"]);
    }else{
        event(retry,"selected-event");
        const auto seen=retry.state()["seen"].toObject();
        CHECK(seen.contains("initial-event")==existing&&seen.contains("foreign-event"));
        CHECK(seen["foreign-event"]==state["seen"].toObject()["foreign-event"]);
    }
    retain(original,s.path);
    CHECK(bytes(f.source)==source);
}

void identity(Target target,bool same){
    const bool folders=target==Target::Folders;
    current={"snapshot identity","ja",2*int(folders)+int(same),"before-object-link"};
    Folder f;
    auto seed=f.account();
    seed.save(seed.book());
    if(folders)seed.createFolder("受信/Initial");else event(seed,"initial-event");
    const auto s=stream(seed);
    const auto id=generation::inspect(s).values()[folders?"folders":"state"].toObject()["id"].toString();
    const auto file=s.path/"objects"/(id.toStdString()+".json");
    const auto original=bytes(file).toStdString();
    const auto replacement=same?original:alternative(target);
    const auto key=file.filename().native();
    const auto before=tree(file.parent_path()).at(key);
    int hits=0;
    auto a=f.account([&](const char* stage){
        if(std::string_view(stage)!="before-object-link")return;
        CHECK(++hits==1);
        if(same)fs::rename(file,f.parent/"held");
        put(file,replacement);
    });
    auto error=rejected([&]{
        if(folders)a.createFolder("受信/Second");else event(a,"selected-event");
    });
    CHECK(hits==1&&error==Code::Conflict);
    CHECK(rejected([&]{generation::inspect(s);})==Code::Conflict);
    const auto after=tree(file.parent_path()).at(key);
    CHECK((after.first!=before.first)==same&&(after.second==before.second)==same);
    CHECK(after.second.toStdString()==replacement);
}

void ruleInterruption(const char* boundary){
    current={"snapshot rule interruption","ja",0,boundary};
    Folder f;
    auto seed=f.account();
    seed.save(seed.book());
    const auto first=seed.book();
    const auto s=stream(seed);
    const auto old=tree(s.path);
    int hits=0;
    auto a=f.account([&](const char* stage){
        if(std::string_view(stage)==boundary){++hits;throw registry::Error(Code::Interrupted);}
    });
    const auto error=rejected([&]{a.save(a.book());});
    const bool early=std::string_view(boundary)=="before-commit-link";
    CHECK(hits==1&&error==(early?Code::Interrupted:Code::Uncertain));
    const auto now=generation::inspect(s);
    const auto ids=early?now.pending:now.uncertain;
    CHECK(ids.size()==1&&(early?now.uncertain:now.pending).isEmpty());
    auto retry=f.account();
    CHECK(retry.verifyOperation(ids.first())==(early?Status::Pending:Status::Uncertain));
    CHECK(retry.verifyOperation(ids.first(),!early,early)==(early?Status::NotSaved:Status::Current));
    const auto latest=retry.book();
    CHECK(retry.history().size()==(early?1:2));
    if(early)CHECK(latest==first);
    else CHECK(latest["version"]!=first["version"]&&latest["previous"]==first["version"]);
    retain(old,s.path);
}
void readSnapshot(){
    int conflicts=0,identities=0,undo=0,rules=0,stops=0;
    for(auto boundary:{"before-object-link","before-commit-link"}){
        for(auto target:{Target::Folders,Target::State})for(bool existing:{false,true}){
            stale(target,existing,boundary);
            ++conflicts;
        }
        stale(Target::Undo,true,boundary);++undo;
        stale(Target::Rules,true,boundary);++rules;
    }
    for(auto target:{Target::Folders,Target::State})for(bool same:{false,true}){
        identity(target,same);++identities;
    }
    for(auto boundary:{"before-commit-link","after-commit-link","after-commit-sync"}){
        ruleInterruption(boundary);++stops;
    }
    CHECK(conflicts==8&&identities==4&&undo==2&&rules==2&&stops==3);

    // state は未知フィールドを拒否するため、許可済みの seen に 5 MiB の合成キーを保存する。
    current={"snapshot state limit","ja",0,"5 MiB"};
    Folder f;
    auto a=f.account();
    a.save(a.book());
    const QString large(5*1024*1024,QChar('x'));
    event(a,large);
    const auto first=a.state()["seen"].toObject();
    event(f.account(),"large-state-event");
    const auto state=f.account().state(),seen=state["seen"].toObject();
    CHECK(seen.size()==2&&seen[large]==first[large]&&seen.contains("large-state-event"));
    const auto encoded=QJsonDocument(state).toJson(QJsonDocument::Compact);
    CHECK(encoded.size()>5*1024*1024&&rejected([&]{registry::strictObject(encoded);})==Code::Invalid);
    std::cout<<"snapshot conflicts="<<conflicts<<" identities="<<identities<<" undo="<<undo
             <<" rules="<<rules<<" interruptions="<<stops<<" state-over-4MiB=1\n";
}
}
void generationSnapshotCases(){
    using snapshot_cases::Target;
    snapshot_cases::publication(Target::Registry,"registry publication");
    snapshot_cases::publication(Target::Folders,"folders publication");
    snapshot_cases::publication(Target::State,"state publication");
    snapshot_cases::readSnapshot();
}
}
