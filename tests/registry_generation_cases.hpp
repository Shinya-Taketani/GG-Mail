#pragma once
// Format-2 counterparts of the original account_store scenarios.
void deterministicRuntime(){
    CHECK(!mail::runtime::injectedTime());
    {
        auto counter=std::make_shared<std::atomic<qulonglong>>(0);
        auto sources=std::make_shared<mail::runtime::Sources>(mail::runtime::Sources{
            [counter]{return QString("00000000-0000-4000-8000-%1").arg(counter->fetch_add(1)+1,12,16,QChar('0')).toStdString();},
            []{return std::time_t(946684800);}});
        mail::runtime::Scope scope(sources);
        bool duplicateRejected=false;
        try{mail::runtime::Scope duplicate(sources);}
        catch(const std::runtime_error& e){
            duplicateRejected=std::string_view(e.what())=="runtime source already installed";
        }
        CHECK(duplicateRejected);
        const auto worker=std::async(std::launch::async,[]{return gg::uuid();}).get();CHECK(uuid4(worker));
        Box b;auto loc=b.locator();gg::Account legacy(b.root/"Local",loc);
        mail::Message m;m.subject="Synthetic";m.body="Clock and ID sources";
        const auto first=legacy.createDraft(m),second=legacy.createDraft(m);
        CHECK(first!=second&&bytes(first).contains("Date: Sat, 01 Jan 2000 00:00:00 +0000\r\n"));
        const auto draftId=first.stem().native().substr(6);
        CHECK(draftId.size()==32&&draftId.find_first_not_of("0123456789ABCDEF")==std::string::npos);
        auto book=legacy.book();legacy.save(book);CHECK(legacy.book()["time"]=="2000-01-01T00:00:00.000Z");
        const auto saved=loc->registerMailbox(local(*loc).token,1);CHECK(uuid4(saved.accountId));
        const auto managed=loc->registerMailbox(loc->newMailbox().token,2);
        const auto draft=gg::Account(managed.account,loc).createDraft(m);
        CHECK(bytes(draft).contains("Date: Sat, 01 Jan 2000 00:00:00 +0000\r\n"));
        CHECK(mail::readDraft(draft).body==m.body);
    }
    CHECK(!mail::runtime::injectedId()&&!mail::runtime::injectedTime());
}

