#pragma once

// test_generation_store.cpp の停止・再読込手順を、実際の新設登録にも適用する。
void registrationStops(){
    using generation_fixture::tree;
    for(std::string_view stage:{"after-manifest","before-commit-link","after-commit-link","after-outcome-sync"}){
        generation_fixture::Fixture f;
        const auto original=tree(f.parent);
        const bool reserved=stage=="after-manifest",pending=stage=="before-commit-link";
        const bool done=stage=="after-outcome-sync";
        auto writer=[&](auto stop){
            bool completing=false;
            auto loc=f.locator([&](const char* point){
                if(std::string_view(point)=="writing-managed-completion")completing=true;
                if(reserved||completing)stop(point);
            });
            loc->registerMailbox(loc->newMailbox().token,1);
        };
        auto reader=[&](const generation_fixture::Tree& stopped){
            CHECK(tree(f.parent)==stopped);
            for(const auto& [path,value]:original)CHECK(stopped.at(path)==value);
            catalog::Session before(f.root,f.config);before.readDevice();
            CHECK(before.boxes.size()==1&&before.boxes[0].managed()&&before.manifest["revision"]==2);
            const auto a=before.boxes[0].accountId,q=before.shared.head()["groupId"].toString();
            CHECK(uuid4(a)&&uuid4(q)&&before.shared.commits.size()==2);
            const auto u=before.stream("managed/"+a),b=before.stream("box/"+a);
            const auto proof=inspect(u),initial=inspect(b);
            auto loc=f.locator();
            auto recover=[&]{return loc->registerMailbox(loc->confirmMailbox(a,2));};
            const auto listed=loc->resolve(f.root/a.toStdString());
            CHECK(listed.accountId==a&&listed.writable==done&&listed.needsReview==!done);
            QString g;
            if(reserved){
                CHECK(proof.empty()&&initial.empty()&&before.binding.commits.size()==1);
            }else{
                CHECK(before.binding.commits.size()==2&&before.binding.head()["groupId"]==q);
                CHECK(initial.commits.size()==1&&initial.head()["groupId"]==q);
                CHECK(proof.entries==1&&proof.commits.size()==int(!pending));
                CHECK(proof.pending.size()==int(pending)&&proof.uncertain.size()==int(!pending&&!done));
                CHECK(proof.heads.size()==int(!pending));
                g=pending?proof.pending.first():proof.heads.first();
                CHECK(verify(u,g)==(pending?Result::Pending:done?Result::Current:Result::Uncertain));
                const auto check=parse(generation_fixture::bytes(u.checks/(g.toStdString()+".json")));
                CHECK(check["groupId"]==q&&check["stream"]==u.name&&check["id"]==g);
                CHECK(check["requires"].toArray()==QJsonArray{before.shared.ref(true),before.binding.ref(true),initial.ref(true)});
            }
            CHECK(tree(f.parent)==stopped);
            if(pending){
                CHECK(rejectsWith(Code::Conflict,recover)&&tree(f.parent)==stopped);
                // U の中止承認画面はない。排他下で明示的な中止要求だけを検査する。
                io::Directory profile(before.d,false,true),device(f.config,false,true);
                io::WriteLock dataLock(profile),deviceLock(device);
                CHECK(verify(u,g,false,true,[&]{
                    dataLock.check();deviceLock.check();
                    CHECK(inspect(before.ledger).ref()==before.shared.ref()&&inspect(before.terminal).ref()==before.binding.ref());
                    CHECK(inspect(b).ref()==initial.ref());
                })==Result::NotSaved);
                CHECK(verify(u,g)==Result::NotSaved&&inspect(u).commits.isEmpty());
            }else{
                const auto recovered=recover();
                CHECK(recovered.writable&&recovered.accountId==a);
                catalog::Session last(f.root,f.config);last.readDevice();
                CHECK(last.shared.refs==before.shared.refs&&last.manifest==before.manifest);
                const auto finished=inspect(u),box=inspect(b);
                CHECK(last.binding.commits.size()==2&&last.binding.head()["groupId"]==q);
                CHECK(box.commits.size()==1&&box.head()["groupId"]==q);
                CHECK(finished.entries==1&&finished.commits.size()==1&&finished.head()["groupId"]==q);
                CHECK(finished.head()["requires"].toArray()==QJsonArray{last.shared.ref(true),last.binding.ref(true),box.ref(true)});
                if(reserved)g=finished.heads.first();
                CHECK(finished.heads==QStringList{g}&&verify(u,g)==Result::Current);
            }
            const auto final=tree(f.parent);
            for(const auto& [path,value]:stopped)CHECK(final.at(path)==value);
            const auto outcome=u.path/"outcomes"/(g.toStdString()+".json");
            CHECK(parse(generation_fixture::bytes(outcome))["status"]==(pending?"aborted":"done"));
            if(!reserved)CHECK(final.size()==stopped.size()+size_t(!done));
            loc=f.locator();
            if(pending){
                // 端末の証拠を消して別の U を発行し直すことは許さない。
                CHECK(rejectsWith(Code::Reconfirm,recover)&&!loc->resolve(listed.account).writable);
            }else CHECK(recover().accountId==a&&loc->resolve(listed.account).writable);
            CHECK(tree(f.parent)==final);
        };
        std::cout<<"registration "<<stage<<std::endl;
        interruptAndReopen(stage,writer,[&]{return tree(f.parent);},reader);
    }
}
