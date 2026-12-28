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
#include <fcntl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

// Regression cases for work 003 account-registry reviews. All paths are synthetic.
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

inline void isolatedChangedLegacy(const std::string& only={}) {
    for(bool inside:{false,true})for(bool recreated:{false,true}) {
        const std::string condition=std::string(inside?"inside":"outside")+"/"+(recreated?"recreated":"absent");
        if(!only.empty()&&only!=condition)continue;
        Fixture f;auto locator=f.locator();const auto legacy=locator->registerMailbox(local(*locator).token,0);
        const auto managed=locator->registerMailbox(locator->newMailbox().token,1);
        {gg::Account original(legacy.account,locator);mail::Message message;message.body="Synthetic retained original";
            const auto saved=original.createDraft(message);GG_REGISTRY_REVIEW_CHECK(mail::readDraft(saved).body==message.body);
            {std::ofstream stream(legacy.account/"受信/synthetic.txt",std::ios::binary);
                stream<<"\f! r:1\r\nFrom: synthetic@example.invalid\r\nSubject: Synthetic\r\n\r\nProtected original\r\n";GG_REGISTRY_REVIEW_CHECK(bool(stream));}
            original.createFolder("受信/Target");
            auto parsed=gg::parse("Synthetic\n\t\"From:\" が \"synthetic@example.invalid\" を含む\n\t→ \"Target\"に移動する\n",original.folders().keys());
            GG_REGISTRY_REVIEW_CHECK(parsed.error.isEmpty()&&parsed.rules.size()==1);
            auto book=original.book();book["rules"]=parsed.rules;original.save(book);
            gg::Job job;auto preview=original.trial({"受信"},original.book(),job);GG_REGISTRY_REVIEW_CHECK(preview.changed==1);
            GG_REGISTRY_REVIEW_CHECK(original.apply(preview,job).committed==1&&original.undo()==1);
        }
        const auto bindingPath=f.config/"profiles"/managed.profileId.toStdString()/"binding.json";
        const auto binding=bytes(bindingPath),originalManifest=bytes(f.profile()/"manifest.json");
        const auto originalKey=tree(legacy.base);const auto held=(inside?f.root:f.parent)/"retained";
        fs::rename(f.root/"Local",held);if(recreated)fs::create_directories(f.root/"Local/受信");
        const auto oldBefore=tree(held),replacementBefore=tree(f.root/"Local");
        // Repeated reads and newly constructed locators must make the same isolation decision.
        for(int reload=0;reload<4;++reload) {
            if(reload>=2)locator=f.locator();
            const auto boxes=locator->list();
            const auto resolved=locator->resolve(managed.account);
            GG_REGISTRY_REVIEW_CHECK(resolved.writable&&!resolved.needsReview);
            const auto changed=locator->resolve(legacy.account);
            GG_REGISTRY_REVIEW_CHECK(changed.registered&&changed.needsReview&&!changed.writable);
            GG_REGISTRY_REVIEW_CHECK(boxes.size()==std::size_t(inside?3:2));
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{gg::Account abnormal(legacy.account,locator);mail::Message message;message.body="Synthetic denied";abnormal.createDraft(message);})==Code::Reconfirm);
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{gg::Account abnormal(legacy.account,locator);abnormal.save(abnormal.book());})==Code::Reconfirm);
            if(inside) {
                const auto retained=locator->resolve(held);
                std::optional<Code> failure;bool accepted=false;
                try{gg::Account abnormal(held,locator);mail::Message message;message.body="Synthetic denied retained";const auto saved=abnormal.createDraft(message);GG_REGISTRY_REVIEW_CHECK(mail::readDraft(saved).body==message.body);accepted=true;}
                catch(const Error& error){failure=error.code;}
                if(accepted||retained.writable||!retained.needsReview)
                    std::cerr<<"R2 synthetic renamed candidate writable="<<retained.writable<<" saves="<<int(accepted)<<'\n';
                GG_REGISTRY_REVIEW_CHECK(!accepted&&failure==Code::Reconfirm);
                GG_REGISTRY_REVIEW_CHECK(!retained.registered&&retained.needsReview&&!retained.writable);
                GG_REGISTRY_REVIEW_CHECK(rejected([&]{gg::Account abnormal(held,locator);abnormal.save(abnormal.book());})==Code::Reconfirm);
                const auto code=rejected([&]{locator->registerMailbox(retained.token,2,true);});
                GG_REGISTRY_REVIEW_CHECK(code==Code::Reconfirm||code==Code::Permission);
            }
            gg::Account normal(managed.account,locator);mail::Message message;message.body="Synthetic managed draft";
            const auto draft=normal.createDraft(message);GG_REGISTRY_REVIEW_CHECK(draft.parent_path()==managed.drafts&&mail::readDraft(draft).body==message.body);
            normal.save(normal.book());GG_REGISTRY_REVIEW_CHECK(normal.book()["owner"]==managed.accountId);
            GG_REGISTRY_REVIEW_CHECK(tree(held)==oldBefore&&tree(f.root/"Local")==replacementBefore&&tree(legacy.base)==originalKey);
            GG_REGISTRY_REVIEW_CHECK(bytes(bindingPath)==binding&&bytes(f.profile()/"manifest.json")==originalManifest);
        }
    }
}