void observationAndCancel(){
    Box b;auto loc=b.locator();CHECK(loc->view().revision==1&&!loc->view().needsReview);
    const auto data=generation_fixture::tree(b.root),device=generation_fixture::tree(b.config);
    const auto before=gen::inspect(b.stream("catalog"));const auto first=local(*loc);CHECK(!first.registered&&uuid4(first.token));
    CHECK(local(*loc).token==first.token&&mail::folders(b.root).size()==5);
    {auto staged=loc->newMailbox();CHECK(uuid4(staged.token));}
    gg::Account a(first.account,loc);CHECK(a.folders().size()==5&&a.book()["rules"].toArray().isEmpty());
    gg::Job job;CHECK(a.trial({"受信"},a.book(),job).items.isEmpty());
    CHECK(gen::inspect(b.stream("catalog")).refs==before.refs&&gen::inspect(b.stream("binding")).commits.size()==1);
    const auto raw=b.parent/"unmarked";fs::create_directories(raw/"Old/受信");StorageLocator ro(raw,b.config);
    const auto observed=ro.list();CHECK(observed.size()==1&&!observed.front().writable);
    CHECK(rejects([&]{ro.registerMailbox(observed.front().token,1);})==Code::Permission);
    CHECK(!fs::exists(raw/".ggmail")&&gen::inspect(b.stream("catalog")).refs==before.refs);
    CHECK(generation_fixture::tree(b.root)==data&&generation_fixture::tree(b.config)==device);
}
void registrationAndManaged(){
    Box b;auto loc=b.locator();const auto old=local(*loc);
    const auto registered=loc->registerMailbox(old.token,1);
    CHECK(registered.registered&&registered.writable&&uuid4(registered.accountId)&&uuid4(registered.profileId));
    CHECK(registered.base==b.d()/"accounts"/gg::hash(QByteArray("Local")).toStdString());
    CHECK(loc->list().size()==1&&loc->view().revision==2);
    auto restart=b.locator();auto again=restart->registerMailbox(registered.accountId,2);
    CHECK(again.accountId==registered.accountId&&again.profileId==registered.profileId);
    const auto candidate=restart->newMailbox();CHECK(!fs::exists(b.root/candidate.token.toStdString()));
    const auto fresh=restart->registerMailbox(candidate.token,2);
    CHECK(fresh.managed()&&fresh.owner==fresh.accountId&&fresh.writable&&fresh.accountId!=registered.accountId);
    CHECK(!fs::exists(fresh.account)&&fs::is_directory(fresh.drafts));
    gg::Account a(fresh.account,restart);CHECK(a.folders().size()==5);
    mail::Message m;m.subject="Synthetic draft";m.body="test";
    const auto file=a.createDraft(m);CHECK(file.parent_path()==fresh.drafts);
    int errors=0;CHECK(a.rows({"草稿"},errors).size()==1&&errors==0);
    auto empty=a.book();a.save(empty);CHECK(a.book()["owner"]==fresh.accountId);
    a.createFolder("受信/Example");CHECK(a.folders().contains("受信/Example"));
    CHECK(local(*restart).accountId==registered.accountId&&restart->list().size()==2);
    const auto y=b.config/"profiles"/fresh.profileId.toStdString();
    const auto accounts=strictObject(bytes(y/"accounts.json"));CHECK(accounts["revision"]==0&&accounts["accounts"].toArray().isEmpty());
    struct stat s{};for(const auto& p:{b.d(),b.config,y,fresh.drafts}){CHECK(!::stat(p.c_str(),&s)&&(s.st_mode&0777)==0700);}
    for(const auto& p:{b.manifestPath(),b.config/"installation.json",b.bodyPath("binding","binding"),y/"accounts.json",b.bodyPath("managed/"+fresh.accountId,"proof")})CHECK(!::stat(p.c_str(),&s)&&(s.st_mode&0777)==0600);
    CHECK(rejects([&]{restart->registerMailbox(fresh.accountId,0);})==Code::Conflict);
    fs::create_directories(fresh.account/"受信");
    int collisions=0;
    for(const auto& box:restart->list())if(box.account==fresh.account){++collisions;CHECK(box.needsReview&&!box.writable);}
    CHECK(collisions==2);
    CHECK(rejects([&]{restart->resolve(fresh.account);})==Code::Reconfirm);
}
void legacyHistoryAndUndo(){
    Box b;auto loc=b.locator();gg::Account a(b.root/"Local",loc);
    const auto file=a.account/"受信/synthetic.txt";
    put(file,"\f! r:1\r\nFrom: billing@example.invalid\r\nSubject: Bill\r\n\r\nSynthetic\r\n");
    const auto original=bytes(file);a.createFolder("受信/Billing");
    auto parsed=gg::parse("Bill\n\t\"From:\" が \"billing@example.invalid\" を含む\n\t→ \"Billing\"に移動する\n",a.folders().keys());
    CHECK(parsed.error.isEmpty()&&parsed.rules.size()==1);auto rules=a.book();rules["rules"]=parsed.rules;a.save(rules);
    gg::Job job;const auto plan=a.trial({"受信"},a.book(),job);CHECK(plan.changed==1);CHECK(a.apply(plan,job).committed==1);
    const auto series="box/"+catalog::key("Local");
    const auto state=bytes(b.bodyPath(series,"state")),folderData=bytes(b.bodyPath(series,"folders"));const auto history=a.history();const auto base=a.base;
    int errors=0;const auto rows=a.rows({"受信/Billing"},errors);CHECK(rows.size()==1&&!errors);const auto mailId=rows[0].id;
    const auto selected=loc->registerMailbox(local(*loc).token,1);auto restart=b.locator();gg::Account reopened(selected.account,restart);
    CHECK(!a.writable()); // An editor opened before registration must refresh its identity.
    CHECK(reopened.base==base&&reopened.history()==history&&reopened.book()["owner"]=="Local");
    CHECK(bytes(b.bodyPath(series,"state"))==state&&bytes(b.bodyPath(series,"folders"))==folderData&&bytes(file)==original);
    const auto billed=reopened.rows({"受信/Billing"},errors);
    CHECK(!errors&&billed.size()==1&&billed.front().id==mailId);
    CHECK(reopened.undo(reopened.confirmUndo())==1&&reopened.rows({"受信"},errors).size()==1&&!errors&&bytes(file)==original);
}
void interruptionRecovery(){
    for(bool managed:{false,true})for(const auto stop:{"after-manifest","after-accounts","before-binding","after-binding"}){
        Box b;const auto pid=::fork();CHECK(pid>=0);
        if(!pid){try{auto loc=b.locator([&](const char* stage){if(std::string(stage)==stop)::_exit(77);});
            auto target=managed?loc->newMailbox():local(*loc);loc->registerMailbox(target.token,1);::_exit(2);}catch(...){::_exit(3);}}
        CHECK(exited(pid,77));
        const auto doc=manifest(b);CHECK(doc["mailboxes"].toArray().size()==1);
        const auto record=doc["mailboxes"].toArray().first().toObject();
        const auto a=record["accountId"].toString(),p=doc["profileId"].toString();auto restart=b.locator();
        if(managed||std::string(stop)!="after-binding"){CHECK(restart->view().needsReview);CHECK(rejects([&]{restart->registerMailbox(a,2);})==Code::Reconfirm);}
        auto repaired=restart->registerMailbox(restart->confirmMailbox(a,2));CHECK(repaired.accountId==a&&repaired.profileId==p&&repaired.writable);
        CHECK(manifest(b)["mailboxes"].toArray().size()==1&&restart->view().revision==2);
        auto twice=restart->registerMailbox(a,2,true);CHECK(twice.accountId==a&&twice.profileId==p);
    }
}
void interruptedManagedAppend(){
    for(const auto stop:{"after-manifest","after-accounts","before-binding","after-binding"}){
        Box b;auto loc=b.locator();loc->registerMailbox(local(*loc).token,1);
        const auto pid=::fork();CHECK(pid>=0);
        if(!pid){try{auto child=b.locator([&](const char* stage){if(std::string(stage)==stop)::_exit(77);});
            auto target=child->newMailbox();child->registerMailbox(target.token,2);::_exit(2);}catch(...){::_exit(3);}}
        CHECK(exited(pid,77));
        auto restart=b.locator();CHECK(restart->view().needsReview);
        const auto entries=manifest(b)["mailboxes"].toArray();CHECK(entries.size()==2);
        const auto a=entries.last().toObject()["accountId"].toString();CHECK(uuid4(a));
        const auto stable=bytes(b.manifestPath());auto extra=restart->newMailbox();
        CHECK(rejects([&]{restart->registerMailbox(extra.token,3,true);})==Code::Reconfirm);
        CHECK(rejects([&]{restart->registerMailbox(local(*restart).accountId,3,true);})==Code::Reconfirm);
        CHECK(bytes(b.manifestPath())==stable);
        CHECK(rejects([&]{restart->registerMailbox(a,3);})==Code::Reconfirm);
        auto recovered=restart->registerMailbox(restart->confirmMailbox(a,3));CHECK(recovered.writable&&recovered.accountId==a&&restart->view().revision==3);
        CHECK(manifest(b)["mailboxes"].toArray().size()==2);
    }
}
void changedEntities(){
    Box b;auto loc=b.locator();const auto saved=loc->registerMailbox(local(*loc).token,1);
    const auto binding=bytes(b.bodyPath("binding","binding"));
    const auto clone=b.parent/"clone";fs::copy(b.root,clone,fs::copy_options::recursive);
    StorageLocator copied(clone,b.config);const auto cloned=copied.list();
    CHECK(copied.view().needsReview&&cloned.size()==1&&!cloned.front().writable);
    CHECK(rejects([&]{copied.registerMailbox(saved.accountId,2,true);})==Code::Permission);
    CHECK(bytes(b.bodyPath("binding","binding"))==binding);
    fs::rename(b.root/"Local",b.root/"Local-old");fs::create_directories(b.root/"Local/受信");
    CHECK(loc->view().needsReview&&rejects([&]{loc->registerMailbox(saved.accountId,2,true);})==Code::Reconfirm);
    CHECK(bytes(b.bodyPath("binding","binding"))==binding);
    fs::rename(b.root,b.parent/"original");mail::initialize(b.root);
    CHECK(loc->view().needsReview&&rejects([&]{loc->registerMailbox(saved.accountId,2,true);})==Code::Reconfirm);
}
void invalidCandidates(){
    Box b;auto loc=b.locator();fs::create_directories(b.root/"Office/受信");fs::create_directories(b.root/"office/受信");
    const auto catalogBefore=generation_fixture::tree(b.d()),deviceBefore=generation_fixture::tree(b.config);
    fs::create_directories(b.root/"CON/受信");fs::create_directories(b.root/".GGMAIL/受信");
    fs::create_directories(b.root/fs::path(std::string("bad\xff",4)));
    fs::create_directory_symlink(b.root/"Local",b.root/"linked");
    const auto list=loc->list();CHECK(list.size()==3);
    int blocked=0;
    for(auto m:list)if(m.legacyName!=std::optional<std::string>("Local")){
        CHECK(m.needsReview&&!m.writable&&(m.account==b.root/"Office"||m.account==b.root/"office"));
        CHECK(rejects([&]{loc->registerMailbox(m.token,1);})==Code::Reconfirm);++blocked;
    }
    CHECK(blocked==2&&local(*loc).writable);
    CHECK(manifest(b)["mailboxes"].toArray().isEmpty()&&gen::inspect(b.stream("binding")).commits.size()==1);
    fs::remove_all(b.root/"Office");fs::remove_all(b.root/"office");
    fs::create_directories(b.root/fs::path("Caf\xc3\xa9")/"受信");fs::create_directories(b.root/fs::path("Cafe\xcc\x81")/"受信");
    const auto normalized=loc->list();CHECK(normalized.size()==3);
    blocked=0;
    for(const auto& m:normalized)if(m.legacyName!=std::optional<std::string>("Local")){CHECK(m.needsReview&&!m.writable);++blocked;}
    CHECK(blocked==2&&generation_fixture::tree(b.d())==catalogBefore&&generation_fixture::tree(b.config)==deviceBefore);
    fs::remove(b.root/fs::path(std::string("bad\xff",4)));
    CHECK(rejects([&]{StorageLocator bad(b.parent/"linked-root",b.config);})==Code::Permission);
    fs::create_directory_symlink(b.root,b.parent/"root-link");
    CHECK(rejects([&]{StorageLocator bad(b.parent/"root-link",b.config);})==Code::Permission);
}
void strictJsonAndCorruption(){
    for(const QByteArray bad:{QByteArray("{\"a\":1,\"a\":2}"),QByteArray("{\"a\":1,\"\\u0061\":2}"),
        QByteArray("{\"o\":[{\"x\":1,\"\\u0078\":2}]}"),QByteArray("{\"x\":\"\\ud800\"}"),QByteArray("{\"x\":\"\xc0\xaf\"}"),
        QByteArray("{\"x\":01}"),QByteArray("{\"x\":true,}"),QByteArray(4*1024*1024+1,' '),QByteArray("[]")})
        CHECK(rejects([&]{strictObject(bad);})==Code::Invalid);
    CHECK(strictObject("{\"text\":\"\\ud83d\\ude03\",\"a\":[null,true,1.2]}").size()==2);
    Box b;auto loc=b.locator();auto saved=loc->registerMailbox(local(*loc).token,1);
    const auto path=b.manifestPath();const auto original=bytes(path);auto bad=strictObject(original);bad["unknown"]=1;put(path,QJsonDocument(bad).toJson());
    const auto damaged=bytes(path);CHECK(damaged!=original);
    CHECK(loc->view().needsReview&&rejects([&]{loc->registerMailbox(saved.accountId,2,true);})==Code::Conflict);
    CHECK(bytes(path)==damaged);
    put(path,original);
    CHECK(fs::remove(b.config/"installation.json")&&loc->view().needsReview);
    CHECK(rejects([&]{loc->registerMailbox(saved.accountId,2,true);})==Code::Reconfirm);
    CHECK(!fs::exists(b.config/"installation.json"));
    Box unbound;
    fs::remove(unbound.config/"installation.json");auto retry=unbound.locator();
    CHECK(rejects([&]{retry->registerMailbox(local(*retry).token,1);})==Code::Reconfirm);
    CHECK(!fs::exists(unbound.config/"installation.json")&&manifest(unbound)["mailboxes"].toArray().isEmpty());
}
void schemaFailureMatrix(){
    const std::vector<std::function<void(QJsonObject&)>> corrupt={
        [](auto& o){o["format"]=2;},[](auto& o){o["revision"]=0;},
        [](auto& o){o["format"]=true;},[](auto& o){o["revision"]="1";},[](auto& o){o.remove("profileId");},
        [](auto& o){o["revision"]=2147483648.0;},[](auto& o){o["profileId"]="AAAAAAAA-AAAA-4AAA-8AAA-AAAAAAAAAAAA";},
        [](auto& o){auto a=o["mailboxes"].toArray();a.append(a.first());o["mailboxes"]=a;},
        [](auto& o){QJsonArray a;auto value=o["mailboxes"].toArray().first();for(int i=0;i<1025;++i)a.append(value);o["mailboxes"]=a;},
        [](auto& o){auto a=o["mailboxes"].toArray();auto m=a[0].toObject();m["legacyName"]="../Local";a[0]=m;o["mailboxes"]=a;},
        [](auto& o){auto a=o["mailboxes"].toArray();auto m=a[0].toObject();m["extra"]=true;a[0]=m;o["mailboxes"]=a;},
        [](auto& o){auto a=o["mailboxes"].toArray();auto m=a[0].toObject();m["kind"]="managed";a[0]=m;o["mailboxes"]=a;},
    };
    for(const auto& change:corrupt){
        Box b;auto loc=b.locator();auto saved=loc->registerMailbox(local(*loc).token,1);
        auto o=manifest(b);CHECK(o["mailboxes"].toArray().size()==1);
        change(o);CHECK(rejects([&]{catalog::decode(b.root,o);})==Code::Invalid);
        auto path=b.manifestPath();put(path,QJsonDocument(o).toJson());const auto bad=bytes(path);
        CHECK(loc->view().needsReview&&rejects([&]{loc->registerMailbox(saved.accountId,2,true);})==Code::Conflict);
        CHECK(bytes(path)==bad);
    }
    for(const auto kind:{"binding-root","binding-legacy","binding-profile","accounts-revision","accounts-unknown","installation-format"}){
        Box b;auto loc=b.locator();auto saved=loc->registerMailbox(local(*loc).token,1);const auto good=bytes(b.manifestPath());
        const auto y=b.config/"profiles"/saved.profileId.toStdString();fs::path file;
        const std::string which=kind;
        if(which.starts_with("binding"))file=b.bodyPath("binding","binding");
        else if(which.starts_with("accounts"))file=y/"accounts.json";
        else file=b.config/"installation.json";
        auto o=strictObject(bytes(file));
        if(which=="binding-root"){auto r=o["root"].toObject();r["inode"]="0";o["root"]=r;}
        if(which=="binding-legacy"){auto a=o["legacy"].toArray();CHECK(a.size()==1);auto l=a[0].toObject();l["inode"]="0";a[0]=l;o["legacy"]=a;}
        if(which=="binding-profile")o["profileId"]=newId();
        if(which=="accounts-revision")o["revision"]=1;
        if(which=="accounts-unknown")o["unknown"]=true;
        if(which=="installation-format")o["format"]=2;
        put(file,QJsonDocument(o).toJson());const auto bad=bytes(file);
        const auto expected=which.starts_with("binding")?Code::Conflict:which.starts_with("accounts")?Code::Reconfirm:Code::Invalid;
        CHECK(loc->view().needsReview&&rejects([&]{loc->registerMailbox(saved.accountId,2,true);})==expected);
        CHECK(bytes(file)==bad&&bytes(b.manifestPath())==good);
    }
    Box b;int count=0;StorageLocator deterministic(b.root,b.config,[&]{++count;return QString("00000000-0000-4000-8000-%1").arg(count,12,10,QChar('0'));});
    auto selected=deterministic.registerMailbox(local(deterministic).token,1);CHECK(uuid4(selected.profileId)&&uuid4(selected.accountId));
    const auto last=selected.accountId;
    StorageLocator repeated(b.root,b.config,[=]{return last;});
    CHECK(rejects([&]{repeated.newMailbox();repeated.newMailbox();})==Code::Invalid);
}
// Separate channels make EOF observable if one child fails before its hook.
// Closing the gate on an early return also releases any waiting sibling.
struct RegistrationChild {
    int fd=-1;
    pid_t pid=-1;
    static bool sendByte(int s,char byte){
        ssize_t n;
        do{n=::send(s,&byte,1,MSG_NOSIGNAL);}while(n<0&&errno==EINTR);
        return n==1;
    }
    static bool receive(int s,char expected){
        char byte=0;ssize_t n;
        do{n=::recv(s,&byte,1,0);}while(n<0&&errno==EINTR);
        return n==1&&byte==expected;
    }
    bool finish(int expected){
        if(!sendByte(fd,'g'))return false;
        const auto child=pid;pid=-1;
        return exited(child,expected);
    }
    ~RegistrationChild(){
        if(fd>=0)::close(fd);
        if(pid>0)(void)exited(pid,0);
    }
};
void concurrentRegistration(){
    for(bool managed:{false,true}){
        Box b;RegistrationChild children[2];
        for(int i=0;i<2;++i){
            int pair[2];CHECK(!::socketpair(AF_UNIX,SOCK_STREAM|SOCK_CLOEXEC,0,pair));
            children[i].fd=pair[0];children[i].pid=::fork();
            if(!children[i].pid){try{
                for(int j=0;j<=i;++j)::close(children[j].fd);
                auto loc=b.locator([&](const char* stage){if(std::string(stage)=="before-lock"){
                    if(!RegistrationChild::sendByte(pair[1],'r')||!RegistrationChild::receive(pair[1],'g'))::_exit(3);}});
                auto target=managed?loc->newMailbox():local(*loc);loc->registerMailbox(target.token,1);::_exit(0);
            }catch(const Error& e){::_exit(e.code==Code::Conflict?12:4);}catch(...){::_exit(5);}}
            ::close(pair[1]);CHECK(children[i].pid>0);
        }
        for(const auto& child:children)CHECK(RegistrationChild::receive(child.fd,'r'));
        CHECK(children[0].finish(0));
        const auto before=bytes(b.manifestPath());
        CHECK(children[1].finish(12));
        CHECK(bytes(b.manifestPath())==before&&manifest(b)["mailboxes"].toArray().size()==1);
    }
}
void changedDuringCommit(){
    for(const auto boundary:{"before-commit-link","after-manifest","before-binding"}){
        Box b;auto first=b.locator();auto saved=first->registerMailbox(local(*first).token,1);
        const auto bindingFile=b.bodyPath("binding","binding");
        const auto binding=bytes(bindingFile);const auto approved=gen::inspect(b.stream("binding"));bool swapped=false;
        auto loc=b.locator([&](const char* stage){if(!swapped&&std::string(stage)==boundary){
            fs::rename(b.root/"Local",b.root/"held");fs::create_directories(b.root/"Local/受信");swapped=true;}});
        auto target=loc->newMailbox();CHECK(rejects([&]{loc->registerMailbox(target.token,2);})==Code::Reconfirm);
        CHECK(swapped&&bytes(bindingFile)==binding&&loc->view().needsReview);
        CHECK(gen::inspect(b.stream("binding")).refs==approved.refs&&!local(*loc).writable);
    }
}
void permissionsLocksAndAtomicity(){
    Box b;io::Directory dir(b.d(),true,true);const auto path=b.d()/"sample.json";
    const auto before=gen::inspect(b.stream("catalog"));
    dir.write("sample.json",{{"format",1}},{});const auto old=bytes(path);
    for(const auto stage:{"before-object-link","after-object-link","after-object-sync"}){
        auto file=b.d()/stage;
        int hits=0;
        const auto code=rejects([&]{dir.write(stage,{{"format",2}},{},[&](const char* p){if(std::string(p)==stage){++hits;throw Error(Code::Interrupted);}});});
        const bool after=std::string(stage)!="before-object-link";
        CHECK(hits==1&&code==(after?Code::Uncertain:Code::Interrupted));CHECK(fs::exists(file)==after&&bytes(path)==old);
        if(after)CHECK(strictObject(bytes(file))["format"]==2);
    }
    CHECK(rejects([&]{dir.write("sample.json",{{"format",2}},old);})==Code::Conflict&&bytes(path)==old);
    fs::create_hard_link(path,b.d()/"hard.json");CHECK(rejects([&]{dir.read("sample.json");})==Code::Permission);fs::remove(b.d()/"hard.json");
    ::chmod(path.c_str(),0644);CHECK(rejects([&]{dir.read("sample.json");})==Code::Permission);::chmod(path.c_str(),0600);
    fs::create_symlink(path,b.d()/"link.json");CHECK(rejects([&]{dir.read("link.json");})==Code::Permission);
    CHECK(!::mkfifo((b.d()/"pipe.json").c_str(),0600));CHECK(rejects([&]{dir.read("pipe.json");})==Code::Permission);
    {io::WriteLock held(dir);auto loc=b.locator();CHECK(rejects([&]{loc->registerMailbox(local(*loc).token,1);})==Code::Busy);}
    CHECK(!fs::exists(b.d()/"manifest.json")&&gen::inspect(b.stream("catalog")).refs==before.refs);
    const auto badParent=b.parent/"writable";fs::create_directory(badParent);::chmod(badParent.c_str(),0777);
    CHECK(rejects([&]{io::Directory bad(badParent/"child",true,true);})==Code::Permission);CHECK(!fs::exists(badParent/"child"));
    put(path,old);const auto pid=::fork();CHECK(pid>=0);
    if(!pid){if(::signal(SIGXFSZ,SIG_IGN)==SIG_ERR)::_exit(6);struct rlimit limit{1,1};if(::setrlimit(RLIMIT_FSIZE,&limit))::_exit(2);
        try{dir.write("short.json",{{"format",3}},{});::_exit(3);}catch(const Error& e){::_exit(e.code==Code::Io?0:4);}catch(...){::_exit(5);}}
    CHECK(exited(pid,0)&&bytes(path)==old&&!fs::exists(b.d()/"short.json"));
}

