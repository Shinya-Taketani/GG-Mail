#pragma once

// test_generation_migration.cpp の合成移行元と厳密なエラー判定を共有する。
namespace restore_sources {
Obj source(const Obj& ref,const char* type="generation"){
    return {{"type",type},{"ref",ref}};
}
void firstRestore(){
    // 最初の復元でも、previous が実在するだけではスキップした親を正当化できない。
    generation_fixture::Fixture f;
    auto a=f.account();
    a.save(a.book());
    const auto first=a.book();
    a.save(first);
    const auto s=generation_fixture::stream(a);
    const auto parent=generation::inspect(s);
    auto skipped=a.book();
    CHECK(skipped["version"]!=first["version"]&&skipped["previous"]==first["version"]);
    skipped["version"]=uuid();
    generation::Change update;update.objects={{"rules",skipped}};
    generation::commit(s,parent,update);
    CHECK(generation::body(s,generation::inspect(s),"rules")==skipped);
    const auto before=tree(f.parent);
    CHECK(refused(Code::Invalid,[&]{a.save(skipped,first["version"].toString());}));
    CHECK(tree(f.parent)==before);
}
void run(){
    firstRestore();
    Case c;
    const QString legacy="10000000-0000-1000-8000-000000000001";
    CHECK(!registry::uuid4(legacy));
    const auto rules=c.source/profile/"accounts"/k.toStdString()/"rules";
    const Obj old{{"format",1},{"owner","Local"},{"version",legacy},{"previous",""},{"rules",Arr{}},
                  {"bindings",Obj{}},{"autoIn",true},{"autoOut",true}};
    object(rules/legacy.toStdString()/"rules.json",old);
    object(rules/"current.json",{{"version",legacy}});
    mail::makeFolder(c.source/"Peer");mail::makeFolder(c.source/"Peer/受信");
    const auto original=tree(c.source);
    m::execute(c.plan());
    const auto imported=m::inventory(c.target).rules.at(k).at(legacy);
    auto open=[&]{return std::make_shared<StorageLocator>(c.target,c.config);};
    Account a(c.target/"Local",open()),peer(c.target/"Peer",open());
    const auto stream=generation_fixture::stream(a);
    peer.save(peer.book());
    const auto peerRef=generation::inspect(generation_fixture::stream(peer)).ref();
    const auto peerBook=peer.book();
    auto book=a.book();
    book["rules"]=Arr{Obj{{"id",uuid()},{"name","Selected"},{"direction","both"},{"mode","both"},
        {"enabled",true},{"next",false},{"condition",Obj{{"field","subject"},{"op","contains"},{"value","Synthetic"}}},
        {"actions",Arr{Obj{{"type","mark"},{"value","1"}}}}}};
    book["autoIn"]=true;book["autoOut"]=true;
    a.save(book);
    const auto selected=generation::inspect(stream);
    const auto version=a.book()["version"].toString();
    a.createFolder("受信/Keep");
    Job job;auto event=a.trial({"受信"},a.book(),job,true);
    event.event="restore-control";
    a.apply(event,job);
    const auto stateOnly=generation::inspect(stream);
    CHECK(stateOnly.values()["rules"]==selected.values()["rules"]&&stateOnly.ref()!=selected.ref());
    const auto state=a.state(),folders=a.folders();
    CHECK(state["seen"].toObject()[event.event]==event.operationId&&folders.contains("受信/Keep"));
    auto next=a.book();next["rules"]=Arr{};
    a.save(next);
    const auto prior=generation::inspect(stream);
    a.save(a.book(),version,a.confirmChange());
    const auto restored=generation::inspect(stream);
    const auto copied=a.book();
    CHECK(restored.head()["restoredFrom"]==source(selected.ref())&&restored.head()["parents"].toArray()==Arr{prior.ref()});
    CHECK(copied["previous"]==prior.values()["rules"].toObject()["id"]&&copied["rules"]==book["rules"]);
    CHECK(copied["autoIn"]==false&&copied["autoOut"]==false&&a.state()==state&&a.folders()==folders);

    // 二つの正当な復元を同じ親から分岐させ、選択した枝の復元履歴をさらに復元する。
    auto stage=[&](const QString& id,bool hide){
        for(auto part:{"intents","commits","outcomes"}){
            const auto path=stream.path/part/(id.toStdString()+".json"),held=c.dir/(id.toStdString()+part);
            if(hide)fs::rename(path,held);else fs::rename(held,path);
        }
    };
    const auto chosen=restored.heads.first();
    stage(chosen,true);
    a.save(a.book(),legacy,a.confirmChange());
    const auto sibling=generation::inspect(stream);
    CHECK(sibling.head()["restoredFrom"]==source(imported,"importedRule")&&a.book(legacy)==old);
    stage(chosen,false);
    const auto branches=generation::inspect(stream);
    CHECK(branches.heads.size()==2);
    const auto resolved=a.resolveBranch(branches,chosen,a.confirmResolution(branches));
    CHECK(resolved.values()==restored.values()&&a.book()==copied);
    a.save(a.book(),legacy,a.confirmChange());
    a.save(a.book(),copied["version"].toString(),a.confirmChange());
    const auto parent=generation::inspect(stream);
    const auto current=a.book();
    CHECK(parent.head()["restoredFrom"]==source(restored.ref())&&current["rules"]==copied["rules"]);
    CHECK(Account(a.account,open()).writable()&&a.state()==state&&a.folders()==folders);
    CHECK(Account::listEntry(a.storage,a.locator).second.contains("受信/Keep"));
    m::verifyReady(c.target,c.config);

    // 正しい目録 Ref でも、旧版の欠落や同内容の別実体を許さない。
    const auto body=stream.path/"objects"/(legacy.toStdString()+".json"),held=c.dir/"held-rule";
    fs::rename(body,held);
    for(const auto error:{Code::Permission,Code::Conflict}){
        if(error==Code::Conflict)put(body,bytes(held).toStdString());
        const auto before=tree(c.dir);
        CHECK(generation::inspect(stream).refs==parent.refs);
        CHECK(refused(error,[&]{a.book();})&&refused(error,[&]{Account(a.account,open()).save(current);}));
        CHECK(!a.writable()&&peer.writable()&&tree(c.dir)==before);
    }
    fs::rename(body,c.dir/"copy-rule");fs::rename(held,body);
    CHECK(a.writable()&&a.book()==current);

    // 毎回同じ正常な先端から開始。外側の準備・確定・結果と本体の Ref は通常の保存処理で作る。
    auto candidate=[&](Obj data){
        data["version"]=uuid();data["previous"]=current["version"];
        data["autoIn"]=false;data["autoOut"]=false;
        return data;
    };
    auto reject=[&](const QString& label,const Obj& from,const Obj& data,QString id=uuid(),QString later={}){
        std::cout<<"S3-06 "<<label.toStdString()<<" "<<from["type"].toString().toStdString()<<'\n';
        generation::Change bad;bad.id=id;bad.kind="restore";bad.restoredFrom=from;bad.objects={{"rules",data}};
        generation::commit(stream,parent,bad);
        const auto recorded=generation::inspect(stream);
        CHECK(recorded.head()["restoredFrom"]==from&&generation::body(stream,recorded,"rules")==data);
        if(!later.isEmpty()){
            generation::Change update;update.id=later;update.objects={{"folders",generation::body(stream,parent,"folders")}};
            generation::commit(stream,recorded,update);
            CHECK(generation::inspect(stream).head()["id"]==later);
        }
        const auto before=tree(c.dir);
        CHECK(!a.writable()&&refused(Code::Invalid,[&]{a.book();}));
        Account reopened(a.account,open());
        CHECK(!reopened.writable()&&refused(Code::Invalid,[&]{reopened.history();}));
        CHECK(refused(Code::Invalid,[&]{reopened.book(version);}));
        CHECK(refused(Code::Invalid,[&]{reopened.folders();}));
        CHECK(refused(Code::Invalid,[&]{reopened.state();}));
        CHECK(refused(Code::Invalid,[&]{reopened.confirmChange();}));
        CHECK(refused(Code::Invalid,[&]{reopened.verifyOperation(id);}));
        CHECK(refused(Code::Invalid,[&]{reopened.save(data);}));
        CHECK(refused(Code::Invalid,[&]{reopened.createFolder("受信/Blocked");}));
        CHECK(refused(Code::Invalid,[&]{Account::listEntry(a.storage,a.locator);}));
        if(!later.isEmpty())CHECK(refused(Code::Invalid,[&]{m::verifyReady(c.target,c.config);}));
        CHECK(peer.writable()&&peer.book()==peerBook&&tree(c.dir)==before);
        if(!later.isEmpty()){
            const auto protectedData=tree(a.base);
            peer.createFolder("受信/Available");
            CHECK(Account(peer.account,open()).folders().contains("受信/Available")&&tree(a.base)==protectedData);
            stage(later,true);
        }
        stage(id,true);
        CHECK(generation::inspect(stream).refs==parent.refs&&a.book()==current);
    };
    for(bool migrated:{false,true}){
        generation::Change good;good.kind="restore";good.id=uuid();
        good.restoredFrom=migrated?source(imported,"importedRule"):source(selected.ref());
        const auto data=candidate(migrated?old:copied);
        good.objects={{"rules",data}};
        generation::commit(stream,parent,good);
        CHECK(a.writable()&&Account(a.account,open()).book()==data);
        stage(good.id,true);
    }
    for(bool migrated:{false,true})for(QString field:{"id","bytes","ino","sha256"}){
        auto ref=migrated?imported:selected.ref();
        if(field=="id")ref[field]=uuid();
        if(field=="bytes")ref[field]=ref[field].toInteger()+1;
        if(field=="ino")ref[field]=QString::number(ref[field].toString().toULongLong()+1);
        if(field=="sha256"){
            auto hash=ref[field].toString();hash[0]=hash.front()=='0'?'1':'0';ref[field]=hash;
        }
        reject(field,source(ref,migrated?"importedRule":"generation"),candidate(migrated?old:copied));
    }
    reject("state-only",source(stateOnly.ref()),candidate(copied));
    reject("rule-body",source(selected.values()["rules"].toObject()),candidate(copied));
    reject("current",source(parent.ref()),candidate(copied));
    reject("other-box",source(peerRef),candidate(old));
    m::create(c.dir/"remote",c.dir/"other-config");
    Account other(c.dir/"remote/Local",std::make_shared<StorageLocator>(c.dir/"remote",c.dir/"other-config"));
    other.save(other.book());
    CHECK(other.storage.profileId!=a.storage.profileId);
    reject("other-profile",source(generation::inspect(generation_fixture::stream(other)).ref()),candidate(old));
    reject("unselected-branch",source(sibling.ref()),candidate(old));
    reject("type",source(selected.ref(),"importedRule"),candidate(copied));
    const auto orphan=candidate(old);
    const auto orphanId=orphan["version"].toString();
    const auto outside=generation::appendNew(stream.path/"objects"/(orphanId.toStdString()+".json"),orphan,orphanId);
    CHECK(!m::inventory(c.target).rules.at(k).contains(orphanId));
    reject("outside-inventory",source(outside,"importedRule"),candidate(old));
    const auto valid=source(selected.ref());
    auto wrong=candidate(copied);wrong["previous"]=version;
    reject("skip-previous",valid,wrong);
    wrong=candidate(copied);wrong["previous"]=wrong["version"].toString();
    reject("cycle",valid,wrong);
    wrong=candidate(copied);wrong["owner"]="Peer";
    reject("owner",valid,wrong);
    wrong=candidate(copied);wrong["autoIn"]=true;
    reject("automatic",valid,wrong);
    reject("different-rules",valid,candidate(old));
    auto ref=selected.ref();const auto self=uuid(),future=uuid();
    ref["id"]=self;reject("self-id",source(ref),candidate(copied),self);
    ref["id"]=future;reject("future-id",source(ref),candidate(copied),uuid(),future);
    CHECK(tree(c.source)==original);
}
}
