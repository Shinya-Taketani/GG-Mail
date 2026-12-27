#pragma once
#include "application/storage_locator.hpp"
#include "adapters/registry_io.hpp"
#include "filestore.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QTemporaryDir>
#include <fstream>
#include <future>
#include <iostream>
#include <map>
#include <sys/stat.h>

// Regression cases for work 003 review findings 2--5. All paths are synthetic.
namespace registry_review_cases {
namespace fs = std::filesystem;
using gg::registry::Code;
using gg::registry::Error;
using gg::registry::Mailbox;
using gg::registry::StorageLocator;
using gg::registry::Checkpoint;
class InvariantFailure : public std::runtime_error {
public:
    explicit InvariantFailure(int line):std::runtime_error("registry review invariant at line "+std::to_string(line)) {}
};
inline void check(bool condition,int line) {
    if(!condition)throw InvariantFailure(line);
}
#define GG_REGISTRY_REVIEW_CHECK(x) ::registry_review_cases::check(bool(x),__LINE__)
struct Fixture {
    QTemporaryDir temporary;
    fs::path parent,root,config;
    Fixture() {
        GG_REGISTRY_REVIEW_CHECK(temporary.isValid());
        parent=temporary.path().toStdString();root=parent/"mail";config=parent/"config/gg-mail";
        mail::initialize(root);
    }
    fs::path profile() const {return root/".ggmail/profiles/default";}
    std::shared_ptr<StorageLocator> locator(Checkpoint hook={}) const {
        return std::make_shared<StorageLocator>(root,config,gg::registry::newId,std::move(hook));
    }
};
inline QByteArray bytes(const fs::path& path) {
    const auto value=mail::draft_detail::readFile(path,5*1024*1024);
    return QByteArray(value.data(),qsizetype(value.size()));
}
inline QJsonObject manifest(const Fixture& f) {return gg::registry::strictObject(bytes(f.profile()/"manifest.json"));}
inline Mailbox local(StorageLocator& locator) {
    for(const auto& box:locator.list())if(box.legacyName==std::optional<std::string>("Local"))return box;
    throw std::runtime_error("synthetic Local missing");
}
template<class F> inline Code rejected(F&& action) {
    try{action();}catch(const Error& e){return e.code;}
    throw std::runtime_error("registry operation unexpectedly accepted");
}
template<class F> inline void refused(F&& action) {
    bool denied=false;try{action();}catch(...){denied=true;}
    GG_REGISTRY_REVIEW_CHECK(denied);
}
using Tree=std::map<std::string,QByteArray>;
inline Tree tree(const fs::path& root) {
    Tree result;
    if(!fs::exists(root))return result;
    for(const auto& entry:fs::recursive_directory_iterator(root)) {
        const auto relative=entry.path().lexically_relative(root).native();
        if(entry.is_regular_file())result[relative]=bytes(entry.path());
        else result[relative]="directory";
    }
    return result;
}
inline int managedAreaCount(const Fixture& f) {
    int count=0;const auto accounts=f.profile()/"accounts";
    if(fs::exists(accounts))for(const auto& entry:fs::directory_iterator(accounts))
        if(gg::registry::uuid4(QString::fromStdString(entry.path().filename().native())))++count;
    return count;
}

inline void isolatedInvalidCandidate() {
    Fixture f;const auto extra=f.root/"Extra";fs::create_directory(extra);
    GG_REGISTRY_REVIEW_CHECK(!::chmod(extra.c_str(),0775));
    struct stat mode{};GG_REGISTRY_REVIEW_CHECK(!::stat(extra.c_str(),&mode)&&(mode.st_mode&0777)==0775);
    const auto unchanged=tree(extra);auto locator=f.locator();
    for(int reload=0;reload<2;++reload) {
        const auto boxes=locator->list();
        GG_REGISTRY_REVIEW_CHECK(local(*locator).writable);
        for(const auto& box:boxes)if(box.account==extra)
            GG_REGISTRY_REVIEW_CHECK(!box.writable&&box.needsReview);
        refused([&]{gg::Account abnormal(extra,locator);mail::Message message;message.body="Synthetic denied";abnormal.createDraft(message);});
        gg::Account normal(f.root/"Local",locator);GG_REGISTRY_REVIEW_CHECK(normal.writable());
        mail::Message message;message.subject="Synthetic normal";message.body="Permission isolation";
        const auto draft=normal.createDraft(message);GG_REGISTRY_REVIEW_CHECK(fs::is_regular_file(draft));
        const auto book=normal.book();normal.save(book);
        GG_REGISTRY_REVIEW_CHECK(normal.book()["rules"].toArray().isEmpty()&&tree(extra)==unchanged);
        locator=f.locator();
    }
    GG_REGISTRY_REVIEW_CHECK(!::stat(extra.c_str(),&mode)&&(mode.st_mode&0777)==0775);
}

inline void isolatedChangedLegacy() {
    Fixture f;auto locator=f.locator();const auto legacy=locator->registerMailbox(local(*locator).token,0);
    const auto managed=locator->registerMailbox(locator->newMailbox().token,1);
    const auto bindingPath=f.config/"profiles"/managed.profileId.toStdString()/"binding.json";
    const auto binding=bytes(bindingPath),originalManifest=bytes(f.profile()/"manifest.json");
    const auto held=f.parent/"held";fs::rename(f.root/"Local",held);fs::create_directories(f.root/"Local/受信");
    const auto oldBefore=tree(held),replacementBefore=tree(f.root/"Local");
    for(int reload=0;reload<2;++reload) {
        locator=f.locator();const auto resolved=locator->resolve(managed.account);
        GG_REGISTRY_REVIEW_CHECK(resolved.writable&&!resolved.needsReview);
        const auto changed=locator->resolve(legacy.account);
        GG_REGISTRY_REVIEW_CHECK(changed.registered&&changed.needsReview&&!changed.writable);
        GG_REGISTRY_REVIEW_CHECK(locator->list().size()==2);
        refused([&]{gg::Account abnormal(legacy.account,locator);mail::Message message;message.body="Synthetic denied";abnormal.createDraft(message);});
        refused([&]{gg::Account abnormal(legacy.account,locator);abnormal.save(abnormal.book());});
        gg::Account normal(managed.account,locator);mail::Message message;message.body="Synthetic managed draft";
        const auto draft=normal.createDraft(message);GG_REGISTRY_REVIEW_CHECK(draft.parent_path()==managed.drafts&&mail::readDraft(draft).body==message.body);
        normal.save(normal.book());GG_REGISTRY_REVIEW_CHECK(normal.book()["owner"]==managed.accountId);
        GG_REGISTRY_REVIEW_CHECK(tree(held)==oldBefore&&tree(f.root/"Local")==replacementBefore);
        GG_REGISTRY_REVIEW_CHECK(bytes(bindingPath)==binding&&bytes(f.profile()/"manifest.json")==originalManifest);
    }
}

inline void initialInstallationBoundaries(const std::string& only={}) {
    for(const auto boundary:{"before-write","before-file-sync","before-rename","after-rename","before-dir-sync"}) {
        if(!only.empty()&&only!=boundary)continue;
        Fixture f;bool injected=false;
        auto locator=f.locator([&](const char* stage){if(!injected&&std::string(stage)==boundary){injected=true;throw Error(Code::Interrupted);}});
        const auto token=local(*locator).token;
        const auto code=rejected([&]{locator->registerMailbox(token,0);});
        const bool renamed=std::string(boundary)=="after-rename"||std::string(boundary)=="before-dir-sync";
        GG_REGISTRY_REVIEW_CHECK(injected&&code==(renamed?Code::Uncertain:Code::Interrupted));
        // The injection is in the first write, installation.json, before any manifest.
        GG_REGISTRY_REVIEW_CHECK(!fs::exists(f.profile()/"manifest.json"));
        const auto installation=f.config/"installation.json";
        const auto committed=fs::exists(installation)?bytes(installation):QByteArray();
        auto restarted=f.locator();const auto selected=restarted->registerMailbox(local(*restarted).token,0,true);
        GG_REGISTRY_REVIEW_CHECK(selected.writable&&selected.registered&&restarted->view().revision==1);
        GG_REGISTRY_REVIEW_CHECK(manifest(f)["mailboxes"].toArray().size()==1);
        if(!committed.isEmpty())GG_REGISTRY_REVIEW_CHECK(bytes(installation)==committed);
        const auto stableInstallation=bytes(installation),stableManifest=bytes(f.profile()/"manifest.json");
        const auto repeated=f.locator()->registerMailbox(selected.accountId,1,true);
        GG_REGISTRY_REVIEW_CHECK(repeated.accountId==selected.accountId&&repeated.profileId==selected.profileId);
        GG_REGISTRY_REVIEW_CHECK(bytes(installation)==stableInstallation&&bytes(f.profile()/"manifest.json")==stableManifest);
    }
}

inline void missingInstallationIsProtected() {
    for(const auto existing:{"empty","lock-only","removed-unbound","removed-bound"}) {
        Fixture f;const std::string kind=existing;
        gg::registry::io::Directory config(f.config,true,true);
        if(kind=="lock-only"){gg::registry::io::WriteLock lock(config);}
        if(kind=="removed-unbound") {
            config.write("installation.json",{{"format",1},{"installationId",gg::registry::newId()}},{});
            fs::remove(f.config/"installation.json");
        }
        QString token;int revision=0;
        if(kind=="removed-bound") {
            // Use a separate freshly-created X, since an unexplained pre-existing X is protected.
            fs::remove(f.config);auto initial=f.locator();const auto selected=initial->registerMailbox(local(*initial).token,0);
            token=selected.accountId;revision=1;fs::remove(f.config/"installation.json");
        }
        auto locator=f.locator();if(token.isEmpty())token=local(*locator).token;
        const auto before=tree(f.config);const auto manifestBefore=fs::exists(f.profile()/"manifest.json")?bytes(f.profile()/"manifest.json"):QByteArray();
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(token,revision,true);})==Code::Reconfirm);
        // A write.lock is allowed for the explicit attempt; no I or schema files may be invented.
        auto after=tree(f.config);auto expected=before;after.erase("write.lock");expected.erase("write.lock");
        GG_REGISTRY_REVIEW_CHECK(after==expected&&!fs::exists(f.config/"installation.json"));
        if(!manifestBefore.isEmpty())GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==manifestBefore);
        else GG_REGISTRY_REVIEW_CHECK(!fs::exists(f.profile()/"manifest.json"));
    }
}