inline void interruptedLegacyRecoveryTarget(const std::string& only={}) {
    for(const auto route:{"account","candidate"}) {
        if(!only.empty()&&only!=route)continue;
        Fixture f;bool interrupted=false,exchange=false,exchanged=false;const auto held=f.parent/"retained";
        {std::ofstream stream(f.root/"Local/受信/synthetic.txt",std::ios::binary);
            stream<<"\f! r:1\r\nSubject: Synthetic recovery\r\n\r\nProtected original\r\n";GG_REGISTRY_REVIEW_CHECK(bool(stream));}
        auto locator=f.locator([&](const char* stage){
            if(!interrupted&&std::string(stage)=="after-manifest"){interrupted=true;throw Error(Code::Interrupted);}
            if(exchange&&!exchanged&&std::string(stage)=="before-lock"){
                fs::rename(f.root/"Local",held);fs::create_directories(f.root/"Local/受信");exchanged=true;
            }
        });
        const auto candidate=local(*locator);const auto original=tree(f.root/"Local");
        const auto originalIdentity=gg::registry::io::Directory(f.root/"Local").identity();
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(candidate.token,0);})==Code::Interrupted);
        const auto originalManifest=bytes(f.profile()/"manifest.json"),installation=bytes(f.config/"installation.json");
        const auto doc=manifest(f);const auto accountId=doc["mailboxes"].toArray().first().toObject()["accountId"].toString();
        const auto profileId=doc["profileId"].toString();const auto y=f.config/"profiles"/profileId.toStdString();
        const auto target=std::string(route)=="account"?accountId:candidate.token;
        const auto confirmation=locator->confirmMailbox(target,1);exchange=true;
        std::optional<Code> failure;bool accepted=false;
        try{locator->registerMailbox(confirmation);accepted=true;}catch(const Error& error){failure=error.code;}
        bool wrongEntity=false;
        if(fs::exists(y/"binding.json")) {
            const auto binding=gg::registry::strictObject(bytes(y/"binding.json"));
            const auto entry=binding["legacy"].toArray().first().toObject();
            const gg::registry::Identity bound{entry["device"].toString(),entry["inode"].toString()};
            wrongEntity=bound==gg::registry::io::Directory(f.root/"Local").identity()&&bound!=originalIdentity;
        }
        if(accepted||fs::exists(y/"binding.json"))
            std::cerr<<"R3 synthetic recovery accepted="<<int(accepted)<<" exchanged entity binding="<<int(wrongEntity)<<'\n';
        GG_REGISTRY_REVIEW_CHECK(!accepted&&failure==Code::Reconfirm);
        GG_REGISTRY_REVIEW_CHECK(exchanged&&tree(held)==original&&tree(f.root/"Local").size()==1);
        GG_REGISTRY_REVIEW_CHECK(!fs::exists(y/"binding.json")&&!fs::exists(y/"accounts.json"));
        GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==originalManifest&&bytes(f.config/"installation.json")==installation);
        // Explicitly reconfirming the original entity recovers the same P and A, without another row.
        exchange=false;fs::remove_all(f.root/"Local");fs::rename(held,f.root/"Local");
        const auto restored=locator->registerMailbox(locator->confirmMailbox(target,1));
        GG_REGISTRY_REVIEW_CHECK(restored.writable&&restored.accountId==accountId&&restored.profileId==profileId);
        GG_REGISTRY_REVIEW_CHECK(locator->view().revision==1&&manifest(f)["mailboxes"].toArray().size()==1);
        GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==originalManifest&&bytes(f.config/"installation.json")==installation);
        auto restarted=f.locator();const auto repeated=restarted->registerMailbox(accountId,1,true);
        GG_REGISTRY_REVIEW_CHECK(repeated.writable&&repeated.accountId==accountId&&repeated.profileId==profileId);
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{restarted->registerMailbox(accountId,0,true);})==Code::Conflict);
    }
}

inline void recoveryConfirmationSnapshot() {
    int scenarios=0,wrongBindings=0;std::map<std::string,int> perTiming;
    for(const auto route:{"account","restarted-account","candidate"})for(const auto timing:{"before-call","before-lock","after-lock"}){
        Fixture f;bool interrupted=false,armed=false,exchanged=false;const auto held=f.parent/"retained";
        auto hook=[&](const char* stage){
            if(!interrupted&&std::string(stage)=="after-manifest"){interrupted=true;throw Error(Code::Interrupted);}
            if(armed&&!exchanged&&std::string(stage)==timing){fs::rename(f.root/"Local",held);fs::create_directories(f.root/"Local/受信");exchanged=true;}
        };
        auto locator=f.locator(hook);
        {gg::Account original(f.root/"Local",locator);original.save(original.book());}
        const auto candidate=local(*locator);const auto oldKey=tree(f.profile()/"accounts"/gg::hash(QByteArray("Local")).toStdString());
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(candidate.token,0);})==Code::Interrupted);
        const auto doc=manifest(f);const auto a=doc["mailboxes"].toArray().first().toObject()["accountId"].toString();
        const auto p=doc["profileId"].toString();const auto y=f.config/"profiles"/p.toStdString();
        if(std::string(route)=="restarted-account")locator=f.locator(hook);
        const auto selected=locator->resolve(f.root/"Local");
        GG_REGISTRY_REVIEW_CHECK(selected.accountId==a&&selected.needsReview);
        const auto token=std::string(route)=="candidate"?candidate.token:a;
        const auto confirmation=locator->confirmMailbox(token,1);
        const auto stable=bytes(f.profile()/"manifest.json"),installation=bytes(f.config/"installation.json");
        armed=true;
        if(std::string(timing)=="before-call"){fs::rename(f.root/"Local",held);fs::create_directories(f.root/"Local/受信");exchanged=true;locator->list();}
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(confirmation);})==Code::Reconfirm);
        wrongBindings+=fs::exists(y/"binding.json");
        GG_REGISTRY_REVIEW_CHECK(exchanged&&!fs::exists(y/"binding.json")&&!fs::exists(y/"accounts.json"));
        GG_REGISTRY_REVIEW_CHECK(tree(f.profile()/"accounts"/gg::hash(QByteArray("Local")).toStdString())==oldKey);
        GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable&&bytes(f.config/"installation.json")==installation&&managedAreaCount(f)==0);
        // Reading the replacement afresh cannot renew evidence from the old confirmation.
        locator->list();GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(confirmation);})==Code::Reconfirm);
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(a,1,true);})==Code::Reconfirm);
        armed=false;fs::remove_all(f.root/"Local");fs::rename(held,f.root/"Local");
        const auto recovered=locator->registerMailbox(locator->confirmMailbox(a,1));
        GG_REGISTRY_REVIEW_CHECK(recovered.writable&&recovered.profileId==p&&recovered.accountId==a);
        GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable&&bytes(f.config/"installation.json")==installation&&manifest(f)["mailboxes"].toArray().size()==1);
        ++scenarios;++perTiming[timing];
    }
    // A value from another target/root is not an authority for this profile.
    Fixture left,right;bool paused=false;auto a=left.locator([&](const char* s){if(!paused&&std::string(s)=="after-manifest"){paused=true;throw Error(Code::Interrupted);}});
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{a->registerMailbox(local(*a).token,0);})==Code::Interrupted);
    const auto selected=manifest(left)["mailboxes"].toArray().first().toObject()["accountId"].toString();
    const auto evidence=a->confirmMailbox(selected,1);auto b=right.locator();
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{b->registerMailbox(evidence);})==Code::Conflict);
    GG_REGISTRY_REVIEW_CHECK(!fs::exists(right.profile()/"manifest.json")&&!fs::exists(right.config));
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{a->confirmMailbox(selected,0);})==Code::Conflict);
    const auto recovered=a->registerMailbox(evidence);const auto second=a->registerMailbox(a->newMailbox().token,1);
    const auto stable=bytes(left.profile()/"manifest.json");
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{a->registerMailbox(evidence);})==Code::Conflict);
    GG_REGISTRY_REVIEW_CHECK(second.accountId!=recovered.accountId&&bytes(left.profile()/"manifest.json")==stable);
    std::cout<<"review03-2 exchange-cases="<<scenarios<<" wrongBinding="<<wrongBindings
        <<" before-call="<<perTiming["before-call"]<<"/0 before-lock="<<perTiming["before-lock"]<<"/0 after-lock="<<perTiming["after-lock"]<<"/0 stale/wrong-target=denied\n";
}

