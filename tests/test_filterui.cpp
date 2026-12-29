#include "filterui.hpp"
#include "generation_fixture.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDeadlineTimer>
#include <QDialogButtonBox>
#include <QFile>
#include <QMessageBox>
#include <QInputDialog>
#include <QJsonDocument>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPointer>
#include <QPushButton>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <deque>
#include <exception>
#include <functional>
#include <source_location>
#include <stdexcept>
#include <string_view>

namespace {
using namespace gg;

struct Failure {int line;const char* condition;};
#define CHECK(x) do {if(!(x))throw Failure{__LINE__,#x};} while(false)
QDeadlineTimer deadline;

using Step = std::function<void(QDialog*)>;
template<class Fn> void drive(std::initializer_list<Step> sequence, Fn operation,
                             std::source_location where=std::source_location::current()) {
    CHECK(!QApplication::activeModalWidget());
    std::deque<Step> steps(sequence);
    std::exception_ptr failure;
    QPointer<QDialog> previous;
    QTimer poll;
    poll.setSingleShot(true);
    const auto connection=QObject::connect(&poll,&QTimer::timeout,&poll,[&]() noexcept {
        QPointer<QDialog> active;
        try {
            // A click can open another modal loop. Schedule its driver before
            // clicking, and never dereference a dialog after dispatching it.
            poll.start(5);
            auto *modal=QApplication::activeModalWidget();
            active=qobject_cast<QDialog*>(modal);
            if(!failure){
                CHECK(poll.isActive()&&!deadline.hasExpired());
                CHECK(!modal||active);
                if(!active||!active->isVisible()||qobject_cast<QProgressDialog*>(modal)||active==previous)return;
                CHECK(!steps.empty());
                previous=active;
                auto step=std::move(steps.front());
                steps.pop_front();
                step(active.data());
                return;
            }
        }catch(...){
            if(!failure)failure=std::current_exception();
        }
        // 試験開始時にはモーダル画面なし。内側から閉じ、進捗画面は run() に任せる。
        if(!active||active.data()!=QApplication::activeModalWidget()||qobject_cast<QProgressDialog*>(active.data()))return;
        try{if(active->isVisible())active->reject();}
        catch(...){std::fputs("dialog rejection failed\n",stderr);}
        try{if(active&&active->isVisible())active->QDialog::done(QDialog::Rejected);}
        catch(...){std::fputs("dialog completion failed\n",stderr);}
    });
    CHECK(connection);
    poll.start(0);CHECK(poll.isActive());
    try{operation();}catch(...){if(!failure)failure=std::current_exception();}
    poll.stop();QObject::disconnect(connection);
    if(failure||deadline.hasExpired()||!steps.empty())
        std::fprintf(stderr,"lang=ja case=%s:%u step=%zu/%zu\n",where.file_name(),unsigned(where.line()),
                     sequence.size()-steps.size(),sequence.size());
    if(failure)std::rethrow_exception(failure);
    CHECK(!deadline.hasExpired());
    CHECK(steps.empty());
}

template<class T> T* get(QWidget* parent,const char* name) {
    CHECK(parent&&parent==QApplication::activeModalWidget());
    auto *obj=parent->findChild<T*>(name);
    if(!obj||!obj->isVisible()) std::fprintf(stderr,"missing %s in %s\n",name,parent->windowTitle().toUtf8().data());
    CHECK(obj&&obj->window()==parent&&obj->isVisible());
    return obj;
}
void click(QWidget* d,const char* name) {
    auto *button=get<QPushButton>(d,name);
    CHECK(button->isEnabled());
    button->click();
}
void standardButton(QDialog* dialog,QDialogButtonBox::StandardButton choice){
    CHECK(dialog&&dialog==QApplication::activeModalWidget());
    auto* buttons=dialog->findChild<QDialogButtonBox*>();
    CHECK(buttons&&buttons->window()==dialog);
    auto* button=buttons->button(choice);
    CHECK(button&&button->isEnabled()&&button->isVisible());
    button->click();
}
constexpr auto restorePrompt="自動実行をオフにして復元します。適用済みのメールは移動しません。続けますか？";
constexpr auto savePrompt="Local に設定を保存しますか？ 保留中のルールは実行されません。";
constexpr auto savedNotice="保存しました。必要に応じて「ルール管理」で自動実行を有効にしてください。";
constexpr auto applyPrompt="1 通のローカル状態を変更します。直前の取り消し履歴は置き換わります。続けますか？";
Step answer(QMessageBox::StandardButton choice,QString expected,std::function<void()> beforeClick={}) {
    return [choice,expected,beforeClick](QDialog *d) {
        auto *box=qobject_cast<QMessageBox*>(d);
        CHECK(box&&box->windowTitle()=="GG-Mail");
        CHECK(box->text()==expected||(expected==restorePrompt&&box->text().endsWith("\n"+expected)));
        QPointer<QAbstractButton> button=box->button(choice);
        CHECK(button&&button->isVisible()&&button->isEnabled());
        if(choice==QMessageBox::Ok){
            CHECK(box->icon()==QMessageBox::Information&&box->standardButtons()==QMessageBox::Ok);
        }else{
            CHECK(box->icon()==QMessageBox::Question&&box->standardButtons()==(QMessageBox::Yes|QMessageBox::Cancel));
            auto* cancel=box->button(QMessageBox::Cancel);
            CHECK(cancel&&cancel->isEnabled()&&cancel->isVisible()&&box->defaultButton()==cancel);
        }
        if(beforeClick){
            beforeClick();
            CHECK(button&&button->window()==QApplication::activeModalWidget()&&button->isVisible()&&button->isEnabled());
        }
        button->click();
    };
}
void selectAccount(QDialog* d) {
    QPointer<QDialog> dialog=d;
    CHECK(d->windowTitle()=="秀丸メールから移行");
    auto *source=get<QComboBox>(d,"sourceAccount");
    CHECK(source->count()==1 && source->currentText().contains("filter.txt"));
    CHECK(!get<QPushButton>(d,"inspectMigration")->isEnabled());
    QPointer<QComboBox> target=get<QComboBox>(d,"targetAccount");
    CHECK(target->isEnabled()&&target->findText("Local")>0);
    target->setCurrentText("Local");
    CHECK(dialog&&target&&target->currentText()=="Local");
    click(dialog.data(),"inspectMigration");
}
void saveMigration(QDialog* d) {
    auto *table=get<QTableWidget>(d,"migrationTable");
    CHECK(table->rowCount()==1 && table->item(0,0) && table->item(0,0)->text()=="1");
    CHECK(table->item(0,4) && table->item(0,4)->text().contains("見積書"));
    click(d,"saveMigration");
}
void verifyPreview(QDialog* d) {
    auto *table=get<QTableView>(d,"previewTable");
    auto *model=table->model();
    CHECK(model && model->rowCount()==2);
    auto val=[&](int row,int col){return model->index(row,col).data().toString();};
    CHECK(val(0,1)=="Quotation" && val(0,2)=="見積書" && val(0,3)=="受信");
    CHECK(val(0,4)=="受信/経理" && val(1,2).isEmpty() && val(1,4)=="受信");
    auto *details=d->findChild<QPlainTextEdit*>();
    CHECK(details && details->isReadOnly() && details->toPlainText().contains("見積書"));
}
void trialOnly(QDialog* d) {
    verifyPreview(d);
    CHECK(!d->findChild<QPushButton*>("applyPreview"));
    d->reject();
}
void apply(QDialog* d) {
    verifyPreview(d);
    click(d,"applyPreview");
}

void write(const fs::path& path,const QByteArray& bytes) {
    QFile f(pathString(path));
    CHECK(f.open(QIODevice::WriteOnly) && f.write(bytes)==bytes.size() && f.flush());
}
QByteArray read(const fs::path& path) {
    QFile f(pathString(path));
    CHECK(f.open(QIODevice::ReadOnly));
    return f.readAll();
}
int count(const Account& account, QString path) {
    int errors=0;
    auto items=account.rows({path,false,{}},errors);
    CHECK(!errors);
    return int(items.size());
}
Step selectVersion(QString expected){
    return [expected](QDialog* dialog){
        auto* box=qobject_cast<QInputDialog*>(dialog);
        CHECK(box&&box->windowTitle()=="過去の設定を復元"&&box->comboBoxItems().size()==1);
        CHECK(!expected.isEmpty()&&box->comboBoxItems().first().endsWith(expected));
        CHECK(box->textValue()==box->comboBoxItems().first());
        standardButton(box,QDialogButtonBox::Ok);
    };
}
void rejectedRestores(){
    using generation_fixture::tree;
    generation_fixture::Fixture f;
    auto a=f.account();
    auto settings=a.book();settings["autoIn"]=true;settings["autoOut"]=true;
    a.save(settings);
    const auto first=a.book();
    const auto old=first["version"].toString();
    a.save(first);
    const auto current=a.book();
    const auto id=current["version"].toString();
    const auto proof=a.confirmChange();
    const auto before=tree(f.parent);
    CHECK(old!=id&&a.history().size()==2);
    auto invalid=[&](const Obj& input,const QString& origin){
        // These preconditions currently use mail::ensure, not an I/O error.
        try{a.save(input,origin,proof);CHECK(false);}
        catch(const registry::Error&){throw;}
        catch(const std::runtime_error& e){CHECK(std::string_view(e.what())=="Invalid mail directory");}
        CHECK(tree(f.parent)==before&&a.book()==current);
    };
    const Obj request{{"version",id}};
    invalid(request,{}); // ordinary saves require a rules array
    invalid(first,old);  // stale current version, even with a valid source
    invalid(request,id);
    const auto unknown=registry::newId();
    CHECK(!a.history().contains(unknown));
    invalid(request,unknown);
    generation_fixture::Fixture other;
    const auto unrelated=other.account().confirmChange();
    CHECK(generation_fixture::rejected([&]{a.save(request,old,unrelated);})==registry::Code::Conflict);
    CHECK(tree(f.parent)==before);

    // The rule version stays current, but another writer changes the box
    // after the restoration prompt opens. Its update must survive intact.
    generation_fixture::Tree competing;
    bool updated=false;
    drive({selectVersion(old),answer(QMessageBox::Yes,restorePrompt,[&]{
        f.account().createFolder("受信/Competing");
        competing=tree(f.parent);updated=true;
    })},[&]{
        CHECK(generation_fixture::rejected([&]{restore(nullptr,a);})==registry::Code::Conflict);
    });
    CHECK(updated&&tree(f.parent)==competing);
    CHECK(a.book()==current&&a.folders().contains("受信/Competing"));
    const auto folders=a.folders();
    drive({selectVersion(old),answer(QMessageBox::Yes,restorePrompt)},[&]{restore(nullptr,a);});
    const auto restored=f.account().book();
    CHECK(first["autoIn"].toBool()&&first["autoOut"].toBool());
    CHECK(restored["autoIn"]==false&&restored["autoOut"]==false&&restored["previous"]==id);
    CHECK(a.folders()==folders&&a.book(old)==first&&a.book(id)==current);

    // A referenced body has disappeared after approval. Preserve even the
    // removed file, so the check also detects an attempted reconstruction.
    const auto approved=a.confirmChange();
    const auto stream=generation_fixture::stream(a);
    fs::rename(stream.path/"objects"/(old.toStdString()+".json"),f.parent/"held");
    const auto missing=tree(f.parent);
    CHECK(generation_fixture::rejected([&]{a.save(restored,old,approved);})==registry::Code::Permission);
    CHECK(tree(f.parent)==missing);
}
void invalidHistoricalBooks(){
    // Build physically consistent generations with one invalid historical
    // book. A damaged hash alone would not exercise the book validator.
    for(bool foreign:{false,true}){
        generation_fixture::Fixture f;
        auto a=f.account();a.save(a.book());
        const auto stream=generation_fixture::stream(a);
        const auto initial=a.book();
        auto bad=initial;
        const auto old=registry::newId(),id=registry::newId();
        bad["previous"]=initial["version"];bad["version"]=old;
        if(foreign)bad["owner"]="Other";else bad["rules"]=Obj{};
        auto current=initial;current["previous"]=old;current["version"]=id;
        for(const auto& book:{bad,current}){
            generation::Change change;change.objects={{"rules",book}};
            generation::commit(stream,generation::inspect(stream),std::move(change));
        }
        CHECK(generation::body(stream,generation::inspect(stream),"rules")==current);
        const auto approved=a.confirmChange();
        const auto before=generation_fixture::tree(f.parent);
        CHECK(generation_fixture::rejected([&]{a.save(current,old,approved);})==registry::Code::Invalid);
        CHECK(generation_fixture::tree(f.parent)==before);
    }
}
void incompleteManagedMigrationTargets() {
    using generation_fixture::Fixture;
    using generation_fixture::tree;
    auto manifest=[](const Fixture& f){
        const auto root=f.profile()/"catalog";
        const auto marker=generation::parse(generation_fixture::bytes(f.root/".ggmail-v2.json"));
        generation::Stream stream{root,{},marker["profileId"].toString(),{},"catalog"};
        return generation::body(stream,generation::inspect(stream),"manifest");
    };
    using generation_fixture::local;
    const auto originalMask=::umask(0077);
    int protectedTargets=0,normalLocal=0,sharedStop=0;
    for(bool append:{false,true})for(const auto boundary:{"after-manifest","after-binding"}){
        Fixture f;bool injected=false;fs::path base;generation_fixture::Tree injectedTree;
        if(append){auto initial=f.locator();initial->registerMailbox(local(*initial).token,1);}
        auto managedId=[&]{
            const auto current=manifest(f);
            const auto rows=current["mailboxes"].toArray();
            CHECK(current["revision"]==(append?3:2)&&rows.size()==(append?2:1));
            const auto row=rows.last().toObject();
            const auto id=row["accountId"].toString();
            CHECK(row["kind"]=="managed"&&registry::uuid4(id));
            return id;
        };
        auto locator=f.locator([&](const char* stage){if(!injected&&std::string(stage)==boundary){
            injected=true;const auto id=managedId();
            base=f.profile()/"accounts"/id.toStdString();fs::create_directories(base/"drafts");
            write(base/"drafts/marker.txt","Synthetic external marker");injectedTree=tree(base);
        }});
        // Keep the original UI context from before the interrupted registration.
        // Opening and cancelling the migration chooser only reads its locator.
        Account active(f.root/"Local",locator);const auto localBefore=tree(f.root/"Local");
        const auto candidate=locator->newMailbox();
        const auto failure=generation_fixture::rejected([&]{locator->registerMailbox(candidate.token,append?2:1);});
        CHECK(injected&&(failure==registry::Code::Reconfirm||failure==registry::Code::Conflict));
        const auto id=managedId();
        CHECK(base==f.profile()/"accounts"/id.toStdString());
        const auto source=f.parent/"filter.txt";write(source,"Synthetic\n\t\"From:\" が \"synthetic@example.invalid\" である\n\t→ \"受信\"に移動する\n");
        for(int fresh=0;fresh<2;++fresh){
            if(fresh)locator=f.locator();active.locator=locator;
            const auto normal=local(*locator);
            CHECK(normal.account==f.root/"Local");
            // M2 already has T even for a first explicit registration.
            const bool localAllowed=true;
            CHECK(normal.writable==localAllowed);
            drive({[&](QDialog* dialog){
                auto* targets=get<QComboBox>(dialog,"targetAccount");
                CHECK(targets->findText(id)<0);++protectedTargets;
                CHECK((targets->findText("Local")>0)==localAllowed);
                if(localAllowed)++normalLocal;else ++sharedStop;
                CHECK(dialog->windowTitle()=="秀丸メールから移行");
                standardButton(dialog,QDialogButtonBox::Cancel);
            }},[&]{migrate(nullptr,active,{"受信",false,{}},pathString(source));});
            CHECK(tree(base)==injectedTree&&tree(f.root/"Local")==localBefore);
        }
    }
    CHECK(protectedTargets==8&&normalLocal==8);
    // A missing shared T still blocks both the original and a fresh locator.
    Fixture broken;
    auto original=broken.locator();
    Account selected(broken.root/"Local",original);
    const auto binding=broken.config/"profiles"/selected.storage.profileId.toStdString()/"binding";
    fs::rename(binding,broken.parent/"held");
    for(const auto& locator:{original,broken.locator()}){
        CHECK(!local(*locator).writable);++sharedStop;
    }
    CHECK(sharedStop==2);::umask(originalMask);
    std::printf("review03-1 migration-target-excluded=%d/8 normal-Local=%d/8 shared-incomplete-stop=%d/2 marker-unchanged=8/8\n",protectedTargets,normalLocal,sharedStop);
}
void isolatedManagedMigrationTargets() {
    using generation_fixture::Fixture;
    using generation_fixture::local;
    auto completionPath=[](const Fixture& f,const registry::Mailbox& box){
        const auto dir=f.config/"profiles"/box.profileId.toStdString()/"managed"/box.accountId.toStdString()/"objects";
        const auto files=mail::children(dir,false);CHECK(files.size()==1);return files.front();
    };
    using generation_fixture::bytes;
    auto putObject=[](const fs::path& path,const Obj& data){write(path,QJsonDocument(data).toJson(QJsonDocument::Compact));};
    using generation_fixture::tree;
    const auto previousMask=::umask(0077);int excluded=0,healthy=0;
    for(const auto* condition:{"unknown","accountId","missing"}){
        Fixture f;auto locator=f.locator();const auto original=locator->registerMailbox(local(*locator).token,1);
        const auto abnormal=locator->registerMailbox(locator->newMailbox().token,2),normal=locator->registerMailbox(locator->newMailbox().token,3);
        const auto proof=completionPath(f,abnormal);
        if(std::string(condition)=="missing")CHECK(fs::remove(proof));
        else {auto object=registry::strictObject(bytes(proof));if(std::string(condition)=="unknown")object["unknown"]=true;
            else object["accountId"]=normal.accountId;putObject(proof,object);}
        const auto configBefore=tree(f.config),dataBefore=tree(abnormal.base);
        locator=f.locator();Account active(original.account,locator);
        const auto source=f.parent/"filter.txt";write(source,"Synthetic\n\t\"From:\" が \"synthetic@example.invalid\" である\n\t→ \"受信\"に移動する\n");
        drive({[&](QDialog* dialog){
            auto* targets=get<QComboBox>(dialog,"targetAccount");
            CHECK(targets->count()==3&&targets->findText(abnormal.accountId)<0);++excluded;
            CHECK(targets->findText("Local")>0&&targets->findText(normal.accountId)>0);healthy+=2;
            CHECK(dialog->windowTitle()=="秀丸メールから移行");
            standardButton(dialog,QDialogButtonBox::Cancel);
        }},[&]{migrate(nullptr,active,{"受信",false,{}},pathString(source));});
        CHECK(tree(f.config)==configBefore&&tree(abnormal.base)==dataBefore);
    }
    ::umask(previousMask);
    CHECK(excluded==3&&healthy==6);
    std::printf("review04-F6 migration-excluded=%d/3 healthy-targets=%d/6 record-unchanged=3/3\n",excluded,healthy);
}
} // namespace