inline void registrationWriteBoundaries() {
    // The first registration writes I, manifest, empty accounts, then binding.
    for(int file=0;file<4;++file)for(const auto boundary:{"before-write","before-file-sync","before-rename","after-rename","before-dir-sync"}) {
        Fixture f;int startedWrites=0;bool injected=false;
        auto locator=f.locator([&](const char* stage){
            if(std::string(stage)=="before-write")++startedWrites;
            if(!injected&&startedWrites==file+1&&std::string(stage)==boundary){injected=true;throw Error(Code::Interrupted);}
        });
        const auto code=rejected([&]{locator->registerMailbox(local(*locator).token,0);});
        const bool renamed=std::string(boundary)=="after-rename"||std::string(boundary)=="before-dir-sync";
        GG_REGISTRY_REVIEW_CHECK(injected&&startedWrites==file+1&&code==(renamed?Code::Uncertain:Code::Interrupted));
        const auto installation=f.config/"installation.json";
        const auto confirmedInstallation=fs::exists(installation)?bytes(installation):QByteArray();
        const bool hasManifest=fs::exists(f.profile()/"manifest.json");
        GG_REGISTRY_REVIEW_CHECK(hasManifest==(file>1||(file==1&&renamed)));
        QString accountId,profileId;QByteArray confirmedManifest;
        if(hasManifest){
            confirmedManifest=bytes(f.profile()/"manifest.json");const auto doc=manifest(f);
            accountId=doc["mailboxes"].toArray().first().toObject()["accountId"].toString();profileId=doc["profileId"].toString();
            const auto y=f.config/"profiles"/profileId.toStdString();
            GG_REGISTRY_REVIEW_CHECK(fs::exists(y/"accounts.json")== (file>2||(file==2&&renamed)));
            GG_REGISTRY_REVIEW_CHECK(fs::exists(y/"binding.json")== (file==3&&renamed));
        }
        auto restarted=f.locator();const auto selected=restarted->registerMailbox(hasManifest?accountId:local(*restarted).token,hasManifest?1:0,true);
        GG_REGISTRY_REVIEW_CHECK(selected.writable&&selected.registered&&restarted->view().revision==1&&manifest(f)["mailboxes"].toArray().size()==1);
        if(hasManifest)GG_REGISTRY_REVIEW_CHECK(selected.accountId==accountId&&selected.profileId==profileId&&bytes(f.profile()/"manifest.json")==confirmedManifest);
        if(!confirmedInstallation.isEmpty())GG_REGISTRY_REVIEW_CHECK(bytes(installation)==confirmedInstallation);
    }
}