inline void recoveryConfigurationSnapshot() {
    int cases=0,wrongBindings=0;
    for(bool replaceDirectory:{false,true})for(const auto boundary:{"before-call","before-lock","after-lock","writing-accounts"}){
        Fixture f;bool interrupted=false,armed=false,changed=false;
        const auto retained=f.parent/"retained-config",copy=f.parent/"copied-config";
        Tree injectedOriginal,injectedReplacement;QByteArray installation;
        auto inject=[&]{
            if(replaceDirectory){
                fs::copy(f.config,copy,fs::copy_options::recursive);fs::rename(f.config,retained);fs::rename(copy,f.config);
                injectedOriginal=tree(retained);
            }else{
                const auto data=QJsonDocument(QJsonObject{{"format",1},{"installationId",gg::registry::newId()}}).toJson();
                std::ofstream file(f.config/"installation.json",std::ios::binary);file.write(data.constData(),data.size());file.close();GG_REGISTRY_REVIEW_CHECK(bool(file));
            }
            changed=true;injectedReplacement=tree(f.config);
        };
        auto locator=f.locator([&](const char* stage){
            if(!interrupted&&std::string(stage)=="after-manifest"){interrupted=true;throw Error(Code::Interrupted);}
            if(armed&&!changed&&std::string(stage)==boundary)inject();
        });
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(local(*locator).token,0);})==Code::Interrupted);
        const auto doc=manifest(f);const auto a=doc["mailboxes"].toArray().first().toObject()["accountId"].toString(),p=doc["profileId"].toString();
        const auto evidence=locator->confirmMailbox(a,1);installation=bytes(f.config/"installation.json");const auto stable=bytes(f.profile()/"manifest.json");
        armed=true;if(std::string(boundary)=="before-call")inject();
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(evidence);})==Code::Reconfirm);
        wrongBindings+=fs::exists(f.config/"profiles"/p.toStdString()/"binding.json");
        GG_REGISTRY_REVIEW_CHECK(changed&&!fs::exists(f.config/"profiles"/p.toStdString()/"accounts.json")&&!fs::exists(f.config/"profiles"/p.toStdString()/"binding.json"));
        GG_REGISTRY_REVIEW_CHECK(tree(f.config)==injectedReplacement&&bytes(f.profile()/"manifest.json")==stable);
        if(replaceDirectory){
            GG_REGISTRY_REVIEW_CHECK(tree(retained)==injectedOriginal&&!fs::exists(retained/"profiles"/p.toStdString()/"binding.json"));
            fs::remove_all(f.config);fs::rename(retained,f.config);
        }else{
            std::ofstream file(f.config/"installation.json",std::ios::binary);file.write(installation.constData(),installation.size());file.close();GG_REGISTRY_REVIEW_CHECK(bool(file));
        }
        armed=false;const auto recovered=locator->registerMailbox(locator->confirmMailbox(a,1));
        GG_REGISTRY_REVIEW_CHECK(recovered.writable&&recovered.accountId==a&&recovered.profileId==p&&bytes(f.config/"installation.json")==installation&&bytes(f.profile()/"manifest.json")==stable);
        ++cases;
    }
    std::cout<<"review03-2 config-or-I-exchanges="<<cases<<" wrongBinding="<<wrongBindings<<" before-call/before-lock/after-lock/commit=2/2/2/2\n";
}

inline void renamedCandidateTokens() {
    int conditions=0;
    for(const auto scenario:{"rename","recreate-old","rename-back","same-name-replacement"}){
        Fixture f;auto locator=f.locator();const auto original=local(*locator);
        GG_REGISTRY_REVIEW_CHECK(local(*locator).token==original.token);
        const auto originalTree=tree(f.root/"Local");const auto retained=f.root/"Retained";
        fs::rename(f.root/"Local",retained);
        auto named=[&](const std::string& name){for(const auto& m:locator->list())if(m.legacyName==std::optional<std::string>(name))return m;throw InvariantFailure(__LINE__);};
        if(std::string(scenario)=="recreate-old")fs::create_directories(f.root/"Local/受信");
        if(std::string(scenario)=="same-name-replacement"){
            fs::rename(retained,f.parent/"retained");fs::create_directories(f.root/"Local/受信");
        }
        Mailbox chosen;
        if(std::string(scenario)=="same-name-replacement")chosen=named("Local");
        else {
            const auto renamed=named("Retained");GG_REGISTRY_REVIEW_CHECK(renamed.token!=original.token&&named("Retained").token==renamed.token);
            if(std::string(scenario)=="rename-back"){
                fs::rename(retained,f.root/"Local");chosen=named("Local");
                const auto oldCode=rejected([&]{locator->registerMailbox(renamed.token,0);});GG_REGISTRY_REVIEW_CHECK(oldCode==Code::Conflict||oldCode==Code::Reconfirm);
            }else chosen=renamed;
        }
        GG_REGISTRY_REVIEW_CHECK(chosen.token!=original.token&&chosen.writable&&!chosen.needsReview);
        const auto oldCode=rejected([&]{locator->registerMailbox(original.token,0);});GG_REGISTRY_REVIEW_CHECK(oldCode==Code::Conflict||oldCode==Code::Reconfirm);
        const auto registered=locator->registerMailbox(chosen.token,0);
        GG_REGISTRY_REVIEW_CHECK(registered.writable&&registered.legacyName==chosen.legacyName&&registered.base==f.profile()/"accounts"/gg::hash(QByteArray::fromStdString(*chosen.legacyName)).toStdString());
        GG_REGISTRY_REVIEW_CHECK(locator->view().revision==1&&manifest(f)["mailboxes"].toArray().size()==1);
        const auto stable=bytes(f.profile()/"manifest.json");
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(chosen.token,0);})==Code::Conflict);
        const auto repeated=locator->registerMailbox(chosen.token,1);
        GG_REGISTRY_REVIEW_CHECK(repeated.accountId==registered.accountId&&bytes(f.profile()/"manifest.json")==stable);
        const auto proof=locator->confirmMailbox(registered.accountId,1);
        // Observation of a registered rename preserves quarantine, including a
        // confirmation captured before the rename (combined findings 8 and 2).
        const auto held=f.parent/"registered-held";fs::rename(registered.account,held);fs::create_directories(registered.account/"受信");locator->list();
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(proof);})==Code::Reconfirm);
        GG_REGISTRY_REVIEW_CHECK(locator->resolve(registered.account).needsReview);
        if(std::string(scenario)!="same-name-replacement")GG_REGISTRY_REVIEW_CHECK(tree(held)==originalTree);
        else GG_REGISTRY_REVIEW_CHECK(tree(f.parent/"retained")==originalTree);
        GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable);++conditions;
    }
    Fixture pending;bool stopped=false;auto reserved=pending.locator([&](const char* stage){
        if(!stopped&&std::string(stage)=="after-manifest"){stopped=true;throw Error(Code::Interrupted);}});
    const auto original=local(*reserved);GG_REGISTRY_REVIEW_CHECK(rejected([&]{reserved->registerMailbox(original.token,0);})==Code::Interrupted);
    const auto doc=manifest(pending);const auto a=doc["mailboxes"].toArray().first().toObject()["accountId"].toString();
    const auto p=doc["profileId"].toString();const auto evidence=reserved->confirmMailbox(a,1);
    const auto manifestBefore=bytes(pending.profile()/"manifest.json"),installation=bytes(pending.config/"installation.json");
    fs::rename(pending.root/"Local",pending.root/"Retained");fs::create_directories(pending.root/"Local/受信");
    Mailbox renamed;for(const auto& m:reserved->list())if(m.legacyName==std::optional<std::string>("Retained"))renamed=m;
    GG_REGISTRY_REVIEW_CHECK(renamed.token!=original.token&&renamed.needsReview&&!renamed.writable);
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{reserved->registerMailbox(original.token,1);})==Code::Conflict);
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{reserved->registerMailbox(renamed.token,1);})==Code::Reconfirm);
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{reserved->registerMailbox(evidence);})==Code::Reconfirm);
    GG_REGISTRY_REVIEW_CHECK(!fs::exists(pending.profile()/"accounts"/gg::hash(QByteArray("Retained")).toStdString()));
    GG_REGISTRY_REVIEW_CHECK(!fs::exists(pending.config/"profiles"/p.toStdString()/"binding.json"));
    fs::remove_all(pending.root/"Local");fs::rename(pending.root/"Retained",pending.root/"Local");
    const auto recovered=reserved->registerMailbox(reserved->confirmMailbox(a,1));
    GG_REGISTRY_REVIEW_CHECK(recovered.accountId==a&&recovered.profileId==p&&recovered.writable);
    GG_REGISTRY_REVIEW_CHECK(bytes(pending.profile()/"manifest.json")==manifestBefore&&bytes(pending.config/"installation.json")==installation);
    Fixture concurrent;auto locator=concurrent.locator();const auto old=local(*locator);
    fs::rename(concurrent.root/"Local",concurrent.root/"Retained");const auto candidate=locator->list().front();
    GG_REGISTRY_REVIEW_CHECK(candidate.token!=old.token);
    std::promise<void> release;const auto gate=release.get_future().share();
    auto attempt=[&]{gate.wait();try{return std::pair<int,QString>{0,locator->registerMailbox(candidate.token,0).accountId};}
        catch(const Error& e){return std::pair<int,QString>{int(e.code)+1,{}};}};
    auto first=std::async(std::launch::async,attempt),second=std::async(std::launch::async,attempt);release.set_value();
    const auto one=first.get(),two=second.get();
    GG_REGISTRY_REVIEW_CHECK((one.first==0&&two.first==int(Code::Conflict)+1)||(two.first==0&&one.first==int(Code::Conflict)+1));
    const auto concurrentId=one.first==0?one.second:two.second;const auto stable=bytes(concurrent.profile()/"manifest.json");
    GG_REGISTRY_REVIEW_CHECK(locator->registerMailbox(candidate.token,1).accountId==concurrentId&&manifest(concurrent)["mailboxes"].toArray().size()==1);
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(old.token,1);})==Code::Conflict&&bytes(concurrent.profile()/"manifest.json")==stable);
    std::cout<<"review03-8 rename-cases="<<conditions<<" parallel=1 reserved-interruption=1 newToken=registered oldToken=denied duplicateA=0\n";
}

