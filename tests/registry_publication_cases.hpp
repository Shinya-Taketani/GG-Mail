#pragma once
// M2 publishes installation and its ready reference separately. Only an
// intact pair may be synchronised again and used on another device.
namespace publication {
using generation_fixture::tree;
struct ResetSync {
    ~ResetSync(){syncObserver={};fault={};}
};
void confirmDevice(const Box& b,const fs::path& config,const QString& expected){
    const auto pair=tree(config);
    prepareDevice(config);
    CHECK(deviceId(config)==expected&&tree(config)==pair);
    const auto legacy=local(*b.locator());
    const auto before=gen::inspect(b.stream("catalog"));
    StorageLocator other(b.root,config);
    auto selected=other.registerMailbox(other.confirmMailbox(legacy.accountId,1));
    CHECK(selected.writable&&selected.accountId==legacy.accountId&&selected.profileId==legacy.profileId);
    const auto y=config/"profiles"/selected.profileId.toStdString();
    const gen::Stream binding{y/"binding",y/"checks",selected.profileId,expected,"binding"};
    const auto records=gen::inspect(binding);
    CHECK(records.commits.size()==1&&gen::body(binding,records,"binding")["installationId"]==expected);
    CHECK(strictObject(bytes(y/"accounts.json"))["installationId"]==expected);
    const auto stable=tree(config);
    for(const auto& [path,entry]:pair)CHECK(stable.at(path)==entry);
    StorageLocator restarted(b.root,config);
    CHECK(restarted.registerMailbox(selected.accountId,1).writable);
    CHECK(tree(config)==stable&&gen::inspect(b.stream("catalog")).refs==before.refs);
}

void initialInstallationBoundaries(){
    for(int file:{1,2})for(std::string_view stop:{"writing-installation","before-object-link","after-object-link","after-object-sync","file-sync"}){
        if(file==2&&stop=="writing-installation")continue;
        Box b(true);const auto config=b.parent/"new/gg-mail-v2";
        const auto original=tree(b.root);const auto previous=tree(b.config);
        int links=0,hits=0,files=0;bool writing=false;
        ResetSync reset;
        if(stop=="file-sync")syncObserver=[&](int fd) noexcept {
            struct stat st{};
            if(writing&&!::fstat(fd,&st)&&S_ISREG(st.st_mode)&&!st.st_nlink&&++files==file){
                ++hits;
                // Inject EIO only on this anonymous installation or ready FD.
                fault.descriptor=fd;fault.enabled=true;
            }
        };
        fault={};
        const auto failure=rejects([&]{prepareDevice(config,[&](const char* point){
            const std::string_view here=point;
            if(here=="writing-installation")writing=true;
            if(here=="before-object-link")++links;
            if(here==stop&&(links==file||here=="writing-installation")){++hits;throw Error(Code::Interrupted);}
        });});
        CHECK(fault.hits==int(stop=="file-sync"));
        syncObserver={};fault={};
        const bool linked=stop=="after-object-link"||stop=="after-object-sync";
        CHECK(writing&&hits==1&&failure==(linked?Code::Uncertain:stop=="file-sync"?Code::Io:Code::Interrupted));
        CHECK(fs::exists(config/"installation.json")==bool(file==2||linked));
        CHECK(fs::exists(config/"ready.json")==bool(file==2&&linked));
        CHECK(!fs::exists(config/"profiles")&&tree(b.root)==original&&tree(b.config)==previous);
        if(file==2&&linked)confirmDevice(b,config,deviceId(config));
        else{
            const auto partial=tree(config);
            CHECK(rejects([&]{prepareDevice(config);})==Code::Reconfirm);
            CHECK(tree(config)==partial&&tree(b.root)==original&&tree(b.config)==previous);
        }
    }
}
void installationParentSyncFailure(){
    for(int boundary:{1,2,3,4}){
        Box b(true);const auto config=b.parent/"new/gg-mail-v2";
        const auto original=tree(b.root);
        ResetSync reset;int linked=0;
        const auto result=rejects([&]{prepareDevice(config,[&](const char* point){
            const std::string_view stage=point;
            if(stage=="after-object-link"&&++linked==boundary)fault={true,0,config};
            if(stage=="after-object-sync"&&linked==2&&boundary>2)
                fault={true,0,boundary==3?config:config.parent_path()};
        });});
        const auto hits=fault.hits;fault={};
        CHECK(hits==1&&result==(boundary<=2?Code::Uncertain:Code::Io));
        CHECK(linked==(boundary==1?1:2)&&tree(b.root)==original&&!fs::exists(config/"profiles"));
        const auto id=strictObject(bytes(config/"installation.json"))["installationId"].toString();
        CHECK(uuid4(id)&&id!=deviceId(b.config));
        if(boundary!=1)confirmDevice(b,config,id);
        else{
            const auto partial=tree(config);
            CHECK(rejects([&]{prepareDevice(config);})==Code::Reconfirm&&tree(config)==partial);
        }
    }
}

void installationPublicationIdentity(){
    constexpr std::string_view stages[]={"after-object-link","after-object-sync","before-object-link",
                                          "after-object-link","after-object-sync"};
    for(bool directory:{false,true})for(bool identical:{false,true})for(int stop:{1,2,3,4,5}){
        Box b(true);const auto config=b.parent/"new/gg-mail-v2",held=b.parent/"held";
        const auto original=tree(b.root);
        int step=0,hits=0;QByteArray issued,replacement;
        generation_fixture::Tree preserved,foreign;
        const auto code=rejects([&]{prepareDevice(config,[&](const char* point){
            const std::string_view here=point;
            if(here=="writing-installation"||!fs::exists(config/"installation.json"))return;
            // I linked, I synced, ready about to link, ready linked, ready synced.
            CHECK(step<5&&here==stages[step]);
            if(++step!=stop)return;
            const auto path=config/"installation.json";
            issued=bytes(path);
            if(directory){preserved=tree(config);fs::rename(config,held);fs::create_directory(config);}
            else fs::rename(path,held);
            if(identical)put(path,issued);
            else writeDocument(path,{{"format",1},{"installationId",newId()}});
            replacement=bytes(path);foreign=tree(config);++hits;
        });});
        CHECK(hits==1&&!issued.isEmpty()&&!replacement.isEmpty()&&(issued==replacement)==identical);
        CHECK(code==((stop==3||(!directory&&stop>=4))?Code::Reconfirm:Code::Uncertain));
        CHECK(bytes(config/"installation.json")==replacement&&!fs::exists(config/"profiles"));
        CHECK(tree(b.root)==original&&bytes(directory?held/"installation.json":held)==issued);
        if(directory)CHECK(tree(held)==preserved);
        const auto changed=tree(config);
        for(const auto& [path,entry]:foreign)CHECK(changed.at(path)==entry);
        CHECK(rejects([&]{prepareDevice(config);})==Code::Reconfirm&&tree(config)==changed);
    }
}

void competingInstallationPublication(){
    Box b(true);const auto config=b.parent/"new/gg-mail-v2";const auto competitor=newId();
    const auto original=tree(b.root);generation_fixture::Tree published;int hits=0;
    const auto code=rejects([&]{prepareDevice(config,[&](const char* point){
        if(std::string_view(point)!="before-object-link"||hits)return;
        const auto ref=gen::appendNew(config/"installation.json",{{"format",1},{"installationId",competitor}},competitor);
        gen::appendNew(config/"ready.json",{{"format",2},{"installationId",competitor},{"installation",ref}},competitor);
        published=tree(config);++hits;
    });});
    CHECK(hits==1&&code==Code::Conflict&&tree(config)==published&&tree(b.root)==original);
    CHECK(!fs::exists(config/"profiles")&&competitor!=deviceId(b.config));
    confirmDevice(b,config,competitor);
}

void checkManaged(const Box& b,const QString& id,int revision){
    const auto doc=manifest(b);
    const auto rows=doc["mailboxes"].toArray();
    CHECK(doc["revision"]==revision&&rows.size()==revision-1);
    CHECK(rows.last().toObject()["accountId"]==id&&uuid4(id));
    int areas=0;
    for(const auto& item:fs::directory_iterator(b.d()/"accounts"))
        if(item.is_directory()&&uuid4(QString::fromStdString(item.path().filename().native())))++areas;
    CHECK(areas==revision-1&&b.locator()->view().revision==revision);
    CHECK(b.locator()->resolve(b.root/id.toStdString()).writable);
    CHECK(gen::inspect(b.stream("managed/"+id)).commits.size()==1);
}
void replay(const Box& b,StorageLocator& loc,const QString& token,const QString& id){
    const auto data=tree(b.root),device=tree(b.config);
    const auto again=loc.registerMailbox(token,2);
    CHECK(again.accountId==id&&again.writable&&again.managed());
    CHECK(rejects([&]{loc.registerMailbox(token,1);})==Code::Conflict);
    CHECK(tree(b.root)==data&&tree(b.config)==device);
    checkManaged(b,id,2);
}
void sameNewCandidateIsConsumed(){
    Box b;auto loc=b.locator();const auto token=loc->newMailbox().token;
    const auto first=loc->registerMailbox(token,1);CHECK(first.writable&&first.managed());
    replay(b,*loc,token,first.accountId);
    const auto second=loc->registerMailbox(loc->newMailbox().token,2);
    CHECK(first.accountId!=second.accountId&&second.writable&&second.managed());
    checkManaged(b,second.accountId,3);
}
void candidateInterruption(){
    for(std::string_view boundary:{"writing-manifest","before-object-link","after-manifest"}){
        Box b;int hits=0;std::vector<QString> issued;
        StorageLocator loc(b.root,b.config,[&]{issued.push_back(newId());return issued.back();},[&](const char* point){
            if(!hits&&std::string_view(point)==boundary){
                ++hits;throw Error(Code::Interrupted);
            }
        });
        const auto token=loc.newMailbox().token;
        const auto original=gen::inspect(b.stream("catalog"));
        CHECK(rejects([&]{loc.registerMailbox(token,1);})==Code::Interrupted);
        CHECK(hits==1&&issued.size()>=2);const auto id=issued.back();
        if(boundary=="after-manifest"){
            const auto rows=manifest(b)["mailboxes"].toArray();
            CHECK(rows.size()==1&&rows.first().toObject()["accountId"]==id);
            const auto stable=tree(b.root);
            CHECK(rejects([&]{loc.registerMailbox(token,2);})==Code::Reconfirm);
            CHECK(tree(b.root)==stable&&loc.view().revision==2);
            const auto recovered=loc.registerMailbox(loc.confirmMailbox(id,2));
            CHECK(recovered.accountId==id&&recovered.writable);
        }else{
            CHECK(gen::inspect(b.stream("catalog")).refs==original.refs&&loc.view().revision==1);
            const auto selected=loc.registerMailbox(token,1);
            CHECK(selected.accountId==id&&selected.writable&&selected.managed());
        }
        replay(b,loc,token,id);
    }
}
void sameCandidateConcurrentRegistration(){
    Box b;auto loc=b.locator();const auto token=loc->newMailbox().token;
    std::promise<void> start;const auto gate=start.get_future().share();
    auto attempt=[&]()->QString{
        gate.get();
        try{const auto result=loc->registerMailbox(token,1);CHECK(result.writable&&uuid4(result.accountId));return result.accountId;}
        catch(const Error& e){CHECK(e.code==Code::Conflict);return {};}
    };
    auto first=std::async(std::launch::async,attempt);
    std::future<QString> second;
    try{second=std::async(std::launch::async,attempt);}
    catch(...){start.set_exception(std::current_exception());throw;}
    start.set_value();const auto a=first.get(),c=second.get();
    CHECK(a.isEmpty()!=c.isEmpty());replay(b,*loc,token,a.isEmpty()?c:a);
}
void draftResolution(){
    Box b;auto loc=b.locator();const auto data=tree(b.root),device=tree(b.config);
    const auto legacy=local(*loc),managed=loc->newMailbox();
    CHECK(legacy.accountId.isEmpty()&&legacy.drafts.empty()&&managed.accountId.isEmpty()&&managed.drafts.empty());
    CHECK(tree(b.root)==data&&tree(b.config)==device);
    const auto old=loc->registerMailbox(legacy.token,1),fresh=loc->registerMailbox(managed.token,2);
    const auto areas=b.d()/"accounts";
    CHECK(old.base==areas/gg::hash(QByteArray("Local")).toStdString()&&old.owner=="Local");
    CHECK(old.drafts==areas/old.accountId.toStdString()/"drafts");
    CHECK(fresh.base==areas/fresh.accountId.toStdString()&&fresh.owner==fresh.accountId&&fresh.drafts==fresh.base/"drafts");
    auto restart=b.locator();
    for(const auto& m:{old,fresh}){
        const auto again=restart->resolve(m.account);
        CHECK(again.writable&&again.accountId==m.accountId&&again.base==m.base&&again.owner==m.owner&&again.drafts==m.drafts);
    }
}
}
void registryPublicationCases(){
    publication::initialInstallationBoundaries();publication::installationParentSyncFailure();
    publication::installationPublicationIdentity();publication::competingInstallationPublication();
    publication::sameNewCandidateIsConsumed();publication::candidateInterruption();
    publication::sameCandidateConcurrentRegistration();publication::draftResolution();
}