inline void initialInstallationPublication() {
    for(const auto boundary:{"before-publish","after-publish","before-publish-sync"}) {
        Fixture f;bool injected=false;
        auto locator=f.locator([&](const char* stage){if(!injected&&std::string(stage)==boundary){injected=true;throw Error(Code::Interrupted);}});
        const auto code=rejected([&]{locator->registerMailbox(local(*locator).token,0);});
        const bool published=std::string(boundary)!="before-publish";
        GG_REGISTRY_REVIEW_CHECK(injected&&code==(published?Code::Uncertain:Code::Interrupted));
        GG_REGISTRY_REVIEW_CHECK(fs::exists(f.config)==published&&!fs::exists(f.profile()/"manifest.json"));
        const auto confirmed=published?bytes(f.config/"installation.json"):QByteArray();
        auto restarted=f.locator();const auto result=restarted->registerMailbox(local(*restarted).token,0,true);
        GG_REGISTRY_REVIEW_CHECK(result.writable&&restarted->view().revision==1&&manifest(f)["mailboxes"].toArray().size()==1);
        if(published)GG_REGISTRY_REVIEW_CHECK(bytes(f.config/"installation.json")==confirmed);
    }
}

inline void competingInstallationPublication() {
    Fixture f;bool competed=false;QByteArray competitor;
    const auto competingId=gg::registry::newId();
    auto locator=f.locator([&](const char* stage){if(!competed&&std::string(stage)=="before-publish") {
        competed=true;gg::registry::io::Directory config(f.config,true,true);
        config.write("installation.json",{{"format",1},{"installationId",competingId}},{});
        competitor=bytes(f.config/"installation.json");
    }});
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(local(*locator).token,0);})==Code::Conflict);
    GG_REGISTRY_REVIEW_CHECK(competed&&!competitor.isEmpty()&&bytes(f.config/"installation.json")==competitor);
    GG_REGISTRY_REVIEW_CHECK(!fs::exists(f.profile()/"manifest.json"));
    auto restarted=f.locator();const auto result=restarted->registerMailbox(local(*restarted).token,0,true);
    GG_REGISTRY_REVIEW_CHECK(result.writable&&restarted->view().revision==1&&manifest(f)["mailboxes"].toArray().size()==1);
    GG_REGISTRY_REVIEW_CHECK(bytes(f.config/"installation.json")==competitor);
    const auto y=f.config/"profiles"/result.profileId.toStdString();
    GG_REGISTRY_REVIEW_CHECK(gg::registry::strictObject(bytes(y/"accounts.json"))["installationId"]==competingId);
    GG_REGISTRY_REVIEW_CHECK(gg::registry::strictObject(bytes(y/"binding.json"))["installationId"]==competingId);
}