inline fs::path installationStaging(const Fixture& f) {
    fs::path selected;
    for(const auto& entry:fs::directory_iterator(f.config.parent_path()))
        if(entry.path().filename().native().starts_with(".gg-mail.init-")){
            GG_REGISTRY_REVIEW_CHECK(selected.empty());selected=entry.path();
        }
    GG_REGISTRY_REVIEW_CHECK(!selected.empty());return selected;
}
inline void installationPublicationIdentity(const std::string& only={}) {
    for(const auto stage:{"after-rename","before-publish","after-publish","before-publish-sync","writing-manifest"})
        for(bool replaceDirectory:{false,true}) {
        const std::string condition=std::string(stage)+"/"+(replaceDirectory?"directory":"installation");
        if(!only.empty()&&only!=condition)continue;
        Fixture f;bool injected=false;QByteArray issuedInstallation,foreignInstallation;Tree preserved;
        const bool published=std::string(stage)=="after-publish"||std::string(stage)=="before-publish-sync"||std::string(stage)=="writing-manifest";
        const auto held=f.parent/"retained-initialization";fs::path changed;
        auto locator=f.locator([&](const char* point){if(!injected&&std::string(point)==stage){
            injected=true;changed=published?f.config:installationStaging(f);
            issuedInstallation=bytes(changed/"installation.json");
            if(replaceDirectory){preserved=tree(changed);fs::rename(changed,held);}
            gg::registry::io::Directory replacement(changed,replaceDirectory,true);
            const auto previous=replacement.read("installation.json");
            replacement.write("installation.json",{{"format",1},{"installationId",gg::registry::newId()}},previous);
            foreignInstallation=bytes(changed/"installation.json");
            GG_REGISTRY_REVIEW_CHECK(foreignInstallation!=issuedInstallation);
        }});
        std::optional<Code> failure;bool accepted=false;
        try{locator->registerMailbox(local(*locator).token,0);accepted=true;}catch(const Error& error){failure=error.code;}
        int foreignCommitted=0;
        if(fs::exists(f.profile()/"manifest.json")) {
            const auto y=f.config/"profiles"/manifest(f)["profileId"].toString().toStdString();
            const QJsonValue foreignId=gg::registry::strictObject(foreignInstallation)["installationId"];
            for(const auto name:{"accounts.json","binding.json"})if(fs::exists(y/name))
                foreignCommitted+=gg::registry::strictObject(bytes(y/name))["installationId"]==foreignId;
        }
        if(accepted||foreignCommitted||fs::exists(f.profile()/"manifest.json"))
            std::cerr<<"R4 synthetic initialization accepted="<<int(accepted)<<" category="<<(failure?int(*failure):-1)
                <<" manifest="<<int(fs::exists(f.profile()/"manifest.json"))<<" foreign schema files="<<foreignCommitted<<'\n';
        GG_REGISTRY_REVIEW_CHECK(!accepted&&failure.has_value()&&foreignCommitted==0);
        const auto code=*failure;
        GG_REGISTRY_REVIEW_CHECK(injected&&!issuedInstallation.isEmpty()&&!foreignInstallation.isEmpty());
        if(published)GG_REGISTRY_REVIEW_CHECK(code==Code::Uncertain);
        else if(std::string(stage)=="after-rename")
            GG_REGISTRY_REVIEW_CHECK(code==Code::Uncertain||code==Code::Reconfirm||code==Code::Conflict);
        else GG_REGISTRY_REVIEW_CHECK(code==Code::Reconfirm||code==Code::Conflict);
        GG_REGISTRY_REVIEW_CHECK(!fs::exists(f.profile()/"manifest.json")&&!fs::exists(f.config/"profiles"));
        if(published)GG_REGISTRY_REVIEW_CHECK(bytes(f.config/"installation.json")==foreignInstallation);
        else GG_REGISTRY_REVIEW_CHECK(!fs::exists(f.config)&&bytes(changed/"installation.json")==foreignInstallation);
        if(replaceDirectory)GG_REGISTRY_REVIEW_CHECK(tree(held)==preserved&&bytes(held/"installation.json")==issuedInstallation);
    }
}

