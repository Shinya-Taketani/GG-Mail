#pragma once
// Included by test_accounts_v2.cpp. Use only Box's isolated M2 and explicit X2.
namespace recovery_review {
using generation_fixture::tree;
using generation_fixture::Tree;
using Locator=std::shared_ptr<StorageLocator>;

void retained(const Tree& old,const Tree& now){
    for(const auto& [key,value]:old){
        const auto found=now.find(key);
        CHECK(found!=now.end()&&found->second==value);
    }
}
void denyChanges(const Locator& loc,const fs::path& path){
    const auto m=loc->resolve(path);
    CHECK(m.needsReview&&!m.writable);
    mail::Message msg;msg.body="Synthetic denied";
    CHECK(rejects([&]{gg::Account(path,loc).createDraft(msg);})==Code::Reconfirm);
    CHECK(rejects([&]{gg::Account a(path,loc);a.save(a.book());})==Code::Reconfirm);
}
void saveData(const Locator& loc,const Mailbox& m,int previous){
    gg::Account a(m.account,loc);int errors=0;
    CHECK(a.writable()&&a.rows({"草稿"},errors).size()==previous&&!errors);
    mail::Message msg;msg.body="Synthetic retained "+m.accountId.toStdString();
    const auto path=a.createDraft(msg);
    CHECK(mail::readDraft(path).body==msg.body&&a.rows({"草稿"},errors).size()==previous+1&&!errors);
    if(m.managed())CHECK(path.parent_path()==m.drafts);
    const auto history=a.history();
    a.save(a.book());
    const auto saved=a.book();
    CHECK(saved["owner"]==m.owner&&saved["rules"].isArray()&&saved["rules"].toArray().isEmpty());
    CHECK(a.history().size()==history.size()+1);
}
void isolatedLegacy(){
    {
        Box b;const auto extra=b.root/"Extra";
        CHECK(fs::create_directory(extra)&&!::chmod(extra.c_str(),0775));
        const auto before=tree(extra);
        for(int i=0;i<2;++i){
            const auto loc=b.locator();
            CHECK(loc->list().size()==2&&local(*loc).writable);
            denyChanges(loc,extra);saveData(loc,local(*loc),i);
            struct stat st{};
            CHECK(!::stat(extra.c_str(),&st)&&(st.st_mode&0777)==0775&&tree(extra)==before);
        }
    }
    for(bool inside:{false,true})for(bool replace:{false,true}){
        Box b(true);auto loc=b.locator();const auto old=local(*loc);
        const auto managed=loc->registerMailbox(loc->newMailbox().token,1);
        saveData(loc,old,0);
        const auto file=old.account/"受信/synthetic.txt";
        put(file,"\f! r:1\r\nFrom: synthetic@example.invalid\r\nSubject: Synthetic\r\n\r\nProtected original\r\n");
        gg::Account original(old.account,loc);original.createFolder("受信/Target");
        auto parsed=gg::parse("Synthetic\n\t\"From:\" が \"synthetic@example.invalid\" を含む\n\t→ \"Target\"に移動する\n",
                              original.folders().keys());
        CHECK(parsed.error.isEmpty()&&parsed.rules.size()==1);
        auto book=original.book();book["rules"]=parsed.rules;original.save(book);
        gg::Job job;auto plan=original.trial({"受信"},original.book(),job);
        CHECK(plan.changed==1&&original.apply(plan,job).committed==1&&original.undo(original.confirmUndo())==1);
        const auto held=(inside?b.root:b.parent)/"retained";
        const auto data=tree(old.account),key=tree(old.base),catalogData=tree(b.d()/"catalog"),binding=tree(b.y()/"binding");
        fs::rename(old.account,held);
        if(replace)CHECK(fs::create_directories(old.account/"受信"));
        const auto incoming=replace?tree(old.account):Tree{};
        for(int i=0;i<4;++i){
            if(i>=2)loc=b.locator();
            CHECK(loc->list().size()==(inside?3u:2u)&&loc->resolve(old.account).registered&&!original.writable());
            denyChanges(loc,old.account);
            if(inside){
                const auto moved=loc->resolve(held);CHECK(!moved.registered);
                denyChanges(loc,held);
                CHECK(rejects([&]{loc->registerMailbox(moved.token,2,true);})==Code::Reconfirm);
            }
            saveData(loc,managed,i);
            CHECK(tree(held)==data&&tree(old.base)==key&&tree(b.d()/"catalog")==catalogData&&tree(b.y()/"binding")==binding);
            CHECK(replace?tree(old.account)==incoming:!fs::exists(old.account));
        }
    }
}

// Leave exactly one reserved A with no T entry. A candidate token cannot
// be revived by listing the original inode under a different name.
QString interruptLegacy(const Box& b,const Locator& loc,const Mailbox& candidate){
    CHECK(rejects([&]{loc->registerMailbox(candidate.token,1);})==Code::Interrupted);
    const auto doc=manifest(b);const auto rows=doc["mailboxes"].toArray();
    CHECK(doc["revision"]==2&&rows.size()==1&&rows.first().toObject()["legacyName"]=="Local");
    const auto id=rows.first().toObject()["accountId"].toString();
    CHECK(uuid4(id)&&loc->resolve(candidate.account).accountId==id&&!local(*loc).writable);
    return id;
}
void recoverLegacy(const Box& b,const Locator& loc,const QString& id){
    const auto catalogData=tree(b.d()/"catalog");const auto install=bytes(b.config/"installation.json");
    const auto m=loc->registerMailbox(loc->confirmMailbox(id,2));
    CHECK(m.writable&&m.accountId==id&&m.profileId==b.profile());
    const auto after=tree(b.parent);auto restart=b.locator();
    CHECK(restart->registerMailbox(id,2,true).accountId==id);
    CHECK(rejects([&]{restart->registerMailbox(id,1,true);})==Code::Conflict);
    CHECK(tree(b.parent)==after&&tree(b.d()/"catalog")==catalogData&&bytes(b.config/"installation.json")==install);
    CHECK(restart->view().revision==2&&manifest(b)["mailboxes"].toArray().size()==1);
}
void recoveryTarget(){
    for(std::string_view route:{"account","restarted-account","candidate"})
        for(std::string_view timing:{"before-call","before-lock","after-lock"}){
        Box b;int stops=0,swaps=0;
        const auto path=b.root/"Local",held=(timing=="before-call"?b.root:b.parent)/"retained";
        bool armed=false;
        auto exchange=[&]{
            fs::rename(path,held);CHECK(fs::create_directories(path/"受信"));++swaps;
        };
        auto hook=[&](const char* stage){
            if(!stops&&std::string_view(stage)=="after-manifest"){++stops;throw Error(Code::Interrupted);}
            if(armed&&!swaps&&stage==timing)exchange();
        };
        auto loc=b.locator(hook);auto candidate=local(*loc);
        put(path/"受信/test.txt","\f! r:1\r\nSubject: Synthetic recovery\r\n\r\nProtected original\r\n");
        saveData(loc,candidate,0);
        const auto data=tree(path),key=tree(candidate.base);
        const auto id=interruptLegacy(b,loc,candidate);CHECK(stops==1);
        if(route=="restarted-account")loc=b.locator(hook);
        const auto approval=loc->confirmMailbox(route=="candidate"?candidate.token:id,2);
        const auto config=tree(b.config),profile=tree(b.d());
        armed=true;
        if(timing=="before-call"){exchange();CHECK(loc->list().size()==2);}
        const auto first=rejects([&]{loc->registerMailbox(approval);});
        CHECK(swaps==1&&first==(route=="candidate"&&timing=="before-call"?Code::Conflict:Code::Reconfirm));
        const auto changed=loc->resolve(path);
        CHECK(changed.accountId==id&&changed.needsReview&&!changed.writable);
        CHECK(rejects([&]{loc->registerMailbox(approval);})==(route=="candidate"?Code::Conflict:Code::Reconfirm));
        CHECK(rejects([&]{loc->registerMailbox(id,2,true);})==Code::Reconfirm);
        if(timing=="before-call"){
            const auto moved=loc->resolve(held);
            CHECK(moved.token!=candidate.token&&moved.needsReview&&!moved.writable);
            CHECK(rejects([&]{loc->registerMailbox(moved.token,2);})==Code::Reconfirm);
            CHECK(!fs::exists(moved.base));
        }
        CHECK(tree(b.config)==config&&tree(b.d())==profile&&tree(held)==data&&tree(path).size()==1);
        armed=false;fs::rename(path,b.parent/"replacement");fs::rename(held,path);
        recoverLegacy(b,loc,id);CHECK(tree(candidate.base)==key&&tree(path)==data);
    }
    Box a,b;int hits=0;
    auto left=a.locator([&](const char* s){if(std::string_view(s)=="after-manifest"){++hits;throw Error(Code::Interrupted);}});
    const auto id=interruptLegacy(a,left,local(*left));CHECK(hits==1);
    const auto approval=left->confirmMailbox(id,2);
    auto right=b.locator();const auto other=right->registerMailbox(local(*right).token,1);
    CHECK(other.accountId!=id&&right->view().revision==2);
    const auto before=tree(b.parent);
    CHECK(rejects([&]{right->registerMailbox(approval);})==Code::Conflict&&tree(b.parent)==before);
    CHECK(rejects([&]{left->confirmMailbox(id,1);})==Code::Conflict);
    CHECK(left->registerMailbox(approval).accountId==id);
    auto fresh=a.locator();CHECK(fresh->registerMailbox(fresh->newMailbox().token,2).accountId!=id);
    const auto current=tree(a.parent);
    CHECK(rejects([&]{left->registerMailbox(approval);})==Code::Conflict&&tree(a.parent)==current);
}

void recoveryConfiguration(){
    for(bool directory:{false,true})for(std::string_view timing:{"before-call","before-lock","after-lock","writing-binding","writing-accounts"}){
        Box b;int stops=0,swaps=0;
        auto loc=b.locator([&](const char* s){if(std::string_view(s)=="after-manifest"){++stops;throw Error(Code::Interrupted);}});
        const auto id=interruptLegacy(b,loc,local(*loc));CHECK(stops==1);
        // accounts.json is published only on an explicitly prepared new I.
        const bool fresh=timing=="writing-accounts";
        const auto config=fresh?b.parent/"new/gg-mail-v2":b.config,held=b.parent/"held-config";
        if(fresh)prepareDevice(config);
        const auto installation=bytes(config/"installation.json");
        const auto profile=tree(b.d());Tree original,replacement;
        auto exchange=[&]{
            ++swaps;
            if(directory){
                fs::rename(config,held);fs::copy(held,config,fs::copy_options::recursive);
                original=tree(held);
            }else writeDocument(config/"installation.json",{{"format",1},{"installationId",newId()}});
            replacement=tree(config);
        };
        auto recovery=std::make_shared<StorageLocator>(b.root,config,newId,[&](const char* s){
            if(!swaps&&s==timing)exchange();
        });
        const auto confirmation=recovery->confirmMailbox(id,2);
        if(timing=="before-call")exchange();
        CHECK(rejects([&]{recovery->registerMailbox(confirmation);})==Code::Reconfirm);
        CHECK(swaps==1&&tree(config)==replacement&&tree(b.d())==profile);
        if(directory){
            CHECK(tree(held)==original);
            fs::rename(config,b.parent/"copy");fs::rename(held,config);
        }else put(config/"installation.json",installation);
        if(fresh){
            const auto y=config/"profiles"/b.profile().toStdString();
            CHECK(fs::is_empty(y));
            const auto pending=tree(config);
            CHECK(rejects([&]{recovery->confirmMailbox(id,2);})==Code::Reconfirm&&tree(config)==pending);
        }
        recoverLegacy(b,b.locator(),id);
    }
}

void renamedCandidate(){
    // M2 binds a legacy name at initialization. A moved inode is ineligible
    // until returned to its original name, then needs a newly issued token.
    for(std::string_view kind:{"rename","recreate-old","rename-back","same-name-replacement"}){
        Box b;auto loc=b.locator();const auto old=local(*loc);
        CHECK(local(*loc).token==old.token);
        const auto data=tree(old.account);
        const auto held=(kind=="same-name-replacement"?b.parent:b.root)/"Retained";
        fs::rename(old.account,held);
        if(kind=="recreate-old"||kind=="same-name-replacement")CHECK(fs::create_directories(old.account/"受信"));
        const auto moved=loc->resolve(kind=="same-name-replacement"?old.account:held);
        CHECK(moved.token!=old.token&&loc->resolve(moved.account).token==moved.token&&moved.needsReview&&!moved.writable);
        const auto changed=tree(b.parent);
        CHECK(rejects([&]{loc->registerMailbox(old.token,1);})==Code::Conflict);
        CHECK(rejects([&]{loc->registerMailbox(moved.token,1);})==Code::Reconfirm);
        CHECK(tree(b.parent)==changed);
        if(fs::exists(old.account))fs::rename(old.account,b.parent/"replacement");
        fs::rename(held,old.account);const auto live=local(*loc);
        CHECK(live.writable&&live.token!=moved.token&&live.token!=old.token);
        CHECK(rejects([&]{loc->registerMailbox(moved.token,1);})==Code::Conflict);
        QString id;
        if(kind=="rename-back"){
            std::promise<void> go;const auto ready=go.get_future().share();
            auto attempt=[&]()->QString{
                ready.get();
                try{return loc->registerMailbox(live.token,1).accountId;}
                catch(const Error& e){CHECK(e.code==Code::Conflict);return {};}
            };
            auto worker=std::async(std::launch::async,attempt);go.set_value();
            const auto one=attempt(),two=worker.get();CHECK(one.isEmpty()!=two.isEmpty());
            id=one.isEmpty()?two:one;
        }else id=loc->registerMailbox(live.token,1).accountId;
        CHECK(uuid4(id)&&loc->view().revision==2&&manifest(b)["mailboxes"].toArray().size()==1);
        const auto after=tree(b.parent);
        CHECK(rejects([&]{loc->registerMailbox(live.token,1);})==Code::Conflict);
        CHECK(rejects([&]{loc->registerMailbox(old.token,2);})==Code::Conflict);
        const auto again=loc->registerMailbox(live.token,2);
        CHECK(again.writable&&again.accountId==id&&again.base==old.base&&tree(b.parent)==after);
        const auto proof=loc->confirmMailbox(id,2);
        fs::rename(old.account,held);CHECK(fs::create_directories(old.account/"受信"));
        const auto swapped=tree(b.parent);
        CHECK(loc->resolve(old.account).needsReview&&rejects([&]{loc->registerMailbox(proof);})==Code::Reconfirm);
        CHECK(tree(held)==data&&tree(b.parent)==swapped);
    }
}

void transientExhaustion(){
    struct rlimit limit{};CHECK(!::getrlimit(RLIMIT_NOFILE,&limit)&&limit.rlim_max>=64);
    Box b;const auto child=::fork();CHECK(child>=0);
    if(!child){
        try{
            auto effective=limit;effective.rlim_cur=64;
            CHECK(!::setrlimit(RLIMIT_NOFILE,&effective));
            CHECK(!::getrlimit(RLIMIT_NOFILE,&effective)&&effective.rlim_cur==64);
            auto loc=b.locator();const auto old=local(*loc);CHECK(old.writable&&!old.needsReview);
            {
                struct Exhaustion {
                    std::vector<int> descriptors;
                    ~Exhaustion(){for(int fd:descriptors)::close(fd);}
                } openFiles;
                openFiles.descriptors.reserve(64);
                for(;;){
                    const int fd=::open("/dev/null",O_RDONLY|O_CLOEXEC);
                    if(fd<0)break;
                    openFiles.descriptors.push_back(fd);
                }
                CHECK(errno==EMFILE&&!openFiles.descriptors.empty());
                CHECK(rejects([&]{io::Directory d(b.root);})==Code::Resource);
                CHECK(rejects([&]{loc->list();})==Code::Resource);
                CHECK(rejects([&]{loc->view();})==Code::Resource);
            }
            const auto current=local(*loc);CHECK(current.token==old.token&&current.writable&&!current.needsReview);
            mail::Message msg;msg.body="Synthetic resource recovery";
            const auto file=gg::Account(current.account,loc).createDraft(msg);
            CHECK(mail::readDraft(file).body==msg.body);
            ::_exit(0);
        }catch(int line){std::cerr<<"transientExhaustion failed at line "<<line<<'\n';::_exit(1);}
        catch(...){::_exit(2);}
    }
    CHECK(exited(child,0));struct rlimit after{};
    CHECK(!::getrlimit(RLIMIT_NOFILE,&after)&&limit.rlim_cur==after.rlim_cur&&limit.rlim_max==after.rlim_max);
}

void injectedManaged(){
    for(bool append:{false,true})for(std::string_view stage:{"after-manifest","after-binding"}){
        Box b(append);int hits=0;QString id;Tree injected;
        const auto old=tree(b.root/"Local"),binding=tree(b.y()/"binding");
        auto loc=b.locator([&](const char* s){
            if(stage!=s||hits)return;
            ++hits;
            const auto rows=manifest(b)["mailboxes"].toArray();CHECK(rows.size()==(append?2:1));
            id=rows.last().toObject()["accountId"].toString();CHECK(uuid4(id));
            const auto base=b.d()/"accounts"/id.toStdString();
            CHECK(fs::create_directories(base/"drafts"));
            put(base/"drafts/marker.txt","Synthetic external marker");injected=tree(base);
        });
        const auto token=loc->newMailbox().token;
        CHECK(rejects([&]{loc->registerMailbox(token,1);})==Code::Reconfirm);
        CHECK(hits==1&&manifest(b)["revision"]==2&&tree(b.root/"Local")==old);
        if(stage=="after-manifest")CHECK(tree(b.y()/"binding")==binding);
        const auto stable=tree(b.parent);
        for(const auto& current:{loc,b.locator()}){
            const auto m=current->resolve(b.root/id.toStdString());CHECK(m.registered&&m.accountId==id);
            denyChanges(current,m.account);
            CHECK(rejects([&]{current->registerMailbox(id,2,true);})==Code::Reconfirm);
            CHECK(tree(m.base)==injected&&!fs::exists(b.stream("managed/"+id).path));
        }
        CHECK(rejects([&]{loc->registerMailbox(token,2,true);})==Code::Reconfirm&&tree(b.parent)==stable);
        if(append)saveData(loc,local(*loc),0);
    }
}

void incompleteConfiguration(){
    for(std::string_view kind:{"empty","lock-only","removed-unbound","removed-bound"}){
        Box b(kind=="removed-bound");auto loc=b.locator();const auto token=local(*loc).token;
        if(kind=="empty"||kind=="lock-only"){
            fs::rename(b.config,b.parent/"held");
            io::Directory cfg(b.config,true,true);
            if(kind=="lock-only"){io::WriteLock lock(cfg);}
        }else fs::rename(b.config/"installation.json",b.parent/"held-installation");
        const auto stable=tree(b.parent);
        CHECK(rejects([&]{prepareDevice(b.config);})==Code::Reconfirm);
        CHECK(rejects([&]{loc->registerMailbox(token,1,true);})==(kind=="empty"?Code::Permission:Code::Reconfirm));
        CHECK(!fs::exists(b.config/"installation.json")&&tree(b.parent)==stable);
    }
}

// A failed link and a failure after publication have different contracts.
// In particular a durable intent is not a committed account. A missing
// outcome for a visible commit can be reconciled with a fresh confirmation.
enum class Phase { Before, Checked, Pending, Unknown, Done };
struct Boundary {
    std::string_view stage;
    Code error;
    Phase phase;
};
constexpr Boundary links[]={
    {"before-object-link",Code::Interrupted,Phase::Before},
    {"after-object-link",Code::Uncertain,Phase::Before},
    {"after-object-sync",Code::Uncertain,Phase::Before},
    {"before-intent-link",Code::Interrupted,Phase::Checked},
    {"after-intent-link",Code::Uncertain,Phase::Pending},
    {"after-intent-sync",Code::Uncertain,Phase::Pending},
    {"before-commit-link",Code::Interrupted,Phase::Pending},
    {"after-commit-link",Code::Uncertain,Phase::Unknown},
    {"after-commit-sync",Code::Uncertain,Phase::Unknown},
    {"before-outcome-link",Code::Uncertain,Phase::Unknown},
    {"after-outcome-link",Code::Uncertain,Phase::Done},
    {"after-outcome-sync",Code::Uncertain,Phase::Done}
};
bool published(Phase phase){return phase==Phase::Unknown||phase==Phase::Done;}
void checkPhase(const gen::Snapshot& s,Phase phase,int initial){
    CHECK(s.commits.size()==initial+int(published(phase)));
    CHECK(s.pending.size()==int(phase==Phase::Pending)&&s.uncertain.size()==int(phase==Phase::Unknown));
    CHECK(s.entries==s.commits.size()+s.pending.size());
    if(phase==Phase::Unknown)CHECK(s.uncertain==s.heads);
}
void registrationWrites(){
    for(bool terminal:{false,true})for(const auto& boundary:links){
        Box b;int hits=0;bool writing=false;
        const auto stream=b.stream(terminal?"binding":"catalog");
        const auto installation=bytes(b.config/"installation.json");
        auto loc=b.locator([&](const char* stage){
            if(std::string_view(stage)==(terminal?"writing-binding":"writing-manifest"))writing=true;
            if(writing&&stage==boundary.stage){++hits;throw Error(Code::Interrupted);}
        });
        const auto token=local(*loc).token;
        CHECK(rejects([&]{loc->registerMailbox(token,1);})==boundary.error&&hits==1);
        const auto interrupted=gen::inspect(stream);
        checkPhase(interrupted,boundary.phase,1);
        const auto ledger=b.stream("catalog");const auto catalogData=gen::inspect(ledger);
        CHECK(catalogData.heads.size()==1);
        const auto ref=catalogData.commits.value(catalogData.heads.front())["values"].toObject()["manifest"].toObject();
        const auto doc=gen::readObject(ledger,ref);
        const bool reserved=terminal||published(boundary.phase);
        const auto rows=doc["mailboxes"].toArray();
        CHECK(rows.size()==int(reserved)&&doc["revision"]==1+int(reserved));
        const auto id=reserved?rows.first().toObject()["accountId"].toString():QString{};
        if(reserved)CHECK(uuid4(id));
        if(!terminal)CHECK(gen::inspect(b.stream("binding")).commits.size()==1);
        const auto stopped=tree(b.parent);auto restart=b.locator();
        auto resume=[&]{
            return reserved?restart->registerMailbox(restart->confirmMailbox(id,2)):
                            restart->registerMailbox(local(*restart).token,1);
        };
        if(boundary.phase==Phase::Pending){
            CHECK(!local(*restart).writable&&rejects(resume)==Code::Conflict);
            CHECK(tree(b.parent)==stopped);
            continue;
        }
        const auto m=resume();
        CHECK(m.writable&&m.registered&&m.profileId==b.profile()&&(!reserved||m.accountId==id));
        CHECK(restart->view().revision==2&&manifest(b)["mailboxes"].toArray().size()==1);
        checkPhase(gen::inspect(ledger),Phase::Done,1);
        checkPhase(gen::inspect(b.stream("binding")),Phase::Done,1);
        CHECK(bytes(b.config/"installation.json")==installation);
        retained(stopped,tree(b.parent));
    }
    // On M2, empty accounts.json is published once per new device. A
    // half-created Y2 cannot be silently adopted by opening a locator.
    for(std::string_view boundary:{"before-object-link","after-object-link","after-object-sync"}){
        Box b(true);const auto old=local(*b.locator());
        const auto config=b.parent/"new/gg-mail-v2";prepareDevice(config);
        const auto y=config/"profiles"/b.profile().toStdString();const auto mail=tree(b.root);
        int hits=0;bool writing=false;
        StorageLocator device(b.root,config,newId,[&](const char* stage){
            if(std::string_view(stage)=="writing-accounts")writing=true;
            if(writing&&stage==boundary){++hits;throw Error(Code::Interrupted);}
        });
        const auto proof=device.confirmMailbox(old.accountId,1);
        const bool visible=boundary!="before-object-link";
        CHECK(rejects([&]{device.registerMailbox(proof);})==(visible?Code::Uncertain:Code::Interrupted));
        CHECK(hits==1&&fs::exists(y/"accounts.json")==visible&&!fs::exists(y/"binding")&&tree(b.root)==mail);
        const auto stable=tree(b.parent);StorageLocator reopened(b.root,config);
        CHECK(!local(reopened).writable);
        CHECK(rejects([&]{reopened.confirmMailbox(old.accountId,1);})==(visible?Code::Conflict:Code::Reconfirm));
        CHECK(tree(b.parent)==stable&&local(*b.locator()).writable);
    }
}

void completionBoundary(const Boundary& boundary,bool inside){
    Box b;int hits=0;bool writing=false;
    auto loc=b.locator([&](const char* stage){
        if(std::string_view(stage)=="writing-managed-completion")writing=true;
        if((writing||!inside)&&stage==boundary.stage){++hits;throw Error(Code::Interrupted);}
    });
    const auto token=loc->newMailbox().token;
    CHECK(rejects([&]{loc->registerMailbox(token,1);})==boundary.error&&hits==1);
    const auto rows=manifest(b)["mailboxes"].toArray();CHECK(rows.size()==1);
    const auto id=rows.first().toObject()["accountId"].toString();CHECK(uuid4(id));
    const auto st=b.stream("managed/"+id);checkPhase(gen::inspect(st),boundary.phase,0);
    const auto stopped=tree(b.parent),catalogData=tree(b.d()/"catalog"),binding=tree(b.y()/"binding");
    auto restart=b.locator();const auto before=restart->resolve(b.root/id.toStdString());
    CHECK(before.writable==(boundary.phase==Phase::Done)&&before.needsReview==!before.writable);
    if(!before.writable)CHECK(rejects([&]{restart->registerMailbox(id,2,true);})==Code::Reconfirm);
    auto recover=[&]{return restart->registerMailbox(restart->confirmMailbox(id,2));};
    if(boundary.phase==Phase::Pending||boundary.phase==Phase::Checked){
        // Pending intent or prior local check with no completed U. Neither
        // permits replacing the missing proof with a second local operation.
        CHECK(rejects(recover)==(boundary.phase==Phase::Pending?Code::Conflict:Code::Reconfirm));
        CHECK(tree(b.parent)==stopped);
        return;
    }
    const auto selected=recover();
    CHECK(selected.writable&&selected.accountId==id&&selected.profileId==b.profile());
    CHECK(restart->view().revision==2&&tree(b.d()/"catalog")==catalogData&&tree(b.y()/"binding")==binding);
    checkPhase(gen::inspect(st),Phase::Done,0);
    retained(stopped,tree(b.parent));
}
void completionRecovery(){
    for(const auto& boundary:links)completionBoundary(boundary,true);
    for(std::string_view stage:{"before-managed-area-sync","after-managed-area-sync","writing-managed-completion","after-managed-completion"})
        completionBoundary({stage,Code::Interrupted,stage=="after-managed-completion"?Phase::Done:Phase::Before},false);
    for(bool base:{false,true}){
        Box b;auto loc=b.locator();const auto m=loc->registerMailbox(loc->newMailbox().token,1);
        saveData(loc,m,0);const auto approval=loc->confirmMailbox(m.accountId,2);
        const auto path=base?m.base:m.drafts;
        fs::rename(path,b.parent/"held");CHECK(fs::create_directory(path));const auto after=tree(b.parent);
        for(const auto& current:{loc,b.locator()}){
            denyChanges(current,m.account);
            CHECK(rejects([&]{current->registerMailbox(approval);})==Code::Reconfirm);
            CHECK(tree(b.parent)==after);
        }
    }
}

void individualApprovals(){
    // A different installation lacks U legitimately. Deleting an already
    // recorded U on the original device is covered by individualRecovery().
    for(int n:{1,2,3})for(bool reverse:{false,true}){
        Box b(true);const auto loc=b.locator();const auto legacy=local(*loc);
        std::vector<Mailbox> boxes;
        for(int i=0;i<n;++i)boxes.push_back(loc->registerMailbox(loc->newMailbox().token,i+1));
        for(const auto& m:loc->list()){
            saveData(loc,m,0);gg::Account a(m.account,loc);
            a.save(a.book());CHECK(a.history().size()==2);
        }
        const auto original=tree(b.root),initialConfig=tree(b.config);
        const auto config=b.parent/"new/gg-mail-v2";prepareDevice(config);
        const auto y=config/"profiles"/b.profile().toStdString();
        auto reopen=[&]{return std::make_shared<StorageLocator>(b.root,config);};
        const int revision=n+1;
        auto start=reopen();
        CHECK(start->registerMailbox(start->confirmMailbox(legacy.accountId,revision)).writable);
        if(reverse)std::reverse(boxes.begin(),boxes.end());
        for(int i=0;i<n;++i){
            auto device=reopen();const auto& m=boxes[i];
            const auto listed=device->list();
            CHECK(listed.size()==boxes.size()+1&&device->view().revision==revision);
            CHECK(std::count_if(listed.begin(),listed.end(),[](const auto& item){
                return item.writable&&!item.needsReview;
            })==i+1);
            const auto stable=tree(config);
            CHECK(rejects([&]{device->registerMailbox(m.accountId,revision,true);})==Code::Reconfirm);
            CHECK(rejects([&]{device->registerMailbox(device->newMailbox().token,revision);})==Code::Reconfirm);
            const auto approval=device->confirmMailbox(m.accountId,revision);
            auto parallel=reopen();const auto stale=parallel->confirmMailbox(m.accountId,revision);
            CHECK(tree(config)==stable);
            const auto recovered=device->registerMailbox(approval);
            CHECK(recovered.writable&&recovered.accountId==m.accountId&&recovered.profileId==legacy.profileId);
            const auto after=tree(config);
            // The old receipt predates T and U. Only a new confirmation
            // may be replayed, and it must preserve all previously saved refs.
            CHECK(rejects([&]{parallel->registerMailbox(stale);})==Code::Reconfirm);
            CHECK(parallel->registerMailbox(parallel->confirmMailbox(m.accountId,revision)).accountId==m.accountId);
            if(i+1<n){
                CHECK(rejects([&]{device->registerMailbox(legacy.accountId,revision,true);})==Code::Reconfirm);
                CHECK(rejects([&]{device->registerMailbox(m.accountId,revision,true);})==Code::Reconfirm);
            }
            for(int j=0;j<n;++j){
                const auto& peer=boxes[j];
                const auto observed=device->resolve(peer.account);
                CHECK(observed.writable==(j<=i)&&observed.needsReview==(j>i));
                CHECK(fs::exists(y/"managed"/peer.accountId.toStdString())==(j<=i));
            }
            retained(stable,after);
            CHECK(tree(config)==after&&tree(b.root)==original&&tree(b.config)==initialConfig);
        }
        auto done=reopen();CHECK(!done->view().needsReview&&done->list().size()==boxes.size()+1);
        CHECK(manifest(b)["mailboxes"].toArray().size()==n+1);
    }
    for(std::string_view boundary:{"before-managed-area-sync","writing-managed-completion","after-managed-completion",
                                   "damaged-peer","damaged-binding"}){
        Box b(true);auto loc=b.locator();
        const auto peer=loc->registerMailbox(loc->newMailbox().token,1);
        const auto target=loc->registerMailbox(loc->newMailbox().token,2);
        const auto config=b.parent/"new/gg-mail-v2";prepareDevice(config);
        const auto y=config/"profiles"/b.profile().toStdString();
        const auto data=tree(b.root);
        int hits=0;bool armed=false;
        StorageLocator device(b.root,config,newId,[&](const char* phase){
            if(armed&&boundary==phase){++hits;throw Error(Code::Interrupted);}
        });
        const auto legacy=local(*loc);
        CHECK(device.registerMailbox(device.confirmMailbox(legacy.accountId,3)).writable);
        if(boundary=="damaged-peer"||boundary=="damaged-binding"){
            const bool damagePeer=boundary=="damaged-peer";
            if(damagePeer)CHECK(device.registerMailbox(device.confirmMailbox(peer.accountId,3)).writable);
            const auto stream=damagePeer?y/"managed"/peer.accountId.toStdString():y/"binding";
            const auto files=mail::children(stream/"objects",false);CHECK(files.size()==1);
            auto corrupt=strictObject(bytes(files.front()));corrupt["unknown"]=true;writeDocument(files.front(),corrupt);
            const auto preserved=tree(stream);
            if(damagePeer){
                CHECK(device.registerMailbox(device.confirmMailbox(target.accountId,3)).writable);
                CHECK(!device.resolve(peer.account).writable);
                CHECK(rejects([&]{device.registerMailbox(device.newMailbox().token,3);})==Code::Reconfirm);
            }else{
                const auto before=tree(config);
                CHECK(rejects([&]{device.confirmMailbox(target.accountId,3);})==Code::Conflict);
                CHECK(tree(config)==before);
            }
            CHECK(tree(stream)==preserved);
        }else{
            const auto proof=device.confirmMailbox(target.accountId,3);armed=true;
            CHECK(rejects([&]{device.registerMailbox(proof);})==Code::Interrupted&&hits==1);
            const auto binding=tree(y/"binding");StorageLocator restarted(b.root,config);
            CHECK(!restarted.resolve(peer.account).writable);
            const auto restored=restarted.registerMailbox(restarted.confirmMailbox(target.accountId,3));
            CHECK(restored.accountId==target.accountId&&restored.writable);
            CHECK(!restarted.resolve(peer.account).writable&&!fs::exists(y/"managed"/peer.accountId.toStdString()));
            CHECK(tree(y/"binding")==binding);
        }
        CHECK(tree(b.root)==data);
    }
}

void isolatedCompletion(){
    for(std::string_view damage:{"unknown","accountId","missing"}){
        Box b(true);auto loc=b.locator();const auto legacy=local(*loc);
        const auto bad=loc->registerMailbox(loc->newMailbox().token,1);
        const auto healthy=loc->registerMailbox(loc->newMailbox().token,2);
        for(const auto& m:{legacy,bad,healthy})saveData(loc,m,0);
        const auto name="managed/"+bad.accountId;
        const auto st=b.stream(name);
        if(damage=="missing")fs::rename(b.bodyPath(name,"proof"),b.parent/"held-proof");
        else{
            // Keep the chain valid so the account-specific proof comparison
            // must reject this body even when all checksums match.
            const auto current=gen::inspect(st);auto body=gen::body(st,current,"proof");
            if(damage=="unknown")body["unknown"]=true;else body["accountId"]=healthy.accountId;
            gen::Change change;change.objects={{"proof",body}};
            change.dependencies=current.head()["requires"].toArray();
            gen::commit(st,current,change);
        }
        loc=b.locator();const auto boxes=loc->list();
        CHECK(boxes.size()==3&&std::count_if(boxes.begin(),boxes.end(),[](const auto& m){return m.writable&&!m.needsReview;})==2);
        const auto config=tree(b.config),data=tree(bad.base),proof=tree(st.path);
        denyChanges(loc,bad.account);
        CHECK(rejects([&]{loc->registerMailbox(loc->confirmMailbox(bad.accountId,3));})==
              (damage=="missing"?Code::Permission:Code::Reconfirm));
        CHECK(tree(b.config)==config&&tree(bad.base)==data);
        for(const auto& m:{legacy,healthy})saveData(loc,m,1);
        retained(config,tree(b.config));
        CHECK(tree(st.path)==proof&&tree(bad.base)==data);
    }
    for(std::string_view damage:{"installation","accounts","binding","manifest","root"}){
        Box b(true);auto loc=b.locator();
        loc->registerMailbox(loc->newMailbox().token,1);loc->registerMailbox(loc->newMailbox().token,2);
        if(damage=="root"){
            fs::rename(b.root,b.parent/"held-root");mail::initialize(b.root);
            const auto original=tree(b.parent);
            CHECK(rejects([&]{loc->list();})==Code::Reconfirm&&tree(b.parent)==original);
            continue;
        }
        const auto path=damage=="installation"?b.config/"installation.json":damage=="accounts"?b.y()/"accounts.json":
            damage=="manifest"?b.manifestPath():b.bodyPath("binding","binding");
        auto corrupt=strictObject(bytes(path));corrupt["unknown"]=true;writeDocument(path,corrupt);
        const auto original=tree(b.parent);const auto blocked=loc->list();
        CHECK(blocked.size()==(damage=="manifest"?1u:3u));
        for(const auto& m:blocked)CHECK(m.needsReview&&!m.writable);
        CHECK(tree(b.parent)==original);
    }
}
} // namespace recovery_review

void registryRecoveryReview(){
    recovery_review::isolatedLegacy();
    recovery_review::recoveryTarget();
    recovery_review::recoveryConfiguration();
    recovery_review::renamedCandidate();
    recovery_review::transientExhaustion();
    recovery_review::injectedManaged();
    recovery_review::incompleteConfiguration();
    recovery_review::registrationWrites();
    recovery_review::completionRecovery();
    recovery_review::individualApprovals();
    recovery_review::isolatedCompletion();
}
