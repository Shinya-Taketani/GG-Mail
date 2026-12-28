#pragma once
#include "filestore.hpp"
#include <QTemporaryDir>
#include <fstream>
#include <map>
#include <set>
#include <iostream>

// The linker wraps fsync only for test_account_store. Every ordinary call is
// passed straight through. Synthetic tests arm either one descriptor mutation
// or a persistent EIO for a checked parent after its named child exists.
namespace review_account_write_fsync {
inline std::filesystem::path target;
inline dev_t device=0;
inline ino_t inode=0;
inline bool armed=false,changed=false,append=false;
inline std::filesystem::path failureParent,failureChild;
inline bool failSync=false;
inline int syncAttempts=0,syncFailures=0;
}
extern "C" int __real_fsync(int);
extern "C" int __wrap_fsync(int descriptor) {
    using namespace review_account_write_fsync;
    if(failSync){
        struct stat actual{},parent{},child{};
        if(!::fstat(descriptor,&actual)&&!::stat(failureParent.c_str(),&parent)&&
           actual.st_dev==parent.st_dev&&actual.st_ino==parent.st_ino&&
           !::lstat(failureChild.c_str(),&child)){
            ++syncAttempts;++syncFailures;errno=EIO;return -1;
        }
    }
    if(armed) {
        struct stat info{};
        if(!::fstat(descriptor,&info)&&info.st_dev==device&&info.st_ino==inode) {
            armed=false;
            const int writer=::open(target.c_str(),O_WRONLY|O_NOFOLLOW|O_CLOEXEC);
            if(writer>=0) {
                const char replacement='X';
                const auto offset=append?::lseek(writer,0,SEEK_END):off_t(0);
                changed=offset>=0&&::pwrite(writer,&replacement,1,offset)==1;
                ::close(writer);
            }
        }
    }
    return __real_fsync(descriptor);
}