inline void installationParentSyncFailure() {
    Fixture f;bool injected=false;QByteArray installation;
    auto locator=f.locator([&](const char* point){
        if(std::string(point)=="after-publish")installation=bytes(f.config/"installation.json");
        if(!injected&&std::string(point)=="before-publish-sync"){injected=true;throw Error(Code::Io);}
    });
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(local(*locator).token,0);})==Code::Uncertain);
    GG_REGISTRY_REVIEW_CHECK(injected&&!installation.isEmpty()&&!fs::exists(f.profile()/"manifest.json"));
    GG_REGISTRY_REVIEW_CHECK(bytes(f.config/"installation.json")==installation);
    auto restarted=f.locator();const auto selected=restarted->registerMailbox(local(*restarted).token,0,true);
    GG_REGISTRY_REVIEW_CHECK(selected.writable&&selected.registered&&bytes(f.config/"installation.json")==installation);
}

inline void transientDescriptorExhaustion() {
    struct rlimit parentBefore{};GG_REGISTRY_REVIEW_CHECK(!::getrlimit(RLIMIT_NOFILE,&parentBefore));
    std::cout.flush();std::cerr.flush();
    const auto child=::fork();GG_REGISTRY_REVIEW_CHECK(child>=0);
    if(!child) {
        try {
            {
            struct rlimit effective{};GG_REGISTRY_REVIEW_CHECK(!::getrlimit(RLIMIT_NOFILE,&effective)&&effective.rlim_max>=64);
            effective.rlim_cur=64;GG_REGISTRY_REVIEW_CHECK(!::setrlimit(RLIMIT_NOFILE,&effective));
            GG_REGISTRY_REVIEW_CHECK(!::getrlimit(RLIMIT_NOFILE,&effective)&&effective.rlim_cur==64);
            Fixture f;auto locator=f.locator();const auto selected=local(*locator);
            GG_REGISTRY_REVIEW_CHECK(selected.writable&&!selected.needsReview);
            struct Exhaustion {
                std::vector<int> descriptors;
                ~Exhaustion(){release();}
                void release(){for(int fd:descriptors)::close(fd);descriptors.clear();}
            } exhausted;
            for(;;){const auto fd=::open("/dev/null",O_RDONLY|O_CLOEXEC);if(fd<0)break;exhausted.descriptors.push_back(fd);}
            GG_REGISTRY_REVIEW_CHECK(errno==EMFILE&&!exhausted.descriptors.empty());
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{gg::registry::io::Directory directory(f.root);})==Code::Resource);
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->list();})==Code::Resource);
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->view();})==Code::Resource);
            exhausted.release();const auto current=local(*locator);
            GG_REGISTRY_REVIEW_CHECK(current.token==selected.token&&current.writable&&!current.needsReview);
            gg::Account normal(current.account,locator);mail::Message message;message.body="Synthetic resource recovery";
            const auto saved=normal.createDraft(message);GG_REGISTRY_REVIEW_CHECK(mail::readDraft(saved).body==message.body);
            }
            std::cout<<"PASS synthetic descriptor exhaustion: effective=64, transient Resource, recovered save=1\n"<<std::flush;
            ::_exit(0);
        }catch(const Error& error){std::cerr<<"resource regression category "<<int(error.code)<<'\n';}
        catch(const std::exception&){std::cerr<<"resource regression failed\n";}
        ::_exit(1);
    }
    int status=0;GG_REGISTRY_REVIEW_CHECK(::waitpid(child,&status,0)==child&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
    struct rlimit parentAfter{};GG_REGISTRY_REVIEW_CHECK(!::getrlimit(RLIMIT_NOFILE,&parentAfter));
    GG_REGISTRY_REVIEW_CHECK(parentBefore.rlim_cur==parentAfter.rlim_cur&&parentBefore.rlim_max==parentAfter.rlim_max);
}

inline void newManagedInjectedAreaIsProtected() {
    int rejectedTargets=0,wrongDrafts=0,deniedRules=0;
    for(bool append:{false,true})for(const auto boundary:{"after-manifest","after-binding"}) {
        Fixture f;const auto originalMail=tree(f.root/"Local");
        if(append){auto initial=f.locator();initial->registerMailbox(local(*initial).token,0);}
        bool injected=false;fs::path base;Tree injectedTree;
        auto locator=f.locator([&](const char* stage){if(!injected&&std::string(stage)==boundary){
            injected=true;const auto doc=manifest(f);const auto a=doc["mailboxes"].toArray().last().toObject()["accountId"].toString();
            base=f.profile()/"accounts"/a.toStdString();fs::create_directories(base/"drafts");
            {std::ofstream file(base/"drafts/marker.txt",std::ios::binary);file<<"Synthetic external marker";GG_REGISTRY_REVIEW_CHECK(bool(file));}
            injectedTree=tree(base);
        }});
        const auto candidate=locator->newMailbox();
        const auto code=rejected([&]{locator->registerMailbox(candidate.token,append?1:0);});
        GG_REGISTRY_REVIEW_CHECK(code==Code::Reconfirm||code==Code::Conflict);
        GG_REGISTRY_REVIEW_CHECK(injected&&tree(base)==injectedTree&&tree(f.root/"Local")==originalMail);
        const auto doc=manifest(f);const auto accountId=doc["mailboxes"].toArray().last().toObject()["accountId"].toString();
        const auto profileId=doc["profileId"].toString();const auto y=f.config/"profiles"/profileId.toStdString();
        GG_REGISTRY_REVIEW_CHECK(doc["revision"]==(append?2:1)&&doc["mailboxes"].toArray().size()==(append?2:1));
        if(!append&&std::string(boundary)=="after-manifest")GG_REGISTRY_REVIEW_CHECK(!fs::exists(y/"accounts.json")&&!fs::exists(y/"binding.json"));
        const auto stableManifest=bytes(f.profile()/"manifest.json");const auto originalLocator=locator;
        for(int fresh=0;fresh<2;++fresh){
            if(fresh)locator=f.locator();
            const auto target=locator->resolve(f.root/accountId.toStdString());
            GG_REGISTRY_REVIEW_CHECK(target.registered&&target.needsReview&&!target.writable);++rejectedTargets;
            bool saved=false;std::optional<Code> failure;
            try{gg::Account abnormal(target.account,locator);mail::Message message;message.body="Synthetic denied managed";abnormal.createDraft(message);saved=true;}
            catch(const Error& e){failure=e.code;}
            wrongDrafts+=saved;GG_REGISTRY_REVIEW_CHECK(!saved&&failure==Code::Reconfirm);
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{gg::Account abnormal(target.account,locator);abnormal.save(abnormal.book());})==Code::Reconfirm);++deniedRules;
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(accountId,append?2:1,true);})==Code::Reconfirm);
            GG_REGISTRY_REVIEW_CHECK(tree(base)==injectedTree&&bytes(f.profile()/"manifest.json")==stableManifest);
        }
        GG_REGISTRY_REVIEW_CHECK(!fs::exists(y/("managed-"+accountId.toStdString()+".json")));
        // The original candidate alias cannot bypass the explicit confirmation.
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{originalLocator->registerMailbox(candidate.token,append?2:1,true);})==Code::Reconfirm);
        GG_REGISTRY_REVIEW_CHECK(tree(base)==injectedTree&&bytes(f.profile()/"manifest.json")==stableManifest);
        if(append){
            gg::Account normal(f.root/"Local",locator);mail::Message message;message.body="Synthetic healthy existing";
            const auto file=normal.createDraft(message);GG_REGISTRY_REVIEW_CHECK(mail::readDraft(file).body==message.body);
        }
    }
    std::cout<<"review03-1 protected="<<rejectedTargets<<"/8 wrongEML="<<wrongDrafts<<" rules-denied="<<deniedRules<<"/8 unconfirmed-replay=denied\n";
}

