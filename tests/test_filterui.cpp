#include "filterui.hpp"
#include "registry_review_cases.hpp"

#include <QApplication>
#include <QComboBox>
#include <QDialogButtonBox>
#include <QFile>
#include <QMessageBox>
#include <QInputDialog>
#include <QPlainTextEdit>
#include <QProgressDialog>
#include <QPointer>
#include <QPushButton>
#include <QTableView>
#include <QTableWidget>
#include <QTemporaryDir>
#include <QTimer>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <functional>

namespace {
using namespace gg;

void check(bool ok, int line) {
    if (!ok) {
        std::fprintf(stderr,"Filter UI test failure at line %d\n",line);
        std::abort();
    }
}
#define CHECK(x) check(bool(x),__LINE__)

// Schedule the next click before sending this one. The click can start a
// nested modal event loop for confirmation or an asynchronous preview.
using Step = std::function<void(QDialog*)>;
std::deque<Step> steps;
void dispatch() {
    if (steps.empty()) return;
    static QPointer<QDialog> previous;
    auto *d = qobject_cast<QDialog*>(QApplication::activeModalWidget());
    if (!d || d==previous || !d->isVisible() || qobject_cast<QProgressDialog*>(d)) {
        QTimer::singleShot(5,dispatch);
        return;
    }
    previous=d;
    auto f=std::move(steps.front());
    steps.pop_front();
    if (!steps.empty()) QTimer::singleShot(5,dispatch);
    f(d);
}
template<class Fn> void drive(std::initializer_list<Step> sequence, Fn operation) {
    CHECK(steps.empty());
    steps=sequence;
    QTimer::singleShot(0,dispatch);
    operation();
    CHECK(steps.empty());
}

template<class T> T* get(QWidget* parent,const char* name) {
    auto *obj=parent->findChild<T*>(name);
    if(!obj||!obj->isVisible()) std::fprintf(stderr,"missing %s in %s\n",name,parent->windowTitle().toUtf8().data());
    CHECK(obj && obj->isVisible());
    return obj;
}
void click(QWidget* d,const char* name) {
    auto *button=get<QPushButton>(d,name);
    CHECK(button->isEnabled());
    button->click();
}
Step answer(QMessageBox::StandardButton choice) {
    return [choice](QDialog *d) {
        auto *box=qobject_cast<QMessageBox*>(d);
        CHECK(box && box->button(choice));
        if (choice==QMessageBox::Ok) CHECK(box->icon()==QMessageBox::Information);
        else CHECK(box->defaultButton()==box->button(QMessageBox::Cancel));
        box->button(choice)->click();
    };
}
void selectAccount(QDialog* d) {
    auto *source=get<QComboBox>(d,"sourceAccount");
    CHECK(source->count()==1 && source->currentText().contains("filter.txt"));
    CHECK(!get<QPushButton>(d,"inspectMigration")->isEnabled());
    auto *target=get<QComboBox>(d,"targetAccount");
    CHECK(target->findText("Local")>0);
    target->setCurrentText("Local");
    click(d,"inspectMigration");
}
void saveMigration(QDialog* d) {
    auto *table=get<QTableWidget>(d,"migrationTable");
    CHECK(table->rowCount()==1 && table->item(0,0)->text()=="1");
    CHECK(table->item(0,4)->text().contains("見積書"));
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
void incompleteManagedMigrationTargets() {
    using registry_review_cases::Fixture;
    using registry_review_cases::tree;
    using registry_review_cases::manifest;
    using registry_review_cases::local;
    const auto originalMask=::umask(0077);
    int protectedTargets=0,normalLocal=0,sharedStop=0;
    for(bool append:{false,true})for(const auto boundary:{"after-manifest","after-binding"}){
        Fixture f;bool injected=false;fs::path base;registry_review_cases::Tree injectedTree;
        if(append){auto initial=f.locator();initial->registerMailbox(local(*initial).token,0);}
        auto locator=f.locator([&](const char* stage){if(!injected&&std::string(stage)==boundary){
            injected=true;const auto id=manifest(f)["mailboxes"].toArray().last().toObject()["accountId"].toString();
            base=f.profile()/"accounts"/id.toStdString();fs::create_directories(base/"drafts");
            write(base/"drafts/marker.txt","Synthetic external marker");injectedTree=tree(base);
        }});
        // Keep the original UI context from before the interrupted registration.
        // Opening and cancelling the migration chooser only reads its locator.
        Account active(f.root/"Local",locator);const auto localBefore=tree(f.root/"Local");
        const auto candidate=locator->newMailbox();
        const auto failure=registry_review_cases::rejected([&]{locator->registerMailbox(candidate.token,append?1:0);});
        CHECK(injected&&(failure==registry::Code::Reconfirm||failure==registry::Code::Conflict));
        const auto id=manifest(f)["mailboxes"].toArray().last().toObject()["accountId"].toString();
        const auto source=f.parent/"filter.txt";write(source,"Synthetic\n\t\"From:\" が \"synthetic@example.invalid\" である\n\t→ \"受信\"に移動する\n");
        for(int fresh=0;fresh<2;++fresh){
            if(fresh)locator=f.locator();active.locator=locator;
            const auto normal=local(*locator);
            CHECK(normal.account==f.root/"Local");
            const bool localAllowed=append||std::string(boundary)=="after-binding";
            CHECK(normal.writable==localAllowed);
            drive({[&](QDialog* dialog){
                auto* targets=get<QComboBox>(dialog,"targetAccount");
                CHECK(targets->findText(id)<0);++protectedTargets;
                CHECK((targets->findText("Local")>0)==localAllowed);
                if(localAllowed)++normalLocal;else ++sharedStop;
                auto* buttons=dialog->findChild<QDialogButtonBox*>();CHECK(buttons&&buttons->button(QDialogButtonBox::Cancel));
                buttons->button(QDialogButtonBox::Cancel)->click();
            }},[&]{migrate(nullptr,active,{"受信",false,{}},pathString(source));});
            CHECK(tree(base)==injectedTree&&tree(f.root/"Local")==localBefore);
        }
    }
    CHECK(protectedTargets==8&&normalLocal==6&&sharedStop==2);::umask(originalMask);
    std::printf("review03-1 migration-target-excluded=%d/8 normal-Local=%d/6 shared-incomplete-stop=%d/2 marker-unchanged=8/8\n",protectedTargets,normalLocal,sharedStop);
}
void isolatedManagedMigrationTargets() {
    using registry_review_cases::Fixture;
    using registry_review_cases::local;
    using registry_review_cases::completionPath;
    using registry_review_cases::bytes;
    using registry_review_cases::putObject;
    using registry_review_cases::tree;
    const auto previousMask=::umask(0077);int excluded=0,healthy=0;
    for(const auto* condition:{"unknown","accountId","missing"}){
        Fixture f;auto locator=f.locator();const auto original=locator->registerMailbox(local(*locator).token,0);
        const auto abnormal=locator->registerMailbox(locator->newMailbox().token,1),normal=locator->registerMailbox(locator->newMailbox().token,2);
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
            auto* buttons=dialog->findChild<QDialogButtonBox*>();CHECK(buttons&&buttons->button(QDialogButtonBox::Cancel));
            buttons->button(QDialogButtonBox::Cancel)->click();
        }},[&]{migrate(nullptr,active,{"受信",false,{}},pathString(source));});
        CHECK(tree(f.config)==configBefore&&tree(abnormal.base)==dataBefore);
    }
    ::umask(previousMask);
    std::printf("review04-F6 migration-excluded=%d/3 healthy-targets=%d/6 record-unchanged=3/3\n",excluded,healthy);
}
} // namespace