void filterUiCases() {
    QTemporaryDir temp;
    CHECK(temp.isValid());
    const fs::path outside=temp.path().toStdString();
    const fs::path root=outside/"MailData";
    const auto x=outside/"gg-mail-v2";
    migration2::create(root,x);
    Account a(root/"Local",std::make_shared<registry::StorageLocator>(root,x));
    const auto before=generation_fixture::tree(root/".ggmail");
    const Query inbox{"受信",false,{}};
    const auto file=a.account/"受信/inbox.txt";
    const auto destination=a.account/"受信/経理";
    fs::create_directory(destination);
    const QByteArray messages=
        "\f! r:1 t:1\r\nSubject: Quotation\r\nFrom: sales@example.invalid\r\n"
        "Reply-To: team@example.invalid\r\n\r\nMessage 1\r\n"
        "\f! r:2 t:2\r\nSubject: Other\r\nFrom: team@example.invalid\r\n\r\nMessage 2\r\n";
    write(file,messages);
    const auto config=outside/"filter.txt";
    const QByteArray source="\xef\xbb\xbf見積書\r\n\t\"Reply-To:\" が \"team@example.invalid\" である\r\n"
                            "\t→ \"経理\"に移動する\r\n";
    write(config,source);
    auto migrateFile=[&]{migrate(nullptr,a,inbox,pathString(config));};
    auto originals=[&]{
        CHECK(read(file)==messages && read(config)==source && fs::is_empty(destination));
    };
    auto unchanged=[&]{
        originals();
        CHECK(count(a,"受信")==2 && count(a,"受信/経理")==0);
    };

    // Import trial is usable before activation. Closing the entire wizard
    // must leave all preexisting generations untouched.
    drive({selectAccount,[](QDialog* d) {
        auto *table=get<QTableWidget>(d,"migrationTable");
        CHECK(table->rowCount()==1);
        for (auto *b:d->findChildren<QPushButton*>()) {
            if (b->text()=="メールで試行…") {
                CHECK(b->isEnabled()&&b->isVisible());
                b->click();
                return;
            }
        }
        CHECK(false);
    },trialOnly,[](QDialog* d) {
        CHECK(get<QTableWidget>(d,"migrationTable"));
        d->reject();
    }},migrateFile);
    unchanged();
    CHECK(generation_fixture::tree(root/".ggmail")==before&&a.history().isEmpty()&&a.state().isEmpty());

    drive({selectAccount,saveMigration,answer(QMessageBox::Yes,savePrompt),answer(QMessageBox::Ok,savedNotice)},migrateFile);
    unchanged();
    const auto imported=a.book();
    const auto stream=generation_fixture::stream(a);
    const auto importedRef=generation::inspect(stream).ref();
    CHECK(imported["rules"].toArray().size()==1 && !pending(imported));
    CHECK(!imported["autoIn"].toBool() && !imported["autoOut"].toBool());
    CHECK(a.history().size()==1);
    drive({selectAccount,answer(QMessageBox::Ok,"同じ設定を取り込み済みです。既存の編集を維持し、追加は行いません。")},migrateFile);
    CHECK(a.book()==imported && a.history().size()==1);
    auto preview=[&]{showPreview(nullptr,a,inbox,a.book(),true);};
    drive({trialOnly},[&]{showPreview(nullptr,a,inbox,a.book(),false,true);});
    drive({apply,answer(QMessageBox::Cancel,applyPrompt)},preview);
    unchanged();
    CHECK(!fs::exists(a.base/"state.json")&&a.state().isEmpty());

    drive({apply,answer(QMessageBox::Yes,applyPrompt),answer(QMessageBox::Ok,"適用 1 通　 未処理 0 通")},preview);
    originals();
    CHECK(count(a,"受信")==1 && count(a,"受信/経理")==1);
    CHECK(a.state().contains("undo"));
    drive({answer(QMessageBox::Yes,"このアカウントで最後に行った振り分けを取り消しますか？")},[&]{undo(nullptr,a);});
    unchanged();
    CHECK(!a.state().contains("undo"));

    // A forbidden action combined with a supported move must block the
    // whole rule and prevent a lower-priority rule from taking over.
    const QByteArray unsafe="\xef\xbb\xbf見積書\r\n\t\"Reply-To:\" が \"team@example.invalid\" である\r\n"
                            "\t→ \"経理\"に移動する+完全に削除する\r\n";
    write(config,unsafe+source.mid(3));
    drive({selectAccount,[](QDialog* d){
        auto *table=get<QTableWidget>(d,"migrationTable");
        CHECK(table->rowCount()==2 && table->item(0,1) && table->item(0,1)->text()=="未対応");
        auto *detail=d->findChild<QPlainTextEdit*>();
        CHECK(detail && detail->toPlainText().contains("完全に削除する"));
        click(d,"saveMigration");
    },answer(QMessageBox::Yes,savePrompt),answer(QMessageBox::Ok,savedNotice)},migrateFile);
    CHECK(pending(a.book()) && !a.book()["autoIn"].toBool() && !a.book()["autoOut"].toBool());
    drive({[](QDialog* d){
        auto *model=get<QTableView>(d,"previewTable")->model();
        CHECK(model && model->index(0,0).data().toString()=="保留");
        CHECK(!get<QPushButton>(d,"applyPreview")->isEnabled());
        d->reject();
    }},preview);
    CHECK(read(file)==messages && read(config)==unsafe+source.mid(3) && fs::is_empty(destination));
    CHECK(count(a,"受信")==2 && count(a,"受信/経理")==0);
    // Restore a previous configuration without replaying it. An unknown
    // destination in a later source revision requires explicit mapping.
    const auto prior=a.book(),state=a.state(),folders=a.folders();
    const auto priorId=prior["version"].toString(),sourceId=imported["version"].toString();
    const auto snapshot=generation::inspect(stream);
    const auto saved=generation_fixture::tree(outside);
    const auto pick=selectVersion(sourceId);
    auto restoreBook=[&]{restore(nullptr,a);};
    drive({[](QDialog* d){
        CHECK(qobject_cast<QInputDialog*>(d)&&d->windowTitle()=="過去の設定を復元");
        standardButton(d,QDialogButtonBox::Cancel);
    }},restoreBook);
    CHECK(generation_fixture::tree(outside)==saved);
    drive({pick,answer(QMessageBox::Cancel,restorePrompt)},restoreBook);
    CHECK(generation_fixture::tree(outside)==saved);
    drive({pick,answer(QMessageBox::Yes,restorePrompt)},restoreBook);
    const auto restored=a.book();
    const auto restoredId=restored["version"].toString();
    CHECK(registry::uuid4(restoredId)&&restoredId!=priorId&&restoredId!=sourceId);
    CHECK((a.history()==QStringList{restoredId,priorId,sourceId}));
    CHECK(restored["previous"]==priorId&&restored["owner"]==imported["owner"]);
    CHECK(restored["rules"]==imported["rules"]&&restored["imports"]==imported["imports"]);
    CHECK(restored["autoIn"]==false&&restored["autoOut"]==false);
    const auto after=generation::inspect(stream);
    const auto head=after.head(),from=head["restoredFrom"].toObject();
    CHECK(after.commits.size()==snapshot.commits.size()+1&&head["kind"]=="restore");
    CHECK(head["parents"].toArray()==Arr{snapshot.ref()});
    CHECK(from["type"]=="generation"&&from["ref"]==importedRef);
    CHECK(after.values()["state"]==snapshot.values()["state"]&&after.values()["folders"]==snapshot.values()["folders"]);
    CHECK(a.book(sourceId)==imported&&a.book(priorId)==prior&&a.state()==state&&a.folders()==folders);
    const auto preserved=generation_fixture::tree(outside);
    for(const auto& [path,entry]:saved)CHECK(preserved.contains(path)&&preserved.at(path)==entry);
    CHECK(read(file)==messages&&read(config)==unsafe+source.mid(3)&&fs::is_empty(destination));
    CHECK(count(a,"受信")==2&&count(a,"受信/経理")==0);
    const auto renamed=QByteArray(source).replace("経理","旧経理");
    write(config,renamed);
    drive({selectAccount,[](QDialog* d){
        auto *table=get<QTableWidget>(d,"migrationTable");
        CHECK(table->rowCount()==1 && table->item(0,1) && table->item(0,1)->text()=="要確認");
        for (auto *b:d->findChildren<QPushButton*>()) {
            if (b->text()=="移動先の指定…") {
                CHECK(b->isEnabled()&&b->isVisible());
                b->click();
                return;
            }
        }
        CHECK(false);
    },[](QDialog* d) {
        QPointer<QInputDialog> box=qobject_cast<QInputDialog*>(d);
        CHECK(box&&box->windowTitle()=="フォルダの対応付け"&&box->comboBoxItems().contains("受信/経理"));
        box->setTextValue("受信/経理");
        CHECK(box&&box->textValue()=="受信/経理");
        standardButton(box.data(),QDialogButtonBox::Ok);
    },saveMigration,answer(QMessageBox::Yes,savePrompt),answer(QMessageBox::Ok,savedNotice)},migrateFile);
    CHECK(!pending(a.book()) && !a.book()["autoIn"].toBool());
    const auto rules=a.book()["rules"].toArray();
    CHECK(!rules.isEmpty());
    const auto actions=rules.first().toObject()["actions"].toArray();
    CHECK(!actions.isEmpty());
    const auto mapped=actions.first().toObject();
    CHECK(mapped["value"]=="受信/経理" && mapped["target"]=="旧経理");
    CHECK(read(file)==messages && read(config)==renamed && !fs::exists(a.account/"受信/旧経理"));
    CHECK(count(a,"受信")==2 && count(a,"受信/経理")==0);
    incompleteManagedMigrationTargets();
    isolatedManagedMigrationTargets();
}

int main(int argc,char** argv) {
    ::umask(0077);
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    deadline.setRemainingTime(15000);
    const char* stage="filterUiCases";
    try{
        filterUiCases();
        stage="rejectedRestores";rejectedRestores();
        stage="invalidHistoricalBooks";invalidHistoricalBooks();
        CHECK(!deadline.hasExpired());
        return 0;
    }catch(const Failure& f){
        std::fprintf(stderr,"Filter UI test failure lang=ja at line %d (%s): %s\n",f.line,stage,f.condition);
    }catch(const gg::registry::Error& e){
        std::fprintf(stderr,"Filter UI test failure lang=ja (%s): registry code %d\n",stage,int(e.code));
    }catch(const std::exception& e){
        std::fprintf(stderr,"Filter UI test failure lang=ja (%s): %s\n",stage,e.what());
    }catch(...){
        std::fprintf(stderr,"Filter UI test failure lang=ja (%s): unknown exception\n",stage);
    }
    return 1;
}