inline void managedCompletionRecovery() {
    const std::vector<std::string> stages={"before-managed-area-sync","after-managed-area-sync","writing-managed-completion","before-write","before-file-sync","before-rename","after-rename","before-dir-sync","after-dir-sync","after-managed-completion"};
    int checked=0;
    for(const auto& stage:stages){
        Fixture f;bool completion=false,interrupted=false;
        auto locator=f.locator([&](const char* point){
            const std::string name=point;if(name=="writing-managed-completion")completion=true;
            const bool areaStage=stage=="before-managed-area-sync"||stage=="after-managed-area-sync";
            if(!interrupted&&name==stage&&(areaStage||completion)){interrupted=true;throw Error(Code::Interrupted);}
        });
        const auto candidate=locator->newMailbox();const auto failure=rejected([&]{locator->registerMailbox(candidate.token,0);});
        const bool renamed=stage=="after-rename"||stage=="before-dir-sync"||stage=="after-dir-sync";
        GG_REGISTRY_REVIEW_CHECK(interrupted&&failure==(renamed?Code::Uncertain:Code::Interrupted));
        const auto doc=manifest(f);const auto stable=bytes(f.profile()/"manifest.json"),installation=bytes(f.config/"installation.json");
        const auto a=doc["mailboxes"].toArray().first().toObject()["accountId"].toString(),p=doc["profileId"].toString();
        auto restart=f.locator();const auto before=restart->resolve(f.root/a.toStdString());
        const bool completed=renamed||stage=="after-managed-completion";
        GG_REGISTRY_REVIEW_CHECK(before.writable==completed&&before.needsReview==!completed);
        if(!completed)GG_REGISTRY_REVIEW_CHECK(rejected([&]{restart->registerMailbox(a,1,true);})==Code::Reconfirm);
        const auto recovered=restart->registerMailbox(restart->confirmMailbox(a,1));
        GG_REGISTRY_REVIEW_CHECK(recovered.writable&&recovered.accountId==a&&recovered.profileId==p);
        GG_REGISTRY_REVIEW_CHECK(bytes(f.profile()/"manifest.json")==stable&&bytes(f.config/"installation.json")==installation);
        GG_REGISTRY_REVIEW_CHECK(restart->view().revision==1&&manifest(f)["mailboxes"].toArray().size()==1);
        ++checked;
    }
    // Earlier application versions have no proof. They are not trusted en masse:
    // only this explicitly confirmed exact target may receive a completion proof.
    Fixture old;auto locator=old.locator();const auto created=locator->registerMailbox(locator->newMailbox().token,0);
    {gg::Account account(created.account,locator);mail::Message message;message.body="Synthetic existing proofless data";account.createDraft(message);account.save(account.book());}
    const auto proof=old.config/"profiles"/created.profileId.toStdString()/("managed-"+created.accountId.toStdString()+".json");
    fs::remove(proof);const auto protectedTree=tree(created.base);const auto stable=bytes(old.profile()/"manifest.json");
    auto restart=old.locator();GG_REGISTRY_REVIEW_CHECK(restart->resolve(created.account).needsReview);
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{restart->registerMailbox(created.accountId,1,true);})==Code::Reconfirm);
    const auto adopted=restart->registerMailbox(restart->confirmMailbox(created.accountId,1));
    GG_REGISTRY_REVIEW_CHECK(adopted.writable&&tree(created.base)==protectedTree&&bytes(old.profile()/"manifest.json")==stable);
    const auto goodProof=bytes(proof);auto corrupt=gg::registry::strictObject(goodProof);corrupt["unknown"]=true;
    {std::ofstream file(proof,std::ios::binary);const auto data=QJsonDocument(corrupt).toJson();file.write(data.constData(),data.size());}
    const auto badProof=bytes(proof);restart=old.locator();GG_REGISTRY_REVIEW_CHECK(restart->resolve(created.account).needsReview);
    GG_REGISTRY_REVIEW_CHECK(rejected([&]{restart->registerMailbox(restart->confirmMailbox(created.accountId,1));})==Code::Invalid);
    GG_REGISTRY_REVIEW_CHECK(bytes(proof)==badProof&&tree(created.base)==protectedTree);
    for(bool replaceBase:{false,true}){
        Fixture f;auto loc=f.locator();const auto selected=loc->registerMailbox(loc->newMailbox().token,0);
        const auto target=replaceBase?selected.base:selected.drafts,held=f.parent/"retained";
        const auto evidence=loc->confirmMailbox(selected.accountId,1);fs::rename(target,held);fs::create_directory(target);
        const auto injectedTree=tree(target),oldTree=tree(held);
        for(int fresh=0;fresh<2;++fresh){
            if(fresh)loc=f.locator();const auto isolated=loc->resolve(selected.account);
            GG_REGISTRY_REVIEW_CHECK(isolated.needsReview&&!isolated.writable);
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{gg::Account account(selected.account,loc);mail::Message message;message.body="Denied exchanged proof";account.createDraft(message);})==Code::Reconfirm);
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{loc->registerMailbox(evidence);})==Code::Reconfirm);
            GG_REGISTRY_REVIEW_CHECK(tree(target)==injectedTree&&tree(held)==oldTree);
        }
    }
    std::cout<<"review03-1 completion-boundaries="<<checked<<" old-proofless=explicit-only strict-proof=denied proof-identity=4/4\n";
}

