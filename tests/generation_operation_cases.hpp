#pragma once

// test_generation_store.cpp の無名名前空間で interruptAndReopen の後に展開。
namespace operation_stop {
using generation_fixture::tree;
using generation_fixture::Tree;

gg::Preview trial(const gg::Account& account){
    gg::Job job;
    auto plan=account.trial({"受信"},account.book(),job);
    CHECK(!plan.cancelled&&plan.items.size()==2&&plan.changed==1&&plan.matched==1&&uuid4(plan.operationId));
    return plan;
}
QList<gg::Row> rows(const gg::Account& account,QString folder,int count){
    int errors=0;
    const auto list=account.rows({folder},errors);
    CHECK(!errors&&list.size()==count);
    return list;
}
Tree additions(Tree now,const Tree& before){
    for(const auto& [name,record]:before){
        CHECK(now.contains(name)&&now.at(name)==record);
        now.erase(name);
    }
    return now;
}
void run(bool restore,bool late){
    generation_fixture::Fixture f;
    Object selected,sourceRef,current,folders,state;
    QStringList history;
    gg::Preview copy;
    const auto series=[&]{
        auto locator=f.locator();
        const auto registered=locator->registerMailbox(generation_fixture::local(*locator).token,1);
        CHECK(registered.writable&&registered.registered);
        auto a=f.account();
        put(a.account/"受信/msg.txt",
            "\f! r:1 t:1\r\nSubject: Target\r\nFrom: a@example.invalid\r\n\r\nSynthetic\r\n"
            "\f! r:2 t:2\r\nSubject: Other\r\nFrom: b@example.invalid\r\n\r\nUnrelated\r\n");
        a.createFolder("受信/Chosen");a.createFolder("受信/Current");
        const auto s=generation_fixture::stream(a);
        auto save=[&](QString name,QJsonArray actions){
            auto book=a.book();
            book["autoIn"]=true;book["autoOut"]=true;
            book["rules"]=QJsonArray{Object{{"id",newId()},{"name",name},{"direction","both"},{"mode","both"},
                {"enabled",true},{"next",false},{"condition",Object{{"field","from"},{"op","contains"},{"value","a@example.invalid"}}},
                {"actions",actions}}};
            a.save(book);
        };
        save("Selected",{Object{{"type","copy"},{"value","受信/Chosen"}}});
        selected=a.book();sourceRef=inspect(s).ref();
        if(restore){
            // 選択版・中間版・現行版・状態のみの更新を分け、現先端と復元元を区別する。
            save("Middle",{Object{{"type","mark"},{"value","1"}}});
            save("Current",{Object{{"type","move"},{"value","受信/Current"}},Object{{"type","read"},{"value","1"}}});
            gg::Job job;
            CHECK(a.apply(trial(a),job).committed==1);
            CHECK(rows(a,"受信/Current",1).first().state["read"]==true);
        }else copy=trial(a);
        current=a.book();folders=a.folders();state=a.state();history=a.history();
        CHECK(history.size()==(restore?3:1)&&history.last()==selected["version"].toString());
        CHECK(state.isEmpty()!=restore&&selected["autoIn"]==true&&selected["autoOut"]==true);
        return s;
    }();
    const auto before=inspect(series);
    const auto original=tree(f.parent);
    auto restoreSelected=[&](const gg::Account& a){
        a.save(Object{{"version",current["version"]}},selected["version"].toString(),a.confirmChange());
    };
    const auto stage=late?"after-commit-link":"before-commit-link";
    std::cout<<"S3-04 operation="<<(restore?"restore":"copy")<<" stage="<<stage<<std::endl;
    interruptAndReopen(stage,[&](const auto& checkpoint){
        auto a=f.account(checkpoint);
        if(restore)restoreSelected(a);
        else{gg::Job job;a.apply(copy,job);}
    },[&]{return tree(f.parent);},[&](const Tree& stopped){
        CHECK(tree(f.parent)==stopped);
        auto extra=additions(stopped,original);
        const auto interrupted=inspect(series,true);
        const auto ids=late?interrupted.uncertain:interrupted.pending;
        CHECK(ids.size()==1&&uuid4(ids.first())&&(late?interrupted.pending:interrupted.uncertain).isEmpty());
        const auto id=ids.first();
        CHECK(restore||id==copy.operationId);
        CHECK(interrupted.heads==(late?ids:before.heads)&&interrupted.commits.size()==before.commits.size()+int(late));
        const auto name=id.toStdString()+".json";
        auto relative=[&](const fs::path& path){return path.lexically_relative(f.parent).native();};
        CHECK(extra.erase(relative(series.checks/name))==1);
        CHECK(extra.erase(relative(series.path/"intents"/name))==1);
        CHECK(extra.erase(relative(series.path/"commits"/name))==size_t(late));
        CHECK(extra.size()==1);
        const auto file=f.parent/extra.begin()->first;
        CHECK(file.parent_path()==series.path/"objects");
        const auto payload=parse(extra.begin()->second.second);
        const auto ref=fileRef(file,QString::fromStdString(file.stem().string()));
        if(restore){
            CHECK(uuid4(payload["version"].toString())&&payload["version"]==ref["id"]);
            CHECK(payload["rules"]==selected["rules"]&&payload["previous"]==current["version"]);
        }else{
            const auto copies=payload["items"].toObject();
            CHECK(copies.size()==1&&uuid4(copies.keys().first())&&payload["version"]==id&&payload["undo"].toObject()["run"]==id);
        }
        CHECK(late?interrupted.commits.value(id)["values"].toObject()[restore?"rules":"state"]==ref:interrupted.refs==before.refs);
        auto account=f.account();
        const auto unresolved=late?Result::Uncertain:Result::Pending;
        CHECK(account.verifyOperation(id)==unresolved&&f.account().verifyOperation(id)==unresolved);
        CHECK(rejectsWith(Code::Uncertain,[&]{account.state();})&&tree(f.parent)==stopped);

        auto checkResult=[&](bool applied,const QString& operation){
            auto a=f.account();
            const auto now=inspect(series,true);
            CHECK(now.pending.isEmpty()&&now.uncertain.isEmpty()&&now.commits.size()==before.commits.size()+int(applied));
            CHECK(now.heads==(applied?QStringList{operation}:before.heads));
            if(applied)CHECK(now.head()["parents"].toArray()==QJsonArray{before.ref()});
            CHECK(a.writable()&&a.folders()==folders&&now.values()["folders"]==before.values()["folders"]);
            const auto inbox=rows(a,"受信",restore?1:2);
            CHECK(inbox.last().msg.subject=="Other");
            if(restore){
                CHECK(a.state()==state&&now.values()["state"]==before.values()["state"]);
                CHECK(rows(a,"受信/Current",1).first().state["read"]==true);
                rows(a,"受信/Chosen",0);
                CHECK(a.book(history.first())==current&&a.book(history.last())==selected);
                if(!applied){CHECK(a.book()==current&&a.history()==history);return;}
                const auto book=a.book();
                const auto version=book["version"].toString();
                CHECK(uuid4(version)&&!history.contains(version)&&a.history()==QStringList{version}+history);
                CHECK(now.head()["kind"]=="restore"&&now.head()["restoredFrom"]==Object{{"type","generation"},{"ref",sourceRef}});
                CHECK(book["previous"]==current["version"]&&book["rules"]==selected["rules"]&&book["bindings"]==selected["bindings"]);
                CHECK(book["autoIn"]==false&&book["autoOut"]==false);
                CHECK(late?book==payload:book["version"]!=payload["version"]);
            }else{
                CHECK(a.history()==history&&a.book()==current&&now.values()["rules"]==before.values()["rules"]);
                const auto copies=rows(a,"受信/Chosen",int(applied));
                if(!applied){CHECK(a.state()==state);return;}
                const auto data=a.state(),items=data["items"].toObject(),undo=data["undo"].toObject();
                const auto key=copies.first().id;
                CHECK(uuid4(key)&&inbox.first().msg.subject=="Target"&&copies.first().msg.subject=="Target");
                CHECK(copies.first().state["origin"]==inbox.first().id);
                CHECK(items==Object{{key,copies.first().state}}&&data["version"]==operation);
                CHECK(undo==Object{{"run",operation},{"rules",current["version"]},{"before",Object{{key,QJsonValue::Null}}},{"after",items}});
                CHECK(late?data==payload:!payload["items"].toObject().contains(key));
            }
        };
        // 同じ G の結果確認では実処理を再実行せず、本人の中止承認または確定結果だけを追記する。
        const auto expected=late?Result::Current:Result::NotSaved;
        CHECK(account.verifyOperation(id,late,!late)==expected);
        const auto recovered=tree(f.parent);
        const auto added=additions(recovered,stopped);
        const auto end=relative(series.path/"outcomes"/name);
        CHECK(added.size()==1&&added.contains(end));
        const auto outcome=parse(added.at(end).second);
        CHECK(outcome["id"]==id&&outcome["status"]==(late?"done":"aborted"));
        CHECK(late?outcome["commit"]==interrupted.refs.value(id):outcome["commit"].isNull());
        checkResult(late,id);
        CHECK(f.account().verifyOperation(id,late,!late)==expected&&f.account().verifyOperation(id)==expected);
        checkResult(late,id);
        CHECK(tree(f.parent)==recovered);
        if(!late){
            // 中止後にだけ改めて承認。旧 G は未保存のままで、別の G が一件だけ増える。
            auto fresh=f.account();
            QString approved;
            if(restore)restoreSelected(fresh);
            else{
                auto next=trial(fresh);gg::Job job;
                approved=next.operationId;
                CHECK(approved!=id&&fresh.apply(next,job).committed==1);
            }
            const auto next=inspect(series).head()["id"].toString();
            CHECK(restore||next==approved);
            CHECK(uuid4(next)&&next!=id&&fresh.verifyOperation(next)==Result::Current&&fresh.verifyOperation(id)==Result::NotSaved);
            checkResult(true,next);
            CHECK(additions(tree(f.parent),recovered).size()==5);
        }
    });
}
}
void operationStops(){
    for(bool restore:{false,true})for(bool late:{false,true})operation_stop::run(restore,late);
}