namespace review_account_write {
inline void check(bool condition) { if(!condition) throw std::runtime_error("account write review assertion failed"); }
struct Fixture {
    QTemporaryDir temporary;
    std::filesystem::path root,config;
    std::shared_ptr<gg::registry::StorageLocator> locator;
    Fixture() {
        check(temporary.isValid());const std::filesystem::path parent=temporary.path().toStdString();
        root=parent/"mail";config=parent/"config/gg-mail";mail::initialize(root);
        locator=std::make_shared<gg::registry::StorageLocator>(root,config);
    }
};
inline std::map<std::string,std::string> files(const std::filesystem::path& path) {
    std::map<std::string,std::string> result;
    if(!std::filesystem::exists(path))return result;
    for(const auto& item:std::filesystem::recursive_directory_iterator(path))if(item.is_regular_file()) {
        const auto name=item.path().lexically_relative(path).native();
        if(name=="write.lock")continue;
        std::ifstream stream(item.path(),std::ios::binary);
        result.emplace(name,std::string(std::istreambuf_iterator<char>(stream),{}));
    }
    return result;
}
inline std::set<std::string> directories(const std::filesystem::path& path) {
    std::set<std::string> result;
    for(const auto& item:std::filesystem::recursive_directory_iterator(path))if(item.is_directory())
        result.insert(item.path().lexically_relative(path).native());
    return result;
}
template<class F> inline bool refused(F operation) {try{operation();return false;}catch(...){return true;}}
inline mail::Message message() {mail::Message result;result.subject="Synthetic selected target";result.body="Keep this input";return result;}
inline void replace(Fixture& fixture) {
    std::filesystem::rename(fixture.root/"Local",fixture.root/"retained");
    mail::makeFolder(fixture.root/"Local");
    for(const auto& name:mail::topNames)if(name!="User")mail::makeFolder(fixture.root/"Local"/name);
}
inline void staleSelection() {
    Fixture fixture;auto selected=std::make_shared<gg::Account>(fixture.root/"Local",fixture.locator);
    const auto token=selected->storage.token;const auto original=files(selected->account);
    replace(fixture);const auto replacement=files(fixture.root/"Local");
    check(fixture.locator->resolve(fixture.root/"Local").token!=token);
    const bool writable=selected->writable();
    const bool draftRefused=refused([&]{selected->createDraft(message());});
    const bool rulesRefused=refused([&]{selected->save(selected->book());});
    const bool folderRefused=refused([&]{selected->createFolder("受信/Unexpected");});
    check(!writable&&draftRefused&&rulesRefused&&folderRefused);
    check(files(fixture.root/"retained")==original&&files(fixture.root/"Local")==replacement);
}
inline void normalRetainedSelection() {
    Fixture fixture;auto selected=std::make_shared<gg::Account>(fixture.root/"Local",fixture.locator);
    const auto content=message();const auto saved=selected->createDraft(content);
    check(saved.parent_path()==fixture.root/"Local/草稿");
    check(files(fixture.root/"Local/草稿").size()==1);
    check(mail::readDraft(saved).body==content.body);
}
inline void lockedTargetExchange() {
    for(const auto stage:{"after-lock","before-write","before-rename"})for(int operation=0;operation<5;++operation) {
        Fixture fixture;gg::Account setup(fixture.root/"Local",fixture.locator);
        {std::ofstream stream(setup.account/"受信/synthetic.txt",std::ios::binary);
            stream<<"\f! r:1\r\nFrom: billing@example.invalid\r\nSubject: Bill\r\n\r\nSynthetic\r\n";check(bool(stream));}
        setup.createFolder("受信/Target");
        auto parsed=gg::parse("Bill\n\t\"From:\" が \"billing@example.invalid\" を含む\n\t→ \"Target\"に移動する\n",setup.folders().keys());
        check(parsed.error.isEmpty()&&parsed.rules.size()==1);auto rules=setup.book();rules["rules"]=parsed.rules;setup.save(rules);
        gg::Job job;auto preview=setup.trial({"受信"},setup.book(),job);check(preview.changed==1);
        check(setup.apply(preview,job).committed==1);
        if(operation!=4){check(setup.undo()==1);preview=setup.trial({"受信"},setup.book(),job);}
        const auto beforeMail=files(setup.account),beforeSidecars=files(setup.base);
        const auto beforeDirectories=directories(setup.base);bool exchanged=false;
        gg::Account selected(setup.account,fixture.locator,[&](const char* point){
            if(!exchanged&&std::string(point)==stage){replace(fixture);exchanged=true;}
        });
        const auto book=selected.book();
        const bool denied=refused([&]{
            if(operation==0)selected.createDraft(message());
            if(operation==1)selected.save(book);
            if(operation==2)selected.createFolder("受信/Unexpected");
            if(operation==3)selected.apply(preview,job);
            if(operation==4)selected.undo();
        });
        check(exchanged&&denied&&!selected.writable());
        check(files(fixture.root/"retained")==beforeMail&&files(fixture.root/"Local").empty());
        check(files(setup.base)==beforeSidecars);
        check(directories(setup.base)==beforeDirectories);
    }
}
inline void sidecarEntityExchange() {
    for(bool managed:{false,true}) {
        Fixture fixture;auto candidate=managed?fixture.locator->newMailbox():fixture.locator->resolve(fixture.root/"Local");
        const auto mailbox=fixture.locator->registerMailbox(candidate.token,0);gg::Account selected(mailbox.account,fixture.locator);
        const auto saved=selected.createDraft(message());const auto oldDrafts=files(saved.parent_path());
        const auto oldSidecars=files(selected.base);const auto held=selected.base.parent_path()/"retained-sidecars";
        std::filesystem::rename(selected.base,held);std::filesystem::create_directory(selected.base);
        if(managed)std::filesystem::create_directory(selected.base/"drafts");
        check(!selected.writable()&&refused([&]{selected.createDraft(message());}));
        check(files(held)==oldSidecars&&files(selected.base).empty());
        if(!managed)check(files(saved.parent_path())==oldDrafts);
    }
}
inline void draftFolderExchange() {
    Fixture fixture;bool exchanged=false;
    gg::Account selected(fixture.root/"Local",fixture.locator,[&](const char* stage){
        if(!exchanged&&std::string(stage)=="before-rename") {
            std::filesystem::rename(fixture.root/"Local/草稿",fixture.root/"Local/retained-drafts");
            mail::makeFolder(fixture.root/"Local/草稿");exchanged=true;
        }
    });
    check(refused([&]{selected.createDraft(message());})&&exchanged);
    check(files(fixture.root/"Local/草稿").empty()&&files(fixture.root/"Local/retained-drafts").empty());
}
// R1: the parent account remains unchanged; only the actual draft directory is
// exchanged with a second account after selection, before any draft FD is used.
inline void selectedDraftDirectoryExchange() {
    int denied=0,unchanged=0;
    for(bool managed:{false,true})for(bool afterLock:{false,true}) {
        Fixture fixture;
        const auto first=managed?fixture.locator->registerMailbox(fixture.locator->newMailbox().token,0):
            fixture.locator->resolve(fixture.root/"Local");
        const auto second=fixture.locator->registerMailbox(fixture.locator->newMailbox().token,
            fixture.locator->view().revision);
        gg::Account other(second.account,fixture.locator);other.createDraft(message());
        const auto firstDrafts=managed?first.drafts:first.account/"草稿";
        const auto secondDrafts=second.drafts,hold=fixture.root/"drafts-exchange-held";
        std::map<std::string,std::string> injected;
        bool exchanged=false;
        auto exchange=[&] {
            std::filesystem::rename(firstDrafts,hold);
            std::filesystem::rename(secondDrafts,firstDrafts);
            std::filesystem::rename(hold,secondDrafts);
            exchanged=true;injected=files(fixture.root);
        };
        gg::Account selected(first.account,fixture.locator,[&](const char* stage) {
            if(afterLock&&!exchanged&&std::string(stage)=="after-lock")exchange();
        });
        if(!afterLock)exchange();
        try{selected.createDraft(message());}
        catch(const gg::registry::Error& error) {
            if(error.code==gg::registry::Code::Reconfirm)++denied;
        }
        check(exchanged);
        if(files(fixture.root)==injected)++unchanged;
    }
    std::cout<<"R1 selected draft directory: denied="<<denied<<"/4 unchanged="<<unchanged<<"/4\n";
    check(denied==4&&unchanged==4);
}
inline void missingLegacyDraftDirectory() {
    {
        Fixture fixture;check(std::filesystem::remove(fixture.root/"Local/草稿"));
        gg::Account selected(fixture.root/"Local",fixture.locator);
        const auto first=selected.createDraft(message()),second=selected.createDraft(message());
        check(first!=second&&files(first.parent_path()).size()==2);
        check(mail::readDraft(first).body==message().body&&mail::readDraft(second).body==message().body);
    }
    int denied=0;
    for(const auto stage:{"before-call","after-lock","before-draft-publish"}) {
        Fixture fixture;check(std::filesystem::remove(fixture.root/"Local/草稿"));
        bool competing=false;std::map<std::string,std::string> injected;
        auto compete=[&] {
            mail::makeFolder(fixture.root/"Local/草稿");
            mail::saveDraft(fixture.root/"Local/草稿",message());
            competing=true;injected=files(fixture.root/"Local");
        };
        gg::Account selected(fixture.root/"Local",fixture.locator,[&](const char* point) {
            if(!competing&&std::string(stage)==point)compete();
        });
        if(std::string(stage)=="before-call")compete();
        try{selected.createDraft(message());}
        catch(const gg::registry::Error& error){if(error.code==gg::registry::Code::Reconfirm)++denied;}
        check(competing&&files(fixture.root/"Local")==injected);
    }
    check(denied==3);
    {
        Fixture fixture;const auto box=fixture.locator->registerMailbox(fixture.locator->newMailbox().token,0);
        gg::Account selected(box.account,fixture.locator);check(std::filesystem::remove(box.drafts));
        bool rejected=false;try{selected.createDraft(message());}
        catch(const gg::registry::Error& error){rejected=error.code==gg::registry::Code::Reconfirm;}
        check(rejected&&!std::filesystem::exists(box.drafts));
    }
    std::cout<<"R1 missing drafts: normal=2 competing-denied="<<denied<<"/3 managed-not-repaired=1\n";
}
inline void lightweightReferences() {
    Fixture fixture;
    const auto reference=gg::Account(fixture.root/"Local",fixture.locator).reference();
    gg::Account reopened(reference,fixture.locator);check(reopened.writable());
    check(reopened.reference()==reference);
    std::filesystem::rename(fixture.root/"Local/草稿",fixture.root/"Local/retained-drafts");
    mail::makeFolder(fixture.root/"Local/草稿");
    const auto injected=files(fixture.root);bool rejected=false;
    try{gg::Account changed(reference,fixture.locator);}
    catch(const gg::registry::Error& error){rejected=error.code==gg::registry::Code::Reconfirm;}
    check(rejected&&!reopened.writable()&&files(fixture.root)==injected);
    Fixture parentFixture;const auto parentReference=gg::Account(parentFixture.root/"Local",parentFixture.locator).reference();
    replace(parentFixture);rejected=false;
    try{gg::Account changed(parentReference,parentFixture.locator);}
    catch(const gg::registry::Error& error){rejected=error.code==gg::registry::Code::Reconfirm;}
    check(rejected);
    Fixture listedFixture;
    const auto listed=listedFixture.locator->resolve(listedFixture.root/"Local");
    replace(listedFixture);const auto injectedListing=files(listedFixture.root);
    auto stale=gg::Account::forListing(listed,listedFixture.locator);
    bool referenceRejected=false,writeRejected=false;
    try{stale.reference();}
    catch(const gg::registry::Error& error){referenceRejected=error.code==gg::registry::Code::Reconfirm;}
    try{stale.createDraft(message());}
    catch(const gg::registry::Error& error){writeRejected=error.code==gg::registry::Code::Reconfirm;}
    check(referenceRejected&&writeRejected&&!stale.writable()&&files(listedFixture.root)==injectedListing);
    auto valid=gg::Account::forListing(listedFixture.locator->resolve(listedFixture.root/"Local"),listedFixture.locator);
    check(valid.writable()&&!valid.folders().isEmpty()&&valid.reference().storage.account==listedFixture.root/"Local");
}
inline void draftResultConfirmation() {
    int saved=0,blocked=0;
    for(int alteration=0;alteration<5;++alteration) {
        Fixture fixture;bool renamed=false,prepared=false;gg::DraftReceipt receipt;
        gg::Account selected(fixture.root/"Local",fixture.locator,[&](const char* stage) {
            if(std::string(stage)=="after-temp-open")prepared=receipt.available();
            if(std::string(stage)=="after-rename"){renamed=true;throw std::bad_alloc();}
        });
        bool uncertain=false;
        try{selected.createDraft(message(),&receipt);}
        catch(const gg::registry::Error& error){uncertain=error.code==gg::registry::Code::Uncertain;}
        check(uncertain&&renamed&&prepared&&receipt.available());
        auto entries=mail::children(fixture.root/"Local/草稿",false);check(entries.size()==1);
        const auto file=entries.front();
        if(alteration==1)std::filesystem::remove(file);
        if(alteration==2){std::ofstream stream(file,std::ios::binary|std::ios::app);stream<<"changed";}
        if(alteration==3) {
            const auto original=files(file.parent_path());check(original.size()==1);
            std::filesystem::rename(file,fixture.root/"old-draft-file");
            std::ofstream stream(file,std::ios::binary);stream<<original.begin()->second;
        }
        if(alteration==4) {
            std::filesystem::rename(fixture.root/"Local/草稿",fixture.root/"retained-drafts");
            mail::makeFolder(fixture.root/"Local/草稿");
        }
        const auto injected=files(fixture.root);
        try {
            const auto result=selected.confirmDraft(receipt);
            if(alteration==0){check(result==file&&mail::readDraft(*result).body==message().body);++saved;}
            else check(false);
        }catch(const gg::registry::Error& error) {
            check(alteration!=0&&(error.code==gg::registry::Code::Uncertain||error.code==gg::registry::Code::Reconfirm));++blocked;
        }
        check(files(fixture.root)==injected);
    }
    {
        Fixture fixture;
        gg::Account selected(fixture.root/"Local",fixture.locator,[](const char* stage) {
            if(std::string(stage)=="before-rename")throw gg::registry::Error(gg::registry::Code::Reconfirm);
        });
        gg::DraftReceipt receipt;bool rejected=false;
        try{selected.createDraft(message(),&receipt);}
        catch(const gg::registry::Error& error){rejected=error.code==gg::registry::Code::Reconfirm;}
        check(rejected&&receipt.available()&&!selected.confirmDraft(receipt)&&files(fixture.root/"Local/草稿").empty());
    }
    std::cout<<"R6 receipt: saved="<<saved<<" blocked="<<blocked<<" rejected-not-committed=1\n";
    check(saved==1&&blocked==4);
}
inline void rulesGenerationCollision() {
    Fixture fixture;gg::Account selected(fixture.root/"Local",fixture.locator);
    selected.save(selected.book());const auto book=selected.book();
    const auto original=files(selected.base);const auto structure=directories(selected.base);
    auto sources=std::make_shared<mail::runtime::Sources>(mail::runtime::Sources{
        [id=book["version"].toString().toStdString()]{return id;},[]{return std::time_t(946684800);}});
    mail::runtime::Scope scope(sources);
    bool conflict=false;
    try{selected.save(book);}catch(const gg::registry::Error& error){conflict=error.code==gg::registry::Code::Conflict;}
    check(conflict&&files(selected.base)==original&&directories(selected.base)==structure&&selected.book()==book);
}
inline void draftValidationBeforePreparation() {
    Fixture fixture;gg::Account selected(fixture.root/"Local",fixture.locator);
    auto invalid=message();invalid.to="badaddress";gg::DraftReceipt receipt;
    bool invalidInput=false;
    try{selected.createDraft(invalid,&receipt);}catch(const std::runtime_error& e){invalidInput=std::string_view(e.what())=="draft operation failed";}
    check(invalidInput&&!receipt.available()&&!std::filesystem::exists(fixture.root/".ggmail"));
    check(files(fixture.root/"Local/草稿").empty()&&selected.writable());
    // Failure after our own base creation may update only that pinned receipt.
    bool injected=false;
    gg::Account owned(selected.reference(),fixture.locator,[&](const char* stage){
        if(!injected&&std::string(stage)=="after-lock"){injected=true;throw gg::registry::Error(gg::registry::Code::Io);}
    });
    const auto initial=owned.reference();bool io=false;
    try{owned.createDraft(message(),&receipt);}catch(const gg::registry::Error& e){io=e.code==gg::registry::Code::Io;}
    const auto updated=owned.draftReference(receipt);
    check(injected&&io&&updated&&updated->baseIdentity&&!initial.baseIdentity&&receipt.preparationPending()&&!receipt.commitPossible());
    check(files(fixture.root/"Local/草稿").empty());
    gg::Account reopened(*updated,fixture.locator);check(reopened.writable());
    std::filesystem::rename(owned.base,owned.base.parent_path()/"retained-owned-base");
    std::filesystem::create_directory(owned.base);
    check(!owned.draftReference(receipt)&&!owned.writable());
    // An external creation since selection never becomes an owned base.
    Fixture external;gg::Account stale(external.root/"Local",external.locator);
    const auto expected=stale.reference();
    {gg::Account creator(external.root/"Local",external.locator);creator.save(creator.book());}
    const auto before=files(external.root);
    bool conflict=false;
    try{stale.createDraft(message(),&receipt);}catch(const gg::registry::Error& e){conflict=e.code==gg::registry::Code::Conflict;}
    const auto unchanged=stale.draftReference(receipt);
    check(conflict&&stale.reference()==expected&&unchanged&&!unchanged->baseIdentity&&files(external.root)==before);
    std::cout<<"Review03 validation: invalid-no-metadata=1 owned-reference=1 external-reference-rejected=2\n";
}
inline void draftPreparationRecovery() {
    int recovered=0,cancelled=0,continued=0,exchanged=0;
    for(bool legacyDrafts:{false,true})for(int action=0;action<4;++action){
        Fixture fixture;if(legacyDrafts)check(std::filesystem::remove(fixture.root/"Local/草稿"));
        bool failed=false,repeat=false;gg::DraftReceipt receipt;
        const std::string boundary=legacyDrafts?"before-draft-directory-sync":"before-preparation-sync";
        gg::Account selected(fixture.root/"Local",fixture.locator,[&](const char* stage){
            if(!failed&&stage==boundary){failed=true;throw gg::registry::Error(gg::registry::Code::Io);}
            if(repeat&&std::string(stage)=="before-preparation-resync")throw gg::registry::Error(gg::registry::Code::Io);
        });
        bool io=false;try{selected.createDraft(message(),&receipt);}catch(const gg::registry::Error& e){io=e.code==(legacyDrafts?gg::registry::Code::Uncertain:gg::registry::Code::Io);}
        check(failed&&io&&receipt.preparationPending()&&!receipt.commitPossible()&&files(fixture.root/"Local/草稿").empty());
        const auto expected=selected.draftReference(receipt);check(bool(expected));
        if(action==0){
            selected.recoverDraftPreparation(receipt);
            check(!receipt.preparationPending()&&!receipt.commitPossible()&&files(fixture.root/"Local/草稿").empty());
            const auto saved=selected.createDraft(message(),&receipt);
            check(mail::readDraft(saved).body==message().body&&files(saved.parent_path()).size()==1);++recovered;
        }else if(action==1){
            receipt=gg::DraftReceipt{};check(files(fixture.root/"Local/草稿").empty());
            gg::Account reopened(*expected,fixture.locator);check(reopened.writable());++cancelled;
        }else if(action==2){
            repeat=true;bool denied=false;
            try{selected.recoverDraftPreparation(receipt);}catch(const gg::registry::Error& e){denied=e.code==gg::registry::Code::Io;}
            check(denied&&receipt.preparationPending()&&files(fixture.root/"Local/草稿").empty());++continued;
        }else{
            const auto target=legacyDrafts?fixture.root/"Local/草稿":selected.base;
            std::filesystem::rename(target,target.parent_path()/"retained-preparation");std::filesystem::create_directory(target);
            const auto before=files(fixture.root);bool denied=false;
            try{selected.recoverDraftPreparation(receipt);}catch(const gg::registry::Error& e){denied=e.code==gg::registry::Code::Reconfirm;}
            check(denied&&!selected.draftReference(receipt)&&files(fixture.root)==before);++exchanged;
        }
    }
    std::cout<<"Review03 preparation: retry="<<recovered<<" cancel="<<cancelled<<" continued="<<continued<<" exchange="<<exchanged<<" (each /2), final-eml=2\n";
    check(recovered==2&&cancelled==2&&continued==2&&exchanged==2);
    Fixture fixture;gg::DraftReceipt receipt;
    gg::Account selected(fixture.root/"Local",fixture.locator,[](const char* stage){
        if(std::string(stage)=="after-dir-sync")throw gg::registry::Error(gg::registry::Code::Io);
    });
    bool uncertain=false;try{selected.createDraft(message(),&receipt);}catch(const gg::registry::Error& e){uncertain=e.code==gg::registry::Code::Uncertain;}
    check(uncertain&&receipt.commitPossible()&&!receipt.preparationPending()&&files(fixture.root/"Local/草稿").size()==1);
    bool denied=false;try{selected.recoverDraftPreparation(receipt);}catch(const gg::registry::Error& e){denied=e.code==gg::registry::Code::Reconfirm;}
    check(denied&&bool(selected.confirmDraft(receipt))&&files(fixture.root/"Local/草稿").size()==1);
}
inline void draftConfirmationSyncMutation() {
    int denied=0;
    for(int phase=0;phase<4;++phase) {
        Fixture fixture;gg::DraftReceipt receipt;
        gg::Account selected(fixture.root/"Local",fixture.locator,[](const char* stage) {
            if(std::string_view(stage)=="after-rename")throw gg::registry::Error(gg::registry::Code::Io);
        });
        bool uncertain=false;
        try{selected.createDraft(message(),&receipt);}catch(const gg::registry::Error& error){uncertain=error.code==gg::registry::Code::Uncertain;}
        const auto emls=mail::children(fixture.root/"Local/草稿",false);
        check(uncertain&&receipt.commitPossible()&&emls.size()==1);
        const auto content=mail::draft_detail::readFile(emls.front(),1024*1024);
        struct stat file{};check(!::stat(emls.front().c_str(),&file));
        if(phase) {
            // A fixed old mtime makes even a same-size write observable without
            // waiting for a filesystem timestamp tick.
            const timespec times[2]{{0,UTIME_OMIT},{1,0}};
            check(!::utimensat(AT_FDCWD,emls.front().c_str(),times,AT_SYMLINK_NOFOLLOW));
            struct stat trigger{};
            const auto triggerPath=phase==2?emls.front().parent_path():emls.front();
            check(!::stat(triggerPath.c_str(),&trigger));
            review_account_write_fsync::target=emls.front();review_account_write_fsync::device=trigger.st_dev;
            review_account_write_fsync::inode=trigger.st_ino;review_account_write_fsync::append=phase==3;
            review_account_write_fsync::changed=false;review_account_write_fsync::armed=true;
        }
        bool rejected=false,confirmed=false;
        try{confirmed=bool(selected.confirmDraft(receipt));}catch(const gg::registry::Error& error){rejected=error.code==gg::registry::Code::Uncertain;}
        review_account_write_fsync::armed=false;
        struct stat after{};check(!::stat(emls.front().c_str(),&after)&&after.st_dev==file.st_dev&&after.st_ino==file.st_ino);
        check(mail::children(emls.front().parent_path(),false).size()==1);
        if(!phase)check(confirmed&&!rejected&&mail::draft_detail::readFile(emls.front(),1024*1024)==content);
        else {
            check(review_account_write_fsync::changed&&rejected&&!confirmed&&mail::draft_detail::readFile(emls.front(),1024*1024)!=content);
            ++denied;
        }
    }
    check(denied==3);
    std::cout<<"Review03 receipt-sync: same-inode-file=reject same-inode-parent=reject size-change=reject normal=1 false-success=0 foreign-delete=0\n";
}
inline std::map<std::string,std::string> completeTree(const std::filesystem::path& path) {
    std::map<std::string,std::string> result;
    for(const auto& item:std::filesystem::recursive_directory_iterator(path)){
        const auto name=item.path().lexically_relative(path).native();
        struct stat status{};check(!::lstat(item.path().c_str(),&status));
        const auto metadata=std::to_string(status.st_dev)+":"+std::to_string(status.st_ino)+":"+
            std::to_string(status.st_mode)+":"+std::to_string(status.st_nlink)+":";
        if(item.is_directory())result.emplace(name,metadata+"directory");
        else {std::ifstream stream(item.path(),std::ios::binary);
            result.emplace(name,metadata+std::string(std::istreambuf_iterator<char>(stream),{}));}
    }
    return result;
}
inline void unconfirmedBaseAllWrites() {
    int rejected=0,unchanged=0,statePathReached=0;
    for(int operation=0;operation<6;++operation){
        Fixture fixture;gg::Account selected(fixture.root/"Local",fixture.locator);
        const auto original=selected.reference();check(!original.baseIdentity);
        const auto rules=selected.book();
        {std::ofstream stream(fixture.root/"Local/受信/synthetic.txt",std::ios::binary);
            stream<<"\f! r:1\r\nFrom: sender@example.invalid\r\nSubject: Review04\r\n\r\nSynthetic\r\n";check(bool(stream));}
        gg::Job job;auto preview=selected.trial({"受信"},rules,job,true);
        check(!preview.cancelled&&preview.items.size()==1&&preview.changed==0);
        preview.event="synthetic-review04-event";
        std::filesystem::create_directories(selected.base);
        {std::ofstream stream(selected.base/"foreign-marker",std::ios::binary);stream<<"External synthetic identity";check(bool(stream));}
        const auto before=completeTree(selected.base);
        bool denied=false;
        try{
            if(operation==0)selected.createDraft(message());
            if(operation==1)selected.save(rules);
            if(operation==2)selected.createFolder("受信/Unexpected");
            if(operation==3)selected.apply(preview,job);
            if(operation==4)selected.undo();
            if(operation==5)selected.save(rules); // history restoration uses this write entry
        }catch(const gg::registry::Error& error){denied=error.code==gg::registry::Code::Conflict||error.code==gg::registry::Code::Reconfirm;}
        check(denied);++rejected;
        check(completeTree(selected.base)==before);++unchanged;
        check(selected.reference()==original);
        const auto safe=selected.ownedReference(original);check(safe&&*safe==original&&!safe->baseIdentity);
        // A new explicit selection may use the valid existing directory.
        gg::Account confirmed(fixture.root/"Local",fixture.locator);
        if(operation==3){
            check(confirmed.apply(preview,job).committed==0);
            check(confirmed.state()["seen"].toObject().contains(preview.event));++statePathReached;
        }else if(operation==0){check(mail::readDraft(confirmed.createDraft(message())).body==message().body);}
        else if(operation==2){confirmed.createFolder("受信/Confirmed");check(confirmed.folders().contains("受信/Confirmed"));}
        else if(operation!=4){confirmed.save(confirmed.book());check(!confirmed.book()["version"].toString().isEmpty());}
        // Undo has no history in this absence fixture: it is stopped by the
        // target guard before its history precondition, not an exercised undo.
    }
    Fixture fixture;gg::Account owned(fixture.root/"Local",fixture.locator);
    const auto before=owned.reference();owned.save(owned.book());
    const auto after=owned.ownedReference(before);check(after&&after->baseIdentity&&*after==owned.reference());
    owned.save(owned.book());check(owned.ownedReference(*after)==after);
    auto unrelated=before;unrelated.storage.token+="-other";check(!owned.ownedReference(unrelated));
    std::filesystem::rename(owned.base,owned.base.parent_path()/"retained-review04-owned");
    std::filesystem::create_directory(owned.base);check(!owned.ownedReference(before));
    check(rejected==6&&unchanged==6&&statePathReached==1);
    std::cout<<"F2 unconfirmed base: guarded=6/6 whole-tree-unchanged=6/6 external-write=0 explicit-state-event=1 first-and-second-owned-save=2 undo-history-not-reached=1\n";
}
inline void cancelledPreparationPersistentSync() {
    int rejected=0,recovered=0;
    for(int kind=0;kind<3;++kind)for(bool recreate:{false,true}){
        Fixture fixture;if(kind==1)check(std::filesystem::remove(fixture.root/"Local/草稿"));
        auto selected=std::make_shared<gg::Account>(fixture.root/"Local",fixture.locator);
        auto& faultParent=review_account_write_fsync::failureParent;
        auto& faultChild=review_account_write_fsync::failureChild;
        faultParent=kind==0?fixture.root:kind==1?fixture.root/"Local":selected->base.parent_path();
        faultChild=kind==0?fixture.root/".ggmail":kind==1?fixture.root/"Local/草稿":selected->base;
        review_account_write_fsync::failSync=true;
        review_account_write_fsync::syncAttempts=review_account_write_fsync::syncFailures=0;
        gg::DraftReceipt receipt;auto first=message();first.body="Cancelled first body";
        bool firstDenied=false;
        try{selected->createDraft(first,&receipt);}catch(const gg::registry::Error& error){
            firstDenied=error.code==gg::registry::Code::Io||error.code==gg::registry::Code::Uncertain;}
        const auto firstAttempts=review_account_write_fsync::syncAttempts,firstFailures=review_account_write_fsync::syncFailures;
        check(firstDenied&&firstAttempts==1&&firstFailures==1&&receipt.preparationPending()&&!receipt.commitPossible());
        check(files(fixture.root/"Local/草稿").empty());receipt=gg::DraftReceipt{};
        if(recreate){fixture.locator=std::make_shared<gg::registry::StorageLocator>(fixture.root,fixture.config);
            selected=std::make_shared<gg::Account>(fixture.root/"Local",fixture.locator);}
        review_account_write_fsync::syncAttempts=review_account_write_fsync::syncFailures=0;
        auto next=message();next.body="Explicit second body";bool secondDenied=false;
        try{selected->createDraft(next,&receipt);}catch(const gg::registry::Error& error){secondDenied=error.code==gg::registry::Code::Io;}
        const auto secondAttempts=review_account_write_fsync::syncAttempts,secondFailures=review_account_write_fsync::syncFailures;
        check(secondDenied&&secondAttempts==1&&secondFailures==1&&receipt.preparationPending()&&!receipt.commitPossible());
        check(files(fixture.root/"Local/草稿").empty());++rejected;
        review_account_write_fsync::failSync=false;receipt=gg::DraftReceipt{};
        const auto saved=selected->createDraft(next,&receipt);
        check(files(saved.parent_path()).size()==1&&mail::readDraft(saved).body==next.body&&receipt.commitPossible());++recovered;
        std::cout<<"F4 cancelled preparation: parent="<<kind<<" recreated="<<recreate<<" first-sync="<<firstAttempts
            <<" first-EIO="<<firstFailures<<" second-sync="<<secondAttempts<<" second-EIO="<<secondFailures
            <<" continued-eml=0 recovered-eml=1 old-body=0\n";
    }
    check(rejected==6&&recovered==6);
}
inline void run() {staleSelection();normalRetainedSelection();lockedTargetExchange();sidecarEntityExchange();draftFolderExchange();selectedDraftDirectoryExchange();missingLegacyDraftDirectory();lightweightReferences();draftResultConfirmation();rulesGenerationCollision();draftValidationBeforePreparation();draftPreparationRecovery();draftConfirmationSyncMutation();unconfirmedBaseAllWrites();cancelledPreparationPersistentSync();}
}