inline gg::registry::Identity fileIdentity(const fs::path& path) {
    struct stat value{};GG_REGISTRY_REVIEW_CHECK(!::lstat(path.c_str(),&value)&&S_ISREG(value.st_mode));
    return {QString::number(value.st_dev),QString::number(value.st_ino)};
}
inline fs::path completionPath(const Fixture& f,const Mailbox& m) {
    return f.config/"profiles"/m.profileId.toStdString()/("managed-"+m.accountId.toStdString()+".json");
}
inline void putObject(const fs::path& path,const QJsonObject& object) {
    const auto data=QJsonDocument(object).toJson(QJsonDocument::Compact)+'\n';
    std::ofstream out(path,std::ios::binary|std::ios::trunc);out.write(data.constData(),data.size());
    out.close();GG_REGISTRY_REVIEW_CHECK(bool(out));
}
inline void multipleProoflessManagedRecovery() {
    int configurations=0,recoveredCount=0;
    for(int count:{1,2,3})for(bool reverse:{false,true}){
        Fixture f;auto locator=f.locator();const auto original=locator->registerMailbox(local(*locator).token,0);
        std::vector<Mailbox> managed;
        for(int n=0;n<count;++n)managed.push_back(locator->registerMailbox(locator->newMailbox().token,n+1));
        for(const auto& box:locator->list()){
            gg::Account account(box.account,locator);mail::Message message;message.subject="Synthetic proofless managed";
            message.body="Synthetic retained "+box.accountId.toStdString();
            const auto saved=account.createDraft(message);GG_REGISTRY_REVIEW_CHECK(mail::readDraft(saved).body==message.body);
            account.save(account.book());account.save(account.book());
        }
        for(const auto& box:managed)GG_REGISTRY_REVIEW_CHECK(fs::remove(completionPath(f,box)));
        const auto originalMail=tree(f.root);const auto installation=bytes(f.config/"installation.json"),rawManifest=bytes(f.profile()/"manifest.json");
        const auto binding=f.config/"profiles"/original.profileId.toStdString()/"binding.json";
        const auto bindingBytes=bytes(binding);const auto bindingIdentity=fileIdentity(binding);
        if(reverse)std::reverse(managed.begin(),managed.end());
        std::map<QString,std::pair<gg::registry::Identity,QByteArray>> approved;
        for(int n=0;n<count;++n){
            locator=f.locator();
            int available=0;for(const auto& box:locator->list())available+=box.writable&&!box.needsReview;
            GG_REGISTRY_REVIEW_CHECK(available==n+1&&locator->view().revision==count+1);
            const auto& selected=managed[n];
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(selected.accountId,count+1,true);})==Code::Reconfirm);
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(locator->newMailbox().token,count+1);})==Code::Reconfirm);
            const auto confirmation=locator->confirmMailbox(selected.accountId,count+1);
            auto parallel=f.locator();const auto otherConfirmation=parallel->confirmMailbox(selected.accountId,count+1);
            const auto restored=locator->registerMailbox(confirmation);
            GG_REGISTRY_REVIEW_CHECK(restored.writable&&restored.accountId==selected.accountId&&restored.profileId==original.profileId);
            const auto proof=completionPath(f,selected);approved[selected.accountId]={fileIdentity(proof),bytes(proof)};
            if(n+1<count){
                GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(original.accountId,count+1,true);})==Code::Reconfirm);
                GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(selected.accountId,count+1,true);})==Code::Reconfirm);
            }
            GG_REGISTRY_REVIEW_CHECK(parallel->registerMailbox(otherConfirmation).accountId==selected.accountId);
            for(const auto& box:managed){
                const auto found=approved.find(box.accountId);const auto path=completionPath(f,box);
                if(found==approved.end())GG_REGISTRY_REVIEW_CHECK(!fs::exists(path)&&!locator->resolve(box.account).writable);
                else GG_REGISTRY_REVIEW_CHECK(fileIdentity(path)==found->second.first&&bytes(path)==found->second.second);
            }
            GG_REGISTRY_REVIEW_CHECK(tree(f.root)==originalMail&&bytes(f.config/"installation.json")==installation&&
                bytes(f.profile()/"manifest.json")==rawManifest&&bytes(binding)==bindingBytes&&fileIdentity(binding)==bindingIdentity);
            ++recoveredCount;
        }
        locator=f.locator();int available=0;for(const auto& box:locator->list())available+=box.writable&&!box.needsReview;
        GG_REGISTRY_REVIEW_CHECK(available==count+1&&manifest(f)["mailboxes"].toArray().size()==count+1&&managedAreaCount(f)==count);
        ++configurations;
    }
    // Interrupted individual recovery must not rewrite binding or approve peers.
    for(const auto* boundary:{"before-managed-area-sync","writing-managed-completion","after-managed-completion"}){
        Fixture f;auto locator=f.locator();const auto original=locator->registerMailbox(local(*locator).token,0);
        const auto first=locator->registerMailbox(locator->newMailbox().token,1),second=locator->registerMailbox(locator->newMailbox().token,2);
        fs::remove(completionPath(f,first));fs::remove(completionPath(f,second));
        const auto binding=f.config/"profiles"/original.profileId.toStdString()/"binding.json";
        const auto id=fileIdentity(binding);const auto content=bytes(binding);const auto unchanged=tree(f.root);
        bool fired=false;auto interrupted=f.locator([&](const char* stage){if(!fired&&std::string(stage)==boundary){fired=true;throw Error(Code::Interrupted);}});
        const auto confirmation=interrupted->confirmMailbox(second.accountId,3);
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{interrupted->registerMailbox(confirmation);})==Code::Interrupted&&fired);
        locator=f.locator();GG_REGISTRY_REVIEW_CHECK(!locator->resolve(first.account).writable);
        GG_REGISTRY_REVIEW_CHECK(locator->registerMailbox(locator->confirmMailbox(second.accountId,3)).writable);
        GG_REGISTRY_REVIEW_CHECK(!locator->resolve(first.account).writable&&fileIdentity(binding)==id&&bytes(binding)==content&&tree(f.root)==unchanged);
    }
    // Missing proof recovery is local even alongside a damaged peer. It must
    // never repair that peer or absorb an unconfirmed legacy into binding.
    for(bool damagedPeer:{false,true}){
        Fixture f;auto locator=f.locator();const auto original=locator->registerMailbox(local(*locator).token,0);
        const auto first=locator->registerMailbox(locator->newMailbox().token,1),second=locator->registerMailbox(locator->newMailbox().token,2);
        fs::remove(completionPath(f,first));
        const auto binding=f.config/"profiles"/original.profileId.toStdString()/"binding.json";
        if(damagedPeer){auto object=gg::registry::strictObject(bytes(completionPath(f,second)));object["unknown"]=true;putObject(completionPath(f,second),object);}
        else {auto object=gg::registry::strictObject(bytes(binding));object["legacy"]=QJsonArray{};putObject(binding,object);}
        const auto unchanged=tree(f.config),mailBefore=tree(f.root);locator=f.locator();
        const auto confirmation=locator->confirmMailbox(first.accountId,3);
        if(!damagedPeer){
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(confirmation);})==Code::Reconfirm);
            GG_REGISTRY_REVIEW_CHECK(tree(f.config)==unchanged);
        }else{
            const auto peerPath=completionPath(f,second);const auto peer=bytes(peerPath);const auto identity=fileIdentity(peerPath);
            GG_REGISTRY_REVIEW_CHECK(locator->registerMailbox(confirmation).writable);
            GG_REGISTRY_REVIEW_CHECK(!locator->resolve(second.account).writable&&bytes(peerPath)==peer&&fileIdentity(peerPath)==identity);
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(locator->newMailbox().token,3);})==Code::Reconfirm);
        }
        GG_REGISTRY_REVIEW_CHECK(tree(f.root)==mailBefore);
    }
    std::cout<<"review04-F5 synthetic-configurations="<<configurations<<"/6 recovered="<<recoveredCount<<"/12 revisions=2,3,4 binding-inode-retained=6/6 interruption=3/3 mixed-proof-or-binding=2/2 unconfirmed=0 duplicate-A=0\n";
}

