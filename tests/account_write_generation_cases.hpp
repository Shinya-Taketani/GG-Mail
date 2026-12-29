#pragma once
// test_accounts_v2.cpp の Box と fsync ラッパーを使い、世代別の保存先だけを検査する。
namespace account_writes {
struct Entry {
    dev_t device;
    ino_t inode;
    mode_t mode;
    nlink_t links;
    QByteArray content;
    bool operator==(const Entry&) const =default;
};
using Tree=std::map<fs::path,Entry>;
Tree tree(const fs::path& root){
    Tree result;
    auto add=[&](const fs::path& path){
        struct stat st{};
        CHECK(!::lstat(path.c_str(),&st)&&(S_ISDIR(st.st_mode)||S_ISREG(st.st_mode)));
        Entry entry{st.st_dev,st.st_ino,st.st_mode,st.st_nlink,S_ISREG(st.st_mode)?bytes(path):QByteArray{}};
        CHECK(result.emplace(path.lexically_relative(root),std::move(entry)).second);
    };
    add(root);
    for(const auto& item:fs::recursive_directory_iterator(root))add(item.path());
    return result;
}
mail::Message message(){
    mail::Message result;
    result.subject="Synthetic target";
    result.body="Keep this input";
    return result;
}
fs::path onlyDraft(const fs::path& path){
    const auto files=mail::children(path,false);
    CHECK(files.size()==1&&files.front().extension()==".eml"&&files.front().filename().native().starts_with("draft-"));
    return files.front();
}
void replaceLocal(const Box& b){
    const auto path=b.root/"Local";
    fs::rename(path,b.parent/"retained");
    mail::makeFolder(path);
    for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(path/name);
}
void staleSelection(){
    Box b;auto loc=b.locator();
    gg::Account selected(b.root/"Local",loc);
    const auto book=selected.book();
    put(selected.account/"受信/keep.txt","Retained synthetic data");
    const auto original=tree(selected.account);
    replaceLocal(b);
    const auto injected=tree(b.parent);
    CHECK(loc->resolve(selected.account).token!=selected.storage.token&&!selected.writable());
    CHECK(rejects([&]{selected.createDraft(message());})==Code::Reconfirm);
    CHECK(rejects([&]{selected.book();})==Code::Reconfirm);
    CHECK(rejects([&]{selected.save(book);})==Code::Reconfirm);
    CHECK(rejects([&]{selected.createFolder("受信/Unexpected");})==Code::Reconfirm);
    CHECK(tree(b.parent/"retained")==original&&tree(b.parent)==injected);
}
// 取り消しには実在の履歴、復元には別の過去版、適用には再検証可能な計画を渡す。
enum class Op { Draft, Rules, Folder, Apply, Undo, Restore };
struct Plan {
    Op op;
    gg::Job job;
    gg::Preview preview;
    gg::UndoConfirmation undo;
    QJsonObject book;
    QString past;
    std::shared_ptr<const gg::Approval> approval;
    Plan(gg::Account& a,Op operation,bool automatic):op(operation){
        put(a.account/"受信/synthetic.txt","\f! r:1\r\nFrom: billing@example.invalid\r\nSubject: Bill\r\n\r\nSynthetic\r\n");
        if(op==Op::Restore){
            a.save(a.book());
            past=a.book()["version"].toString();
            CHECK(uuid4(past));
        }
        if(op==Op::Undo||op==Op::Restore||(op==Op::Apply&&!automatic)){
            a.createFolder("受信/Target");
            auto parsed=gg::parse("Bill\n\t\"From:\" が \"billing@example.invalid\" を含む\n\t→ \"Target\"に移動する\n",a.folders().keys());
            CHECK(parsed.error.isEmpty()&&parsed.rules.size()==1);
            auto rules=a.book();rules["rules"]=parsed.rules;
            a.save(rules);
        }
        book=a.book();
        if(op==Op::Apply||op==Op::Undo){
            preview=a.trial({"受信"},book,job,op==Op::Apply&&automatic);
            CHECK(preview.automatic==(op==Op::Apply&&automatic)&&!preview.cancelled&&preview.items.size()==1&&preview.changed==int(!preview.automatic));
            if(preview.automatic)preview.event="synthetic-event";
            if(op==Op::Undo){
                CHECK(a.apply(preview,job).committed==1);
                undo=a.confirmUndo();
                CHECK(undo.available());
            }
        }
        if(op==Op::Restore){
            CHECK(a.history().size()==2&&book["version"]!=past);
            approval=a.confirmChange();
        }
    }
    void write(gg::Account& a){
        switch(op){
        case Op::Draft: {
            const auto path=a.createDraft(message());
            CHECK(onlyDraft(a.account/"草稿")==path&&mail::readDraft(path).body==message().body);
            break;
        }
        case Op::Rules:
        case Op::Restore:
            a.save(book,past,approval);
            CHECK(uuid4(a.book()["version"].toString())&&a.book()["version"]!=book["version"]);
            if(op==Op::Restore)CHECK(a.book()["previous"]==book["version"]&&a.book()["rules"]==a.book(past)["rules"]);
            break;
        case Op::Folder:
            a.createFolder("受信/Added");
            CHECK(a.folders().contains("受信/Added"));
            break;
        case Op::Apply: {
            const auto result=a.apply(preview,job);
            CHECK(!result.cancelled&&result.committed==preview.changed&&result.operationId==preview.operationId);
            if(preview.automatic)CHECK(a.state()["seen"].toObject()[preview.event]==preview.operationId);
            break;
        }
        case Op::Undo:
            CHECK(a.undo(undo)==1&&!a.state().contains("undo"));
            break;
        }
    }
};
void lockedTargetExchange(){
    for(auto op:{Op::Draft,Op::Rules,Op::Folder,Op::Apply,Op::Undo})for(int stage=0;stage<3;++stage){
        Box b;auto loc=b.locator();gg::Account setup(b.root/"Local",loc);
        Plan plan(setup,op,false);
        const auto stream=b.stream("box/"+catalog::key("Local"));
        const auto before=gen::inspect(stream);
        const auto mail=tree(setup.account),sidecars=tree(setup.base);
        const std::string_view boundary=stage==0?"after-lock":op==Op::Draft?
            (stage==1?"before-write":"before-rename"):(stage==1?"before-object-link":"before-commit-link");
        int hits=0;Tree injected;
        gg::Account selected(setup.reference(),loc,[&](const char* point){
            if(boundary!=point)return;
            ++hits;replaceLocal(b);injected=tree(b.parent);
        });
        CHECK(rejects([&]{plan.write(selected);})==Code::Reconfirm);
        CHECK(hits==1&&!selected.writable()&&tree(b.parent)==injected&&tree(b.parent/"retained")==mail);
        const auto after=gen::inspect(stream);
        CHECK(before.heads==after.heads&&before.refs==after.refs&&after.uncertain.isEmpty());
        // 確定直前なら未完了の本体と準備記録だけが既に追加されている。
        const bool pending=boundary=="before-commit-link";
        const auto current=tree(setup.base);
        CHECK(after.pending.size()==int(pending)&&current.size()==sidecars.size()+(pending?2:0));
        for(const auto& [path,data]:sidecars)CHECK(current.at(path)==data);
    }
}
void sidecarEntityExchange(){
    for(bool managed:{false,true}){
        Box b;auto loc=b.locator();
        auto box=loc->registerMailbox(managed?loc->newMailbox().token:local(*loc).token,1);
        gg::Account selected(box.account,loc);
        const auto saved=selected.createDraft(message());
        CHECK(mail::readDraft(saved).body==message().body);
        const auto old=tree(selected.base);
        fs::rename(selected.base,b.parent/"held-base");
        CHECK(fs::create_directory(selected.base));
        if(managed)CHECK(fs::create_directory(box.drafts));
        const auto injected=tree(b.parent);
        CHECK(!selected.writable()&&rejects([&]{selected.createDraft(message());})==Code::Reconfirm);
        CHECK(tree(b.parent/"held-base")==old&&tree(b.parent)==injected);
    }
}
void draftFolderExchange(){
    Box b;const auto path=b.root/"Local/草稿";
    int hits=0;Tree injected;
    gg::Account selected(b.root/"Local",b.locator(),[&](const char* point){
        if(std::string_view(point)!="before-rename")return;
        ++hits;fs::rename(path,b.parent/"held");mail::makeFolder(path);
        injected=tree(b.parent);
    });
    CHECK(rejects([&]{selected.createDraft(message());})==Code::Reconfirm);
    CHECK(hits==1&&fs::is_empty(path)&&fs::is_empty(b.parent/"held")&&tree(b.parent)==injected);
}
void selectedDraftDirectoryExchange(){
    for(bool managed:{false,true})for(bool afterLock:{false,true}){
        Box b;auto loc=b.locator();
        const auto first=managed?loc->registerMailbox(loc->newMailbox().token,1):local(*loc);
        const auto second=loc->registerMailbox(loc->newMailbox().token,loc->view().revision);
        const auto path=managed?first.drafts:first.account/"草稿";
        const auto original=gg::Account(second.account,loc).createDraft(message());
        int hits=0;Tree injected;
        auto exchange=[&]{
            ++hits;
            fs::rename(path,b.parent/"held");
            fs::rename(second.drafts,path);
            fs::rename(b.parent/"held",second.drafts);
            injected=tree(b.parent);
        };
        gg::Account selected(first.account,loc,[&](const char* stage){
            if(afterLock&&std::string_view(stage)=="after-lock")exchange();
        });
        if(!afterLock)exchange();
        CHECK(rejects([&]{selected.createDraft(message());})==Code::Reconfirm);
        CHECK(hits==1&&!selected.writable()&&tree(b.parent)==injected&&fs::is_empty(second.drafts));
        CHECK(onlyDraft(path)==path/original.filename()&&mail::readDraft(onlyDraft(path)).body==message().body);
    }
}
void missingLegacyDraftDirectory(){
    {
        Box b;CHECK(fs::remove(b.root/"Local/草稿"));
        gg::Account a(b.root/"Local",b.locator());const auto before=a.reference();
        CHECK(!before.draftIdentity&&before.baseIdentity);
        const auto first=a.createDraft(message()),second=a.createDraft(message());
        CHECK(first!=second&&first.parent_path()==b.root/"Local/草稿"&&first.parent_path()==second.parent_path());
        CHECK(mail::children(first.parent_path(),false).size()==2);
        CHECK(mail::readDraft(first).body==message().body&&mail::readDraft(second).body==message().body);
        const auto next=a.ownedReference(before);
        CHECK(next&&next->draftIdentity&&*next==a.reference()&&next->baseIdentity==before.baseIdentity);
    }
    for(std::string_view stage:{"before-call","after-lock","before-draft-publish"}){
        Box b;const auto path=b.root/"Local/草稿";CHECK(fs::remove(path));
        int hits=0;Tree injected;
        auto compete=[&]{
            ++hits;mail::makeFolder(path);
            auto other=message();other.body="Competitor";
            mail::saveDraft(path,other);injected=tree(b.parent);
        };
        gg::Account selected(b.root/"Local",b.locator(),[&](const char* point){if(stage==point)compete();});
        if(stage=="before-call")compete();
        CHECK(rejects([&]{selected.createDraft(message());})==Code::Reconfirm);
        CHECK(hits==1&&tree(b.parent)==injected&&mail::readDraft(onlyDraft(path)).body=="Competitor");
    }
    Box b;auto loc=b.locator();const auto box=loc->registerMailbox(loc->newMailbox().token,1);
    gg::Account managed(box.account,loc);CHECK(fs::remove(box.drafts));
    CHECK(rejects([&]{managed.createDraft(message());})==Code::Reconfirm&&!fs::exists(box.drafts));
}
void lightweightReferences(){
    Box b;auto loc=b.locator();auto listed=local(*loc);
    const auto original=gg::Account(listed.account,loc).reference();
    gg::Account reopened(original,loc);CHECK(reopened.writable()&&reopened.reference()==original);
    const auto drafts=listed.account/"草稿";
    fs::rename(drafts,b.parent/"drafts");mail::makeFolder(drafts);
    auto injected=tree(b.parent);
    CHECK(rejects([&]{gg::Account changed(original,loc);})==Code::Reconfirm);
    CHECK(!reopened.writable()&&tree(b.parent)==injected);
    fs::rename(drafts,b.parent/"foreign-drafts");fs::rename(b.parent/"drafts",drafts);
    CHECK(reopened.reference()==original);
    replaceLocal(b);injected=tree(b.parent);
    CHECK(rejects([&]{gg::Account changed(original,loc);})==Code::Reconfirm);
    auto stale=gg::Account::forListing(listed,loc);
    CHECK(rejects([&]{stale.reference();})==Code::Reconfirm&&!stale.writable());
    CHECK(rejects([&]{stale.createDraft(message());})==Code::Reconfirm&&tree(b.parent)==injected);
    fs::rename(listed.account,b.parent/"foreign");fs::rename(b.parent/"retained",listed.account);
    auto valid=gg::Account::forListing(local(*loc),loc);
    CHECK(valid.writable()&&!valid.folders().isEmpty()&&valid.reference().storage.account==listed.account);
}
void draftResultConfirmation(){
    for(int alteration=0;alteration<5;++alteration){
        Box b;gg::DraftReceipt receipt;
        int opened=0,published=0;
        gg::Account selected(b.root/"Local",b.locator(),[&](const char* point){
            if(std::string_view(point)=="after-temp-open"){
                CHECK(receipt.available()&&!receipt.commitPossible());++opened;
            }
            if(std::string_view(point)=="after-rename"){++published;throw std::bad_alloc();}
        });
        CHECK(rejects([&]{selected.createDraft(message(),&receipt);})==Code::Uncertain);
        CHECK(opened==1&&published==1&&receipt.commitPossible()&&!receipt.preparationPending());
        auto file=onlyDraft(b.root/"Local/草稿");
        const auto contents=bytes(file);
        if(alteration==1)CHECK(fs::remove(file));
        if(alteration==2)put(file,contents+"changed");
        if(alteration==3){
            fs::rename(file,b.parent/"held-file");
            put(file,contents);
        }
        if(alteration==4){
            fs::rename(file.parent_path(),b.parent/"held-drafts");
            mail::makeFolder(file.parent_path());
        }
        const auto injected=tree(b.parent);
        if(!alteration){
            CHECK(selected.confirmDraft(receipt)==file&&mail::readDraft(file).body==message().body);
        }else{
            const auto expected=alteration==4?Code::Reconfirm:Code::Uncertain;
            CHECK(rejects([&]{selected.confirmDraft(receipt);})==expected);
        }
        CHECK(tree(b.parent)==injected);
    }
    Box b;gg::DraftReceipt receipt;int hits=0;
    gg::Account selected(b.root/"Local",b.locator(),[&](const char* point){
        if(std::string_view(point)=="before-rename"){++hits;throw Error(Code::Reconfirm);}
    });
    CHECK(rejects([&]{selected.createDraft(message(),&receipt);})==Code::Reconfirm);
    CHECK(hits==1&&receipt.available()&&!receipt.commitPossible()&&!selected.confirmDraft(receipt));
    CHECK(fs::is_empty(b.root/"Local/草稿"));
}
void rulesGenerationCollision(){
    Box b;auto loc=b.locator();
    gg::Account setup(b.root/"Local",loc);
    setup.save(setup.book());
    const auto book=setup.book();
    const auto version=book["version"].toString();
    CHECK(uuid4(version)&&setup.history()==QStringList{version});
    const auto stream=b.stream("box/"+catalog::key("Local"));
    const auto before=gen::inspect(stream);
    CHECK(before.values()["rules"].toObject()["id"]==version);
    int attempts=0;
    gg::Account selected(setup.reference(),loc,[&](const char* point){
        if(std::string_view(point)=="before-object-link")++attempts;
    });
    const auto original=tree(b.parent);
    {
        // 同じ版 ID を返すのはルール本体だけ。操作 ID とグループ ID の衝突ではない。
        const auto operation=newId(),group=newId();
        CHECK(operation!=group&&operation!=version&&group!=version&&!before.commits.contains(operation));
        std::atomic_int issued{0};
        auto sources=std::make_shared<mail::runtime::Sources>(mail::runtime::Sources{
            [&]{
                const auto n=issued.fetch_add(1);
                return (n==0?version:n==1?operation:group).toStdString();
            },[]{return std::time_t(946684800);}});
        mail::runtime::Scope scope(sources);
        CHECK(rejects([&]{selected.save(book);})==Code::Conflict);
        CHECK(issued.load()==3&&attempts==1);
    }
    CHECK(tree(b.parent)==original&&gen::inspect(stream).refs==before.refs);
    CHECK(selected.book()==book&&selected.history()==QStringList{version});
}
void draftValidationBeforePreparation(){
    Box b;auto loc=b.locator();gg::DraftReceipt receipt;
    int locks=0;
    gg::Account a(b.root/"Local",loc,[&](const char* point){
        if(std::string_view(point)=="after-lock"){++locks;throw Error(Code::Io);}
    });
    const auto original=a.reference();CHECK(original.baseIdentity);
    auto invalid=message();invalid.to="badaddress";
    const auto initial=tree(b.parent);
    bool invalidInput=false;
    try{a.createDraft(invalid,&receipt);}
    catch(const std::runtime_error& e){invalidInput=std::string_view(e.what())=="draft operation failed";}
    CHECK(invalidInput&&!locks&&!receipt.available()&&tree(b.parent)==initial&&a.writable());
    CHECK(rejects([&]{a.createDraft(message(),&receipt);})==Code::Io);
    CHECK(locks==1&&receipt.preparationPending()&&!receipt.commitPossible()&&tree(b.parent)==initial);
    const auto target=a.draftReference(receipt);
    CHECK(target&&*target==original&&gg::Account(*target,loc).writable());
    // 形式2では選択時に既に基盤が存在する。別実体を今回作成したものとみなさない。
    fs::rename(a.base,b.parent/"held-base");CHECK(fs::create_directory(a.base));
    const auto injected=tree(b.parent);
    CHECK(!a.draftReference(receipt)&&!a.ownedReference(original)&&!a.writable());
    gg::DraftReceipt foreign;
    CHECK(rejects([&]{a.createDraft(message(),&foreign);})==Code::Reconfirm);
    CHECK(locks==1&&!foreign.commitPossible()&&!a.draftReference(foreign)&&tree(b.parent)==injected);
}
void draftPreparationRecovery(){
    for(bool missing:{false,true})for(int action=0;action<4;++action){
        Box b;const auto path=b.root/"Local/草稿";
        if(missing)CHECK(fs::remove(path));
        const std::string_view boundary=missing?"before-draft-directory-sync":"before-preparation-sync";
        int failures=0,retries=0;
        gg::DraftReceipt receipt;
        gg::Account a(b.root/"Local",b.locator(),[&](const char* point){
            if(!failures&&boundary==point){++failures;throw Error(Code::Io);}
            if(std::string_view(point)=="before-preparation-resync"){
                ++retries;if(action==2)throw Error(Code::Io);
            }
        });
        const auto error=rejects([&]{a.createDraft(message(),&receipt);});
        CHECK(failures==1&&error==(missing?Code::Uncertain:Code::Io));
        CHECK(receipt.preparationPending()&&!receipt.commitPossible()&&fs::is_empty(path));
        const auto expected=a.draftReference(receipt);CHECK(expected);
        if(action==0){
            a.recoverDraftPreparation(receipt);
            CHECK(retries>0&&!receipt.preparationPending()&&!receipt.commitPossible()&&fs::is_empty(path));
            const auto file=a.createDraft(message(),&receipt);
            CHECK(receipt.commitPossible()&&onlyDraft(path)==file&&mail::readDraft(file).body==message().body);
        }else if(action==1){
            receipt={};
            CHECK(!retries&&fs::is_empty(path)&&gg::Account(*expected,a.locator).writable());
        }else if(action==2){
            CHECK(rejects([&]{a.recoverDraftPreparation(receipt);})==Code::Io);
            CHECK(retries==1&&receipt.preparationPending()&&!receipt.commitPossible()&&fs::is_empty(path));
        }else{
            const auto target=missing?path:a.base;
            fs::rename(target,b.parent/"held");CHECK(fs::create_directory(target));
            const auto injected=tree(b.parent);
            CHECK(rejects([&]{a.recoverDraftPreparation(receipt);})==Code::Reconfirm);
            CHECK(!retries&&!a.draftReference(receipt)&&tree(b.parent)==injected);
        }
    }
    Box b;gg::DraftReceipt receipt;int hits=0;
    gg::Account a(b.root/"Local",b.locator(),[&](const char* point){
        if(std::string_view(point)=="after-dir-sync"){++hits;throw Error(Code::Io);}
    });
    CHECK(rejects([&]{a.createDraft(message(),&receipt);})==Code::Uncertain);
    CHECK(hits==1&&!receipt.preparationPending()&&receipt.commitPossible());
    CHECK(rejects([&]{a.recoverDraftPreparation(receipt);})==Code::Reconfirm);
    CHECK(a.confirmDraft(receipt)==onlyDraft(a.account/"草稿"));
}
struct SyncScope {
    SyncScope(){CHECK(!syncObserver&&!fault.enabled);}
    ~SyncScope(){syncObserver=nullptr;fault={};}
    SyncScope(const SyncScope&)=delete;
    SyncScope& operator=(const SyncScope&)=delete;
};
void draftConfirmationSyncMutation(){
    enum class Mutation { None, File, Parent, Append };
    for(auto phase:{Mutation::None,Mutation::File,Mutation::Parent,Mutation::Append}){
        Box b;gg::DraftReceipt receipt;int published=0;
        gg::Account a(b.root/"Local",b.locator(),[&](const char* point){
            if(std::string_view(point)=="after-rename"){++published;throw Error(Code::Io);}
        });
        CHECK(rejects([&]{a.createDraft(message(),&receipt);})==Code::Uncertain);
        CHECK(published==1&&receipt.commitPossible());
        const auto path=onlyDraft(a.account/"草稿");
        const auto content=bytes(path);CHECK(!content.isEmpty());
        if(phase!=Mutation::None){
            const timespec times[2]{{0,UTIME_OMIT},{1,0}};
            CHECK(!::utimensat(AT_FDCWD,path.c_str(),times,AT_SYMLINK_NOFOLLOW));
        }
        struct stat file{},parent{};
        CHECK(!::lstat(path.c_str(),&file)&&!::lstat(path.parent_path().c_str(),&parent));
        const char replacement=content.at(0)=='X'?'Y':'X';
        int fileSyncs=0,parentSyncs=0;
        bool changed=false,failed=false;
        const auto same=[](const struct stat& x,const struct stat& y) noexcept {
            return x.st_dev==y.st_dev&&x.st_ino==y.st_ino;
        };
        {
            SyncScope scoped;
            // C のラッパーから例外を出さない。同期対象の FD を照合し、結果は外で判定する。
            syncObserver=[&](int fd) noexcept {
                struct stat actual{};
                if(::fstat(fd,&actual)){failed=true;return;}
                const bool isFile=same(file,actual),isParent=same(parent,actual);
                if(isFile)++fileSyncs;
                if(isParent)++parentSyncs;
                if(phase==Mutation::None||changed||failed||!(phase==Mutation::Parent?isParent:isFile))return;
                const int writer=::open(path.c_str(),O_WRONLY|O_NOFOLLOW|O_CLOEXEC);
                if(writer<0){failed=true;return;}
                struct stat target{};
                const auto offset=phase==Mutation::Append?file.st_size:off_t(0);
                changed=!::fstat(writer,&target)&&same(target,file)&&::pwrite(writer,&replacement,1,offset)==1;
                if(::close(writer)||!changed)failed=true;
            };
            if(phase==Mutation::None)CHECK(a.confirmDraft(receipt)==path);
            else CHECK(rejects([&]{a.confirmDraft(receipt);})==Code::Uncertain);
        }
        CHECK(!failed&&fileSyncs==1&&parentSyncs==1&&changed==(phase!=Mutation::None));
        struct stat after{};
        CHECK(!::lstat(path.c_str(),&after)&&same(file,after)&&onlyDraft(path.parent_path())==path);
        auto expected=content;
        if(phase==Mutation::Append)expected.append(replacement);
        else if(phase!=Mutation::None)expected[0]=replacement;
        CHECK(bytes(path)==expected);
    }
}
void unconfirmedBaseAllWrites(){
    for(auto op:{Op::Draft,Op::Rules,Op::Folder,Op::Apply,Op::Undo,Op::Restore}){
        Box b;auto loc=b.locator();gg::Account a(b.root/"Local",loc);
        Plan plan(a,op,true);
        const auto original=a.reference();CHECK(original.baseIdentity);
        const auto held=b.parent/"retained-base";
        fs::rename(a.base,held);CHECK(fs::create_directory(a.base));
        put(a.base/"foreign-marker","Synthetic replacement");
        const auto injected=tree(b.parent);
        CHECK(rejects([&]{plan.write(a);})==Code::Reconfirm);
        CHECK(!a.writable()&&!a.ownedReference(original)&&tree(b.parent)==injected);
        // 交換先の明示選択でも元の保存先としては承認しない。元の実体を戻して選択し直す。
        CHECK(rejects([&]{gg::Account foreign(a.account,loc);})==Code::Reconfirm);
        CHECK(tree(b.parent)==injected);
        fs::rename(a.base,b.parent/"foreign-base");fs::rename(held,a.base);
        gg::Account selected(a.account,loc);CHECK(selected.reference()==original&&selected.writable());
        plan.write(selected);
        CHECK(selected.ownedReference(original)==original);
        auto unrelated=original;unrelated.storage.token+="-other";
        CHECK(!selected.ownedReference(unrelated));
        if(op==Op::Rules){
            selected.save(selected.book());
            CHECK(selected.history().size()==2&&selected.ownedReference(original)==original);
        }
    }
}
void cancelledPreparationPersistentSync(){
    for(int kind=0;kind<3;++kind)for(bool recreate:{false,true}){
        Box b;const auto path=b.root/"Local/草稿";
        if(kind==1)CHECK(fs::remove(path));
        auto selected=std::make_unique<gg::Account>(b.root/"Local",b.locator());
        auto first=message(),next=message();
        first.body="Cancelled first body";next.body="Explicit second body";
        const auto child=kind==0?b.root/".ggmail":kind==1?path:selected->base;
        gg::DraftReceipt receipt;
        {
            SyncScope scoped;
            fault={false,0,child.parent_path()};
            bool observerError=false;
            // 草稿の一時ディレクトリだけが存在する段階では介入しない。
            syncObserver=[&](int) noexcept {
                if(fault.enabled)return;
                struct stat st{};
                if(!::lstat(child.c_str(),&st))fault.enabled=S_ISDIR(st.st_mode);
                else if(errno!=ENOENT)observerError=true;
            };
            for(int attempt=0;attempt<2;++attempt){
                if(attempt&&recreate)selected=std::make_unique<gg::Account>(b.root/"Local",b.locator());
                const auto error=rejects([&]{selected->createDraft(attempt?next:first,&receipt);});
                CHECK(!observerError&&fault.hits==attempt+1&&error==(kind==1&&!attempt?Code::Uncertain:Code::Io));
                CHECK(receipt.preparationPending()&&!receipt.commitPossible()&&fs::is_empty(path));
                receipt={};
            }
        }
        const auto saved=selected->createDraft(next,&receipt);
        CHECK(receipt.commitPossible()&&onlyDraft(path)==saved&&mail::readDraft(saved).body==next.body);
    }
}
} // namespace account_writes

void accountWriteGenerationCases(){
    using namespace account_writes;
    staleSelection();
    // normalRetainedSelection は filestore の permissionIsolation が保存先・本文・件数を検査する。
    lockedTargetExchange();
    sidecarEntityExchange();
    draftFolderExchange();
    selectedDraftDirectoryExchange();
    missingLegacyDraftDirectory();
    lightweightReferences();
    draftResultConfirmation();
    rulesGenerationCollision();
    draftValidationBeforePreparation();
    draftPreparationRecovery();
    draftConfirmationSyncMutation();
    unconfirmedBaseAllWrites();
    cancelledPreparationPersistentSync();
}