inline void sameNewCandidateIsConsumed() {
    Fixture f;auto locator=f.locator();const auto candidate=locator->newMailbox();
    const auto first=locator->registerMailbox(candidate.token,0);
    const auto stable=bytes(f.profile()/"manifest.json");const auto count=managedAreaCount(f);
    try{const auto again=locator->registerMailbox(candidate.token,1);GG_REGISTRY_REVIEW_CHECK(again.accountId==first.accountId);}
    catch(const Error& error){GG_REGISTRY_REVIEW_CHECK(error.code==Code::Conflict||error.code==Code::Reconfirm);}
    GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable&&locator->view().revision==1&&managedAreaCount(f)==count&&count==1);
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(candidate.token,0);})==Code::Conflict);
    const auto secondCandidate=locator->newMailbox();const auto second=locator->registerMailbox(secondCandidate.token,1);
    GG_REGISTRY_REVIEW_CHECK(first.accountId!=second.accountId&&locator->view().revision==2&&manifest(f)["mailboxes"].toArray().size()==2&&managedAreaCount(f)==2);
}

inline void candidateAfterManifestInterruption() {
    Fixture f;bool interrupted=false;
    auto locator=f.locator([&](const char* stage){if(!interrupted&&std::string(stage)=="after-manifest"){interrupted=true;throw Error(Code::Interrupted);}});
    const auto candidate=locator->newMailbox();GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(candidate.token,0);})==Code::Interrupted);
    const auto stable=bytes(f.profile()/"manifest.json");const auto object=manifest(f);
    const auto committedId=object["mailboxes"].toArray().first().toObject()["accountId"].toString();
    try{const auto repeated=locator->registerMailbox(candidate.token,1,true);GG_REGISTRY_REVIEW_CHECK(repeated.accountId==committedId);}
    catch(const Error& error){GG_REGISTRY_REVIEW_CHECK(error.code==Code::Conflict||error.code==Code::Reconfirm);}
    GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable&&manifest(f)["mailboxes"].toArray().size()==1&&locator->view().revision==1);
    const auto recovered=locator->registerMailbox(committedId,1,true);
    GG_REGISTRY_REVIEW_CHECK(recovered.writable&&recovered.accountId==committedId&&managedAreaCount(f)==1);
    try{const auto repeated=locator->registerMailbox(candidate.token,1,true);GG_REGISTRY_REVIEW_CHECK(repeated.accountId==committedId);}
    catch(const Error& error){GG_REGISTRY_REVIEW_CHECK(error.code==Code::Conflict||error.code==Code::Reconfirm);}
    GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable&&locator->view().revision==1&&managedAreaCount(f)==1);
}