inline void isolatedManagedCompletionFailure() {
    int conditions=0,healthyWrites=0,abnormalWrites=0;
    for(const auto* condition:{"unknown","accountId","missing"}){
        Fixture f;auto locator=f.locator();const auto original=locator->registerMailbox(local(*locator).token,0);
        const auto abnormal=locator->registerMailbox(locator->newMailbox().token,1),normal=locator->registerMailbox(locator->newMailbox().token,2);
        for(const auto& box:{original,abnormal,normal}){
            gg::Account account(box.account,locator);mail::Message message;message.body="Synthetic retained "+box.accountId.toStdString();
            account.createDraft(message);account.save(account.book());
        }
        const auto proof=completionPath(f,abnormal);
        if(std::string(condition)=="missing")GG_REGISTRY_REVIEW_CHECK(fs::remove(proof));
        else {auto object=gg::registry::strictObject(bytes(proof));if(std::string(condition)=="unknown")object["unknown"]=true;
            else object["accountId"]=normal.accountId;putObject(proof,object);}
        const auto configBefore=tree(f.config),dataBefore=tree(abnormal.base);
        locator=f.locator();int available=0;
        for(const auto& box:locator->list())available+=box.writable&&!box.needsReview;
        GG_REGISTRY_REVIEW_CHECK(available==2&&locator->resolve(abnormal.account).needsReview&&!locator->resolve(abnormal.account).writable);
        bool saved=false;try{gg::Account account(abnormal.account,locator);mail::Message message;message.body="Synthetic denied";account.createDraft(message);saved=true;}
        catch(const Error& e){GG_REGISTRY_REVIEW_CHECK(e.code==Code::Reconfirm);}
        abnormalWrites+=saved;GG_REGISTRY_REVIEW_CHECK(!saved);
        GG_REGISTRY_REVIEW_CHECK(rejected([&]{gg::Account account(abnormal.account,locator);account.save(account.book());})==Code::Reconfirm);
        for(const auto& box:{original,normal}){
            gg::Account account(box.account,locator);int errors=0;GG_REGISTRY_REVIEW_CHECK(account.rows({"草稿"},errors).size()==1&&errors==0);
            mail::Message message;message.body="Synthetic healthy after "+std::string(condition);
            const auto saved=account.createDraft(message);GG_REGISTRY_REVIEW_CHECK(mail::readDraft(saved).body==message.body);
            account.save(account.book());GG_REGISTRY_REVIEW_CHECK(account.rows({"草稿"},errors).size()==2&&errors==0);++healthyWrites;
        }
        GG_REGISTRY_REVIEW_CHECK(tree(f.config)==configBefore&&tree(abnormal.base)==dataBefore);
        if(std::string(condition)!="missing"){
            GG_REGISTRY_REVIEW_CHECK(rejected([&]{locator->registerMailbox(locator->confirmMailbox(abnormal.accountId,3));})==Code::Invalid);
            GG_REGISTRY_REVIEW_CHECK(tree(f.config)==configBefore&&tree(abnormal.base)==dataBefore);
        }else GG_REGISTRY_REVIEW_CHECK(locator->registerMailbox(locator->confirmMailbox(abnormal.accountId,3)).writable);
        ++conditions;
    }
    // The shared layer must still quarantine every account. Its errors are not
    // interpreted as individual completion-record damage.
    int sharedRejected=0;
    for(const auto* shared:{"installation","accounts","binding","manifest","root"}){
        Fixture f;auto locator=f.locator();const auto original=locator->registerMailbox(local(*locator).token,0);
        locator->registerMailbox(locator->newMailbox().token,1);locator->registerMailbox(locator->newMailbox().token,2);
        const auto y=f.config/"profiles"/original.profileId.toStdString();
        if(std::string(shared)=="root"){fs::rename(f.root,f.parent/"held-root");mail::initialize(f.root);}
        else {const auto path=std::string(shared)=="installation"?f.config/"installation.json":std::string(shared)=="manifest"?f.profile()/"manifest.json":y/(std::string(shared)+".json");
            auto object=gg::registry::strictObject(bytes(path));object["unknown"]=true;putObject(path,object);}
        int available=0;try{for(const auto& box:locator->list())available+=box.writable&&!box.needsReview;}catch(const Error& e){GG_REGISTRY_REVIEW_CHECK(e.code==Code::Reconfirm);}
        GG_REGISTRY_REVIEW_CHECK(available==0);++sharedRejected;
    }
    std::cout<<"review04-F6 conditions="<<conditions<<"/3 healthy-read-write="<<healthyWrites<<"/6 abnormal-write="<<abnormalWrites<<" record-unchanged=3/3 shared-protection="<<sharedRejected<<"/5\n";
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
        auto restarted=f.locator();const auto selected=hasManifest?restarted->registerMailbox(restarted->confirmMailbox(accountId,1)):restarted->registerMailbox(local(*restarted).token,0,true);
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
    const auto recovered=locator->registerMailbox(locator->confirmMailbox(committedId,1));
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
        else if(name.starts_with("isolatedChangedLegacy/"))isolatedChangedLegacy(name.substr(std::string("isolatedChangedLegacy/").size()));
        else if(name=="interruptedLegacyRecoveryTarget")interruptedLegacyRecoveryTarget();
        else if(name=="recoveryConfirmationSnapshot")recoveryConfirmationSnapshot();
        else if(name=="recoveryConfigurationSnapshot")recoveryConfigurationSnapshot();
        else if(name=="renamedCandidateTokens")renamedCandidateTokens();
        else if(name.starts_with("interruptedLegacyRecoveryTarget/"))interruptedLegacyRecoveryTarget(name.substr(std::string("interruptedLegacyRecoveryTarget/").size()));
        else if(name=="installationPublicationIdentity")installationPublicationIdentity();
        else if(name.starts_with("installationPublicationIdentity/"))installationPublicationIdentity(name.substr(std::string("installationPublicationIdentity/").size()));
        else if(name=="installationParentSyncFailure")installationParentSyncFailure();
        else if(name=="transientDescriptorExhaustion")transientDescriptorExhaustion();
        else if(name=="newManagedInjectedAreaIsProtected")newManagedInjectedAreaIsProtected();
        else if(name=="managedCompletionRecovery")managedCompletionRecovery();
        else if(name=="initialInstallationBoundaries")initialInstallationBoundaries();
        else if(name.starts_with("initialInstallationBoundary/"))initialInstallationBoundaries(name.substr(std::string("initialInstallationBoundary/").size()));
        else if(name=="multipleProoflessManagedRecovery")multipleProoflessManagedRecovery();
        else if(name=="isolatedManagedCompletionFailure")isolatedManagedCompletionFailure();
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
    for(const auto* name:{"isolatedInvalidCandidate","isolatedChangedLegacy","interruptedLegacyRecoveryTarget","recoveryConfirmationSnapshot","recoveryConfigurationSnapshot","renamedCandidateTokens","installationPublicationIdentity","installationParentSyncFailure","transientDescriptorExhaustion","newManagedInjectedAreaIsProtected","managedCompletionRecovery","multipleProoflessManagedRecovery","isolatedManagedCompletionFailure","initialInstallationBoundaries","missingInstallationIsProtected","registrationWriteBoundaries","initialInstallationPublication","competingInstallationPublication","sameNewCandidateIsConsumed","candidateAfterManifestInterruption","candidateBeforeManifestCanRetry","sameCandidateConcurrentRegistration","unassignedDraftResolution","legacyAndManagedDraftResolution"})run(name);
}
#undef GG_REGISTRY_REVIEW_CHECK
}