void individualRecovery(){
    for(int count:{1,2,3})for(bool reverse:{false,true}){
        Box b(true);auto creator=b.locator();std::vector<Mailbox> boxes;
        for(int n=0;n<count;++n)boxes.push_back(creator->registerMailbox(creator->newMailbox().token,1+n));
        const auto other=b.parent/"other/gg-mail-v2";prepareDevice(other);CHECK(deviceId(other)!=deviceId(b.config));
        const auto original=gen::inspect(b.stream("catalog"));
        auto reopen=[&]{return std::make_shared<StorageLocator>(b.root,other);};
        const auto revision=count+1;
        const auto pending=reopen()->list();CHECK(pending.size()==size_t(count+1));
        for(const auto& m:pending)CHECK(m.needsReview&&!m.writable);
        CHECK(!fs::exists(other/"profiles"));
        if(reverse)std::reverse(boxes.begin(),boxes.end());
        std::vector<Mailbox> confirmed;
        for(const auto& box:boxes){
            auto locator=reopen();auto selected=locator->confirmMailbox(box.accountId,revision);
            auto m=locator->registerMailbox(selected);CHECK(m.accountId==box.accountId&&m.writable);
            confirmed.push_back(m);
            for(const auto& peer:confirmed)CHECK(reopen()->resolve(peer.account).writable);
            for(const auto& peer:boxes)CHECK(creator->resolve(peer.account).writable);
            CHECK(!local(*locator).writable);
            CHECK(gen::inspect(b.stream("catalog")).refs==original.refs);
        }
        auto locator=reopen();auto legacy=local(*creator);
        auto rebound=locator->registerMailbox(locator->confirmMailbox(legacy.accountId,revision));
        CHECK(rebound.writable&&rebound.base==legacy.base&&!reopen()->view().needsReview);
        CHECK(reopen()->list().size()==size_t(count+1)&&gen::inspect(b.stream("catalog")).refs==original.refs);
        std::cout<<"G1-07 count="<<count<<" reverse="<<reverse<<" new-device=1 duplicate=0"<<std::endl;
    }
    Box b(true);auto loc=b.locator();const auto m=loc->registerMailbox(loc->newMailbox().token,1);
    const auto other=b.parent/"new/gg-mail-v2";prepareDevice(other);StorageLocator device(b.root,other);
    fs::rename(m.base/"meta",b.parent/"held");
    CHECK(rejects([&]{device.registerMailbox(device.confirmMailbox(m.accountId,2));})==Code::Permission);
    CHECK(!fs::exists(m.base/"meta")&&!fs::exists(other/"profiles")&&local(*loc).writable);
    fs::rename(b.parent/"held",m.base/"meta");CHECK(loc->resolve(m.account).writable);
    const auto proof=b.stream("managed/"+m.accountId).path;
    fs::rename(proof,b.parent/"proof");
    CHECK(rejects([&]{loc->registerMailbox(loc->confirmMailbox(m.accountId,2));})==Code::Reconfirm);
    CHECK(!fs::exists(proof)&&local(*loc).writable);
    fs::rename(b.parent/"proof",proof);
    auto old=loc->confirmMailbox(m.accountId,2);fs::rename(m.drafts,b.parent/"drafts");fs::create_directory(m.drafts);
    CHECK(rejects([&]{loc->registerMailbox(old);})==Code::Reconfirm);
    CHECK(!loc->resolve(m.account).writable&&local(*loc).writable);
    std::cout<<"G1-07 absent B, missing U, swapped drafts protected"<<std::endl;
}
void terminalSyncFailure(){
    Box b(true);auto pending=false;
    fault={false,0,b.y()/"binding/commits"};
    auto locator=b.locator([&](const char* stage){
        if(std::string_view(stage)=="writing-binding")pending=true;
        if(pending&&std::string_view(stage)=="after-commit-link")fault.enabled=true;
    });
    CHECK(rejects([&]{locator->registerMailbox(locator->newMailbox().token,1);})==Code::Uncertain);
    CHECK(fault.hits==1);auto reopened=b.locator();
    const auto listed=reopened->list();CHECK(listed.size()==2&&listed.at(1).managed());
    const auto m=listed.at(1);
    auto approval=reopened->confirmMailbox(m.accountId,2);
    CHECK(!m.writable&&!local(*reopened).writable&&!fs::exists(m.base));
    CHECK(rejects([&]{reopened->registerMailbox(approval);})==Code::Io);
    CHECK(fault.hits==2&&!fs::exists(m.base));fault.enabled=false;
    auto result=reopened->registerMailbox(reopened->confirmMailbox(m.accountId,2));
    CHECK(result.writable&&result.accountId==m.accountId&&local(*reopened).writable);
    CHECK(gen::inspect(b.stream("binding")).commits.size()==2);
    std::cout<<"G1-09 T parent EIO first=Uncertain resync=1 sameA=1 duplicate=0"<<std::endl;
}
void invalidatedCandidates(){
    Box b;auto loc=b.locator();const auto candidate=local(*loc);
    auto path=b.root/"Local";fs::rename(path,b.root/"Renamed");
    const auto renamed=loc->list();CHECK(renamed.size()==1);
    auto moved=renamed.front();CHECK(moved.needsReview&&!moved.writable&&moved.token!=candidate.token);
    fs::create_directories(path/"受信");auto replacement=local(*loc);
    CHECK(replacement.needsReview&&!replacement.writable&&replacement.token!=moved.token);
    CHECK(rejects([&]{loc->registerMailbox(candidate.token,1);})==Code::Conflict);
    for(auto token:{moved.token,replacement.token})CHECK(rejects([&]{loc->registerMailbox(token,1);})==Code::Reconfirm);
    CHECK(manifest(b)["mailboxes"].toArray().isEmpty());
    fs::rename(path,b.parent/"other");fs::rename(b.root/"Renamed",path);
    auto active=local(*loc);CHECK(active.token!=candidate.token&&active.writable);
    CHECK(rejects([&]{loc->registerMailbox(candidate.token,1);})==Code::Conflict);
    auto selected=loc->registerMailbox(active.token,1);
    CHECK(selected.writable&&selected.base==candidate.base);
    std::cout<<"G1-07 unregistered replacement=protected stale-token=0 K-preserved=1"<<std::endl;
}