int main(int argc,char** argv) {
    QApplication app(argc,argv);
    app.setQuitOnLastWindowClosed(false);
    QTimer::singleShot(15000,[]{ CHECK(false); });
    QTemporaryDir temp;
    CHECK(temp.isValid());
    const fs::path outside=temp.path().toStdString();
    const fs::path root=outside/"MailData";
    mail::initialize(root);
    Account a(root/"Local");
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
    // must leave no profile or state files.
    drive({selectAccount,[](QDialog* d) {
        auto *table=get<QTableWidget>(d,"migrationTable");
        CHECK(table->rowCount()==1);
        for (auto *b:d->findChildren<QPushButton*>()) {
            if (b->text().contains("試行")) {
                CHECK(b->isEnabled());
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
    CHECK(!fs::exists(root/".ggmail"));

    drive({selectAccount,saveMigration,answer(QMessageBox::Yes),answer(QMessageBox::Ok)},migrateFile);
    unchanged();
    const auto imported=a.book();
    CHECK(imported["rules"].toArray().size()==1 && !pending(imported));
    CHECK(!imported["autoIn"].toBool() && !imported["autoOut"].toBool());
    CHECK(a.history().size()==1);
    drive({selectAccount,answer(QMessageBox::Ok)},migrateFile);
    CHECK(a.book()==imported && a.history().size()==1);
    auto preview=[&]{showPreview(nullptr,a,inbox,a.book(),true);};
    drive({trialOnly},[&]{showPreview(nullptr,a,inbox,a.book(),false,true);});
    drive({apply,answer(QMessageBox::Cancel)},preview);
    unchanged();
    CHECK(!fs::exists(a.base/"state.json"));

    drive({apply,answer(QMessageBox::Yes),answer(QMessageBox::Ok)},preview);
    originals();
    CHECK(count(a,"受信")==1 && count(a,"受信/経理")==1);
    CHECK(a.state().contains("undo"));
    drive({answer(QMessageBox::Yes)},[&]{undo(nullptr,a);});
    unchanged();
    CHECK(!a.state().contains("undo"));

    // A forbidden action combined with a supported move must block the
    // whole rule and prevent a lower-priority rule from taking over.
    const QByteArray unsafe="\xef\xbb\xbf見積書\r\n\t\"Reply-To:\" が \"team@example.invalid\" である\r\n"
                            "\t→ \"経理\"に移動する+完全に削除する\r\n";
    write(config,unsafe+source.mid(3));
    drive({selectAccount,[](QDialog* d){
        auto *table=get<QTableWidget>(d,"migrationTable");
        CHECK(table->rowCount()==2 && table->item(0,1)->text()=="未対応");
        auto *detail=d->findChild<QPlainTextEdit*>();
        CHECK(detail && detail->toPlainText().contains("完全に削除する"));
        click(d,"saveMigration");
    },answer(QMessageBox::Yes),answer(QMessageBox::Ok)},migrateFile);
    CHECK(pending(a.book()) && !a.book()["autoIn"].toBool() && !a.book()["autoOut"].toBool());
    drive({[](QDialog* d){
        auto *model=get<QTableView>(d,"previewTable")->model();
        CHECK(model->index(0,0).data().toString()=="保留");
        CHECK(!get<QPushButton>(d,"applyPreview")->isEnabled());
        d->reject();
    }},preview);
    CHECK(read(file)==messages && read(config)==unsafe+source.mid(3) && fs::is_empty(destination));
    CHECK(count(a,"受信")==2 && count(a,"受信/経理")==0);
    // Restore a previous configuration without replaying it. An unknown
    // destination in a later source revision requires explicit mapping.
    drive({[](QDialog* d){
        auto *box=qobject_cast<QInputDialog*>(d);
        CHECK(box && box->comboBoxItems().size()==1);
        box->accept();
    },answer(QMessageBox::Yes)},[&]{restore(nullptr,a);});
    CHECK(a.book()["rules"]==imported["rules"] && !a.book()["autoIn"].toBool());
    const auto renamed=QByteArray(source).replace("経理","旧経理");
    write(config,renamed);
    drive({selectAccount,[](QDialog* d){
        auto *table=get<QTableWidget>(d,"migrationTable");
        CHECK(table->rowCount()==1 && table->item(0,1)->text()=="要確認");
        for (auto *b:d->findChildren<QPushButton*>()) {
            if (b->text().contains("移動先の指定")) {
                CHECK(b->isEnabled());
                b->click();
                return;
            }
        }
        CHECK(false);
    },[](QDialog* d) {
        auto *box=qobject_cast<QInputDialog*>(d);
        CHECK(box && box->comboBoxItems().contains("受信/経理"));
        box->setTextValue("受信/経理");
        box->accept();
    },saveMigration,answer(QMessageBox::Yes),answer(QMessageBox::Ok)},migrateFile);
    CHECK(!pending(a.book()) && !a.book()["autoIn"].toBool());
    const auto mapped=a.book()["rules"].toArray().first().toObject()["actions"].toArray().first().toObject();
    CHECK(mapped["value"]=="受信/経理" && mapped["target"]=="旧経理");
    CHECK(read(file)==messages && read(config)==renamed && !fs::exists(a.account/"受信/旧経理"));
    CHECK(count(a,"受信")==2 && count(a,"受信/経理")==0);
    incompleteManagedMigrationTargets();
    isolatedManagedMigrationTargets();
    return 0;
}