inline void candidateBeforeManifestCanRetry() {
    Fixture f;auto initial=f.locator();initial->registerMailbox(local(*initial).token,0);
    bool interrupted=false;auto locator=f.locator([&](const char* stage){if(!interrupted&&std::string(stage)=="before-rename"){interrupted=true;throw Error(Code::Interrupted);}});
    const auto candidate=locator->newMailbox();const auto stable=bytes(f.profile()/"manifest.json");
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(candidate.token,1);})==Code::Interrupted);
    GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable&&locator->view().revision==1);
    const auto result=locator->registerMailbox(candidate.token,1);
    GG_REGISTRY_REVIEW_CHECK(result.managed()&&result.writable&&locator->view().revision==2&&manifest(f)["mailboxes"].toArray().size()==2&&managedAreaCount(f)==1);
}

inline void sameCandidateConcurrentRegistration() {
    Fixture f;auto locator=f.locator();const auto candidate=locator->newMailbox();
    std::promise<void> release;const auto gate=release.get_future().share();
    auto attempt=[&]{gate.wait();try{return std::pair<int,QString>{0,locator->registerMailbox(candidate.token,0).accountId};}
        catch(const Error& error){return std::pair<int,QString>{int(error.code)+1,{}};}};
    auto first=std::async(std::launch::async,attempt),second=std::async(std::launch::async,attempt);
    release.set_value();const auto a=first.get(),b=second.get();
    GG_REGISTRY_REVIEW_CHECK((a.first==0&&b.first==int(Code::Conflict)+1)||(b.first==0&&a.first==int(Code::Conflict)+1));
    const auto confirmed=a.first==0?a.second:b.second;const auto stable=bytes(f.profile()/"manifest.json");
    GG_REGISTRY_REVIEW_CHECK(locator->view().revision==1&&manifest(f)["mailboxes"].toArray().size()==1&&managedAreaCount(f)==1);
    try{const auto repeated=locator->registerMailbox(candidate.token,1);GG_REGISTRY_REVIEW_CHECK(repeated.accountId==confirmed);}
    catch(const Error& error){GG_REGISTRY_REVIEW_CHECK(error.code==Code::Conflict||error.code==Code::Reconfirm);}
    GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable&&managedAreaCount(f)==1);
}