void branchComparison(){
    for(auto type:{"catalog","binding","managed"}){
        const std::string kind=type;Box b(true);auto loc=b.locator();
        auto fresh=loc->registerMailbox(loc->newMailbox().token,1);
        const auto name=kind=="managed"?"managed/"+fresh.accountId:QString::fromStdString(kind);
        auto st=b.stream(name);st.installationId=deviceId(b.config);
        const auto initial=gen::inspect(st);auto key=kind=="catalog"?"manifest":kind=="binding"?"binding":"proof";
        auto stage=[&](const QString& id,bool hold){
            for(auto part:{"intents","commits","outcomes"}){
                const auto file=id.toStdString()+".json";
                auto live=st.path/part/file,away=b.parent/(std::string(part)+file);
                if(hold)fs::rename(live,away);else fs::rename(away,live);
            }
        };
        QStringList ids;
        for(int n=0;n<3;++n){
            auto body=gen::body(st,initial,key);gen::Change op;op.id=newId();
            if(kind=="catalog"){
                body["revision"]=3;auto rows=body["mailboxes"].toArray();
                rows.append(QJsonObject{{"accountId",newId()},{"kind","managed"},{"legacyName",QJsonValue::Null}});
                body["mailboxes"]=rows;
            }
            op.objects={{key,body}};op.dependencies=initial.head()["requires"].toArray();
            gen::commit(st,initial,op);stage(op.id,true);ids.append(op.id);
        }
        stage(ids[0],false);stage(ids[1],false);
        auto compare=[&]{return kind=="catalog"?loc->compareCatalog():loc->compareDevice(name);};
        auto resolve=[&](const QJsonObject& proof){
            if(kind=="catalog")loc->mergeCatalog(proof);else loc->resolveDevice(proof,ids[1]);
        };
        auto two=compare();CHECK(two["parents"].toArray().size()==2);
        stage(ids[2],false);CHECK(rejects([&]{resolve(two);})==Code::Conflict);
        auto all=compare();CHECK(all["parents"].toArray().size()==3);
        resolve(all);auto done=gen::inspect(st);
        CHECK(done.head()["parents"]==all["parents"]&&done.head()["kind"]=="resolve"&&compare().isEmpty());
        if(kind=="catalog"){
            CHECK(done.head()["chosen"].isNull()&&manifest(b)["revision"]==4&&manifest(b)["mailboxes"].toArray().size()==5);
        }else CHECK(done.head()["chosen"]==ids[1]);
        CHECK(b.locator()->resolve(fresh.account).writable&&local(*b.locator()).writable);
        std::cout<<"G1-04 "<<type<<" stale-approval=conflict parents=3 preserved=3"<<std::endl;
    }
}