inline void unassignedDraftResolution() {
    Fixture f;auto locator=f.locator();const auto unresolved=local(*locator),unresolvedManaged=locator->newMailbox();
    GG_REGISTRY_REVIEW_CHECK(unresolved.accountId.isEmpty()&&unresolved.drafts.empty());
    GG_REGISTRY_REVIEW_CHECK(unresolvedManaged.accountId.isEmpty()&&unresolvedManaged.drafts.empty());
    GG_REGISTRY_REVIEW_CHECK(!fs::exists(f.root/".ggmail")&&!fs::exists(f.config));
}
inline void legacyAndManagedDraftResolution() {
    Fixture f;auto locator=f.locator();const auto unresolved=local(*locator),unresolvedManaged=locator->newMailbox();
    const auto legacy=locator->registerMailbox(unresolved.token,0);
    const auto key=gg::hash(QByteArray("Local")).toStdString();
    GG_REGISTRY_REVIEW_CHECK(legacy.base==f.profile()/"accounts"/key&&legacy.owner=="Local");
    GG_REGISTRY_REVIEW_CHECK(legacy.drafts==f.profile()/"accounts"/legacy.accountId.toStdString()/"drafts");
    const auto managed=locator->registerMailbox(unresolvedManaged.token,1);
    GG_REGISTRY_REVIEW_CHECK(managed.base==f.profile()/"accounts"/managed.accountId.toStdString()&&managed.owner==managed.accountId&&managed.drafts==managed.base/"drafts");
    auto restarted=f.locator();const auto legacyAgain=restarted->resolve(legacy.account),managedAgain=restarted->resolve(managed.account);
    GG_REGISTRY_REVIEW_CHECK(legacyAgain.base==legacy.base&&legacyAgain.drafts==legacy.drafts&&legacyAgain.owner==legacy.owner);
    GG_REGISTRY_REVIEW_CHECK(managedAgain.base==managed.base&&managedAgain.drafts==managed.drafts&&managedAgain.owner==managed.owner);
}

inline void run(const std::string& name) {
    try {
        if(name=="isolatedInvalidCandidate")isolatedInvalidCandidate();
        else if(name=="isolatedChangedLegacy")isolatedChangedLegacy();
        else if(name=="initialInstallationBoundaries")initialInstallationBoundaries();
        else if(name.starts_with("initialInstallationBoundary/"))initialInstallationBoundaries(name.substr(std::string("initialInstallationBoundary/").size()));
        else if(name=="missingInstallationIsProtected")missingInstallationIsProtected();
        else if(name=="registrationWriteBoundaries")registrationWriteBoundaries();
        else if(name=="initialInstallationPublication")initialInstallationPublication();
        else if(name=="competingInstallationPublication")competingInstallationPublication();
        else if(name=="sameNewCandidateIsConsumed")sameNewCandidateIsConsumed();
        else if(name=="candidateAfterManifestInterruption")candidateAfterManifestInterruption();
        else if(name=="candidateBeforeManifestCanRetry")candidateBeforeManifestCanRetry();
        else if(name=="sameCandidateConcurrentRegistration")sameCandidateConcurrentRegistration();
        else if(name=="legacyAndManagedDraftResolution")legacyAndManagedDraftResolution();
        else if(name=="unassignedDraftResolution")unassignedDraftResolution();
        else throw std::runtime_error("unknown registry review case");
    }catch(const Error& error){std::cerr<<"registry review "<<name<<" error category "<<int(error.code)<<'\n';throw;}
    catch(const InvariantFailure& error){std::cerr<<"registry review "<<name<<" "<<error.what()<<'\n';throw;}
    catch(const std::exception&){std::cerr<<"registry review "<<name<<" non-registry exception\n";throw;}
}
inline void runAll() {
    for(const auto* name:{"isolatedInvalidCandidate","isolatedChangedLegacy","initialInstallationBoundaries","missingInstallationIsProtected","registrationWriteBoundaries","initialInstallationPublication","competingInstallationPublication","sameNewCandidateIsConsumed","candidateAfterManifestInterruption","candidateBeforeManifestCanRetry","sameCandidateConcurrentRegistration","unassignedDraftResolution","legacyAndManagedDraftResolution"})run(name);
}
#undef GG_REGISTRY_REVIEW_CHECK
}
