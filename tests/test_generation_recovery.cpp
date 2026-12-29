#include "filterui.hpp"
#include "generation_fixture.hpp"
#include "atomic_draft_review.hpp"
#include <QApplication>
#include <QDeadlineTimer>
#include <QDialog>
#include <QJsonDocument>
#include <QMessageBox>
#include <QPointer>
#include <QProgressDialog>
#include <QPushButton>
#include <QScopedValueRollback>
#include <QTimer>
#include <QTranslator>
#include <cerrno>
#include <cstdio>
#include <exception>
#include <iostream>
#include <sys/wait.h>
#include <unistd.h>

namespace {
using namespace gg;
using generation_fixture::bytes;
using generation_fixture::stream;
using Status=generation::Result;
using Code=registry::Code;
struct Case {
    const char* name;
    QString language;
    int variant;
    const char* stage;
};
Case current{"startup","ja",0,"start"};
struct Failure {int line;const char* condition;};
#define CHECK(e) do{if(!(e))throw Failure{__LINE__,#e};}while(0)

// 終了処理中に別の通知が開いても、最初の失敗を残し、以後は閉じるだけにする。
template<class Show,class Handle> void drive(Show show,Handle handle) {
    std::exception_ptr failure;
    CHECK(!QApplication::activeModalWidget());
    QDeadlineTimer deadline(15000);
    QPointer<QDialog> handling;
    QTimer timer;
    timer.setSingleShot(true);
    const auto connection=QObject::connect(&timer,&QTimer::timeout,&timer,[&]() noexcept {
        QPointer<QDialog> dialog;
        try{
            timer.start(5);
            auto* modal=QApplication::activeModalWidget();
            dialog=qobject_cast<QDialog*>(modal);
            if(!failure){
                CHECK(timer.isActive()&&!deadline.hasExpired());
                CHECK(!modal||dialog);
            }
            // 進捗画面とワーカーの寿命は filterui.cpp の run() が管理する。
            if(!dialog||!dialog->isVisible()||qobject_cast<QProgressDialog*>(dialog.data()))return;
            if(!failure){
                if(dialog==handling)return;
                CHECK(!handling);
                QScopedValueRollback<QPointer<QDialog>> guard(handling,dialog);
                handle(dialog.data());
                CHECK(!dialog||!dialog->isVisible());
                return;
            }
        }catch(...){
            if(!failure)failure=std::current_exception();
        }
        if(!dialog||dialog.data()!=QApplication::activeModalWidget()||qobject_cast<QProgressDialog*>(dialog.data()))return;
        try{
            if(dialog&&dialog->isVisible())dialog->reject();
        }catch(...){
            // 元の例外は保持したまま、閉じられなかった画面も記録する。
            std::fputs("dialog rejection failed\n",stderr);
        }
        // 独自の reject() が拒否を保留した場合もクリックはせず、モーダル待ちを抜ける。
        try{
            if(dialog&&dialog->isVisible())dialog->QDialog::done(QDialog::Rejected);
        }catch(...){std::fputs("dialog completion failed\n",stderr);}
    });
    CHECK(connection);
    timer.start(5);
    CHECK(timer.isActive());
    try{show();}
    catch(...){if(!failure)failure=std::current_exception();}
    timer.stop();
    QObject::disconnect(connection);
    if(failure)std::rethrow_exception(failure);
    CHECK(!deadline.hasExpired());
}
void acknowledge(QMessageBox* message){
    auto* ok=message->button(QMessageBox::Ok);
    CHECK(message->standardButtons()==QMessageBox::Ok&&ok&&ok->isVisible()&&ok->isEnabled());
    ok->click();
}
struct Folder: generation_fixture::Fixture {
    fs::path source=root/"Local/受信/msg.txt";
    explicit Folder(int count=1){
        std::ofstream out(source);
        for(int i=0;i<count;++i)out<<"\f! r:1 t:1\r\nSubject: "<<char('A'+i)
            <<"\r\nFrom: Synthetic <a@example.invalid>\r\n\r\nSynthetic\r\n";
        out.close();CHECK(out.good());
    }
    void rules(QString action,QString destination,bool physical=false){
        auto a=account();
        if(physical)fs::create_directory(a.account/destination.toStdString());
        else a.createFolder(destination);
        auto book=a.book();
        book["rules"]=Arr{Obj{{"id",uuid()},{"name","Synthetic"},{"direction","both"},{"mode","both"},
            {"enabled",true},{"next",false},{"condition",Obj{{"field","from"},{"op","contains"},{"value","example.invalid"}}},
            {"actions",Arr{Obj{{"type",action},{"value",destination}}}}}};
        a.save(book);
    }
};
int count(const Account& a,QString folder="受信") {
    int errors=0;auto n=a.rows({folder},errors).size();CHECK(!errors);return int(n);
}
Preview preview(const Account& a,QString id={}) {
    Job job;Query q{"受信"};if(!id.isEmpty())q.ids.insert(id);
    auto p=a.trial(q,a.book(),job);CHECK(p.changed==1);return p;
}
Result apply(const Account& a,QString id={}) {
    Job job;return a.apply(preview(a,id),job);
}
void undoApproval(){
    for(int mode:{0,1,2}){
        current={"G2 undoApproval","ja",mode,"setup"};
        Folder f(2);f.rules("move","受信/Done");
        auto a=f.account();int errors=0;
        const auto all=a.rows({"受信"},errors);
        CHECK(!errors&&all.size()==2&&apply(a,all[0].id).committed==1);
        const auto rules=a.book(),first=a.state();
        bool child=false,confirmed=false,conflict=false;
        current.stage="confirm";
        drive([&]{gg::undo(nullptr,a);},[&](QDialog* dialog){
            auto* message=qobject_cast<QMessageBox*>(dialog);
            CHECK(message&&message->windowTitle()=="GG-Mail");
            if(message->icon()==QMessageBox::Warning){
                current.stage="conflict";
                CHECK(mode==1&&confirmed&&child&&!conflict);
                CHECK(message->text()=="振り分け履歴が変わりました。最新の内容を確認してから取り消してください。");
                conflict=true;
                acknowledge(message);return;
            }
            CHECK(!confirmed&&message->icon()==QMessageBox::Question);
            CHECK(message->text()=="このアカウントで最後に行った振り分けを取り消しますか？");
            auto* cancel=message->button(QMessageBox::Cancel);
            CHECK(cancel&&cancel->isVisible()&&cancel->isEnabled()&&message->defaultButton()==cancel);
            CHECK(message->standardButtons()==(QMessageBox::Yes|QMessageBox::Cancel)&&message->button(QMessageBox::Yes));
            auto* answer=message->button(mode==2?QMessageBox::Cancel:QMessageBox::Yes);
            CHECK(answer&&answer->isVisible()&&answer->isEnabled());
            confirmed=true;
            if(mode){
                current.stage="second-apply";
                auto pid=::fork();
                if(!pid){
                    try{::_exit(apply(f.account(),all[1].id).committed==1?0:3);}
                    catch(...){::_exit(2);}
                }
                CHECK(pid>0);
                int status=0;
                pid_t waited;
                do{waited=::waitpid(pid,&status,0);}while(waited<0&&errno==EINTR);
                std::cout<<"G2 pid="<<pid<<" waited="<<waited<<" status="<<status<<'\n';
                CHECK(waited==pid&&WIFEXITED(status)&&WEXITSTATUS(status)==0);
                child=true;
            }
            current.stage="answer";
            answer->click();
        });
        current.stage="after-undo";
        auto after=f.account();
        const auto state=after.state();
        int inbox=count(after),done=count(after,"受信/Done");
        CHECK(confirmed&&child==bool(mode)&&conflict==(mode==1)&&after.book()==rules);
        CHECK(inbox==(mode?0:2)&&done==(mode?2:0)&&state.contains("undo")==bool(mode));
        CHECK(first["seen"]==state["seen"]);
        if(mode){
            CHECK(state["undo"].toObject()["after"].toObject().keys()==QStringList{all[1].id});
            auto fresh=after.confirmUndo();
            CHECK(after.undo(fresh)==1&&count(after)==1&&count(after,"受信/Done")==1);
            CHECK(generation_fixture::rejected([&]{after.undo(fresh);})==Code::Conflict);
        }
        std::cout<<"G2 child-apply="<<child<<" accepted="<<(mode!=2)<<" inbox="<<inbox
                 <<" done="<<done<<" undo="<<state.contains("undo")<<" conflict="<<conflict<<'\n';
    }
}
void detachedRule(){
    for(bool existing:{false,true})for(auto boundary:{"after-object-sync","before-commit-link","after-commit-sync"}){
        current={"G5 detachedRule","ja",existing,boundary};
        Folder f;auto setup=f.account();if(existing)setup.save(setup.book());
        const auto original=setup.book();
        auto s=stream(setup);const auto old=generation::inspect(s);
        const auto initial=mail::children(s.path/"objects",false);
        bool moved=false;
        auto a=f.account([&](const char* phase){
            if(std::string_view(phase)!=boundary||moved)return;
            for(auto& file:mail::children(s.path/"objects",false))
                if(std::find(initial.begin(),initial.end(),file)==initial.end()){
                    fs::rename(file,f.parent/"held");moved=true;break;
                }
        });
        const auto error=generation_fixture::rejected([&]{a.save(original);});
        CHECK(moved&&fs::is_regular_file(f.parent/"held"));
        const bool pending=std::string_view(boundary)=="before-commit-link";
        // 公開後の検証失敗は Uncertain、公開前の本体 openat 失敗は Permission。
        CHECK(error==(pending?Code::Permission:Code::Uncertain));
        const bool late=std::string_view(boundary)=="after-commit-sync";
        if(late){
            CHECK(generation_fixture::rejected([&]{f.account().book();})==Code::Permission);
            CHECK(generation_fixture::rejected([&]{f.account().save(original);})==Code::Permission);
        }else{
            auto now=generation::inspect(s);
            CHECK(now.refs==old.refs&&now.heads==old.heads);
            CHECK(now.uncertain.isEmpty()&&now.pending.size()==int(pending));
            if(pending){
                CHECK(now.pending.size()==1&&f.account().verifyOperation(now.pending.first(),false,true)==Status::NotSaved);
            }
            auto reopened=f.account();
            CHECK(reopened.book()==original&&reopened.history().size()==int(existing));
            reopened.save(original);
            CHECK(f.account().history().size()==1+int(existing)&&f.account().book()==reopened.book());
        }
        std::cout<<"G5 existing="<<existing<<" boundary="<<boundary<<" moved="<<moved
                 <<" success=0 protected="<<late<<'\n';
    }
}
// Stage a complete, valid, independent branch while no lock is held. Make
// that exact update visible at a checkpoint without rewriting any evidence.
void stalePlan(){
    for(bool rule:{false,true})for(auto boundary:{"before-object-link","before-commit-link"}){
        current={"G6 stalePlan","ja",rule,boundary};
        Folder f;f.rules("move","受信/Chosen",true);
        auto setup=f.account();const auto s=stream(setup);const auto original=bytes(f.source);
        std::vector<std::pair<fs::path,fs::path>> held;
        if(rule){
            auto next=setup.book();next["rules"]=Arr{};setup.save(next);
            const auto heads=generation::inspect(s).heads;
            CHECK(heads.size()==1);
            const auto id=heads.first().toStdString()+".json";
            for(auto dir:{"intents","commits","outcomes"}){
                const auto file=s.path/dir/id;
                held.emplace_back(f.parent/dir,file);fs::rename(file,held.back().first);
            }
        }
        bool injected=false;
        auto a=f.account([&](const char* phase){
            if(std::string_view(phase)!=boundary||injected)return;
            injected=true;
            if(rule)for(auto& [from,to]:held)fs::rename(from,to);
            else fs::rename(setup.account/"受信/Chosen",f.parent/"held");
        });
        Job job;const auto p=preview(a);
        CHECK(generation_fixture::rejected([&]{a.apply(p,job);})==Code::Conflict);
        auto now=generation::inspect(s);
        CHECK(injected&&!now.commits.contains(p.operationId)&&bytes(f.source)==original);
        const bool pending=std::string_view(boundary)=="before-commit-link";
        CHECK(now.uncertain.isEmpty()&&now.pending.size()==int(pending));
        if(pending){
            CHECK(now.pending==QStringList{p.operationId});
            CHECK(f.account().verifyOperation(p.operationId,false,true)==Status::NotSaved);
        }
        auto reopened=f.account();
        CHECK(reopened.state().isEmpty()&&count(reopened)==1);
        CHECK(rule?reopened.book()["rules"].toArray().isEmpty()&&!count(reopened,"受信/Chosen"):
            !reopened.folders().contains("受信/Chosen"));
        std::cout<<"G6 rule-switch="<<rule<<" boundary="<<boundary<<" stale-success=0 inbox=1 state-items=0\n";
    }
}
void branchResolution() {
    current={"G1-04 branchResolution","ja",0,"choose"};
    Folder f;auto a=f.account();const auto s=stream(a);
    auto head=[&]{
        auto heads=generation::inspect(s).heads;
        CHECK(heads.size()==1);
        return heads.first();
    };
    auto stage=[&](const QString& id,bool hold){
        for(auto part:{"intents","commits","outcomes"}){
            auto path=s.path/part/(id.toStdString()+".json");
            auto saved=f.parent/(id.toStdString()+part);
            if(hold)fs::rename(path,saved);else fs::rename(saved,path);
        }
    };
    a.createFolder("受信/One");
    const auto first=head();
    stage(first,true);
    a.createFolder("受信/Two");
    const auto second=head();
    stage(second,true);
    a.createFolder("受信/Three");
    const auto third=head();
    stage(third,true);
    stage(first,false);stage(second,false);
    const auto two=generation::inspect(s);
    auto reopened=f.account();
    CHECK(two.heads.size()==2&&!reopened.writable());
    CHECK(generation_fixture::rejected([&]{reopened.createFolder("受信/Four");})==Code::Conflict);
    const auto before=reopened.confirmResolution(two);
    stage(third,false);
    CHECK(generation_fixture::rejected([&]{reopened.resolveBranch(two,first,before);})==Code::Conflict);
    const auto all=generation::inspect(s);CHECK(all.heads.size()==3&&all.commits.size()==4);
    const auto result=reopened.resolveBranch(all,second,reopened.confirmResolution(all));
    CHECK(result.head()["chosen"]==second&&result.head()["parents"].toArray().size()==3&&
          result.commits.size()==5&&result.values()==all.commits.value(second)["values"]);
    auto resolved=f.account();
    CHECK(resolved.writable()&&resolved.folders().contains("受信/Two")&&
          !resolved.folders().contains("受信/One")&&!resolved.folders().contains("受信/Three"));
    resolved.createFolder("受信/Four");CHECK(f.account().folders().contains("受信/Four"));
    std::cout<<"G1-04 Account resolve third-before=conflict selected-complete-set=1 retained=3 writable=1\n";
}
void recoverCopy(bool late) {
    current={"G7 recoverCopy","ja",late,late?"after-commit-link":"before-commit-link"};
    Folder f;f.rules("copy","受信/Chosen");
    bool fault=false;
    auto a=f.account([&](const char* phase){
        if(!fault&&std::string_view(phase)==(late?"after-commit-link":"before-commit-link")){
            fault=true;errno=EIO;throw registry::Error(registry::Code::Io);
        }
    });
    const auto p=preview(a);Job job;
    const auto error=generation_fixture::rejected([&]{a.apply(p,job);});
    CHECK(fault&&error==(late?registry::Code::Uncertain:registry::Code::Io));
    CHECK(generation_fixture::rejected([&]{a.apply(p,job);})==Code::Uncertain);
    auto reopened=f.account();
    CHECK(generation_fixture::rejected([&]{reopened.apply(p,job);})==Code::Uncertain);
    CHECK(generation_fixture::rejected([&]{preview(reopened);})==Code::Uncertain);
    const auto id=p.operationId;
    CHECK(reopened.verifyOperation(id)==(late?Status::Uncertain:Status::Pending));
    const auto expected=late?Status::Current:Status::NotSaved;
    CHECK(reopened.verifyOperation(id,late,!late)==expected);
    CHECK(f.account().verifyOperation(id)==expected);
    // 新しい locator の選択トークン差だけで拒否されても、再適用防止の証明にはならない。
    CHECK(generation_fixture::rejected([&]{a.apply(p,job);})==Code::Conflict);
    CHECK(generation_fixture::rejected([&]{reopened.apply(p,job);})==Code::Conflict);
    CHECK(count(f.account(),"受信/Chosen")==int(late));
    if(late){
        const auto data=f.account().state();
        CHECK(data["version"]==id&&data["undo"].toObject()["run"]==id);
    }
    const auto next=apply(f.account());
    CHECK(next.committed==1&&next.operationId!=id&&count(f.account(),"受信/Chosen")==1+int(late));
    CHECK(f.account().verifyOperation(id)==(late?Status::Historical:Status::NotSaved));
    std::cout<<"G7 reopen late="<<late<<" same-operation-copies="<<late<<" new-total="<<1+int(late)<<'\n';
}
QString translated(const char* text){return QCoreApplication::translate("FilterUI",text);}
void copyDialog(const QString& language,bool late){
    current={"G7 copyDialog",language,late,"setup"};
    Folder f;f.rules("copy","受信/Chosen");
    bool fault=false;
    auto a=f.account([&](const char* stage){
        if(!fault&&std::string_view(stage)==(late?"after-commit-link":"before-commit-link")){
            fault=true;errno=EIO;throw registry::Error(registry::Code::Io);
        }
    });
    int previews=0,approvals=0,aborts=0,verified=0,notices=0;
    QString id;
    auto handle=[&](QDialog* dialog){
        if(auto* message=qobject_cast<QMessageBox*>(dialog)){
            CHECK(message->windowTitle()=="GG-Mail");
            if(auto* verify=message->findChild<QPushButton*>("verifyApply")){
                current.stage="verify";
                CHECK(fault&&approvals==1&&!verified&&!notices);
                CHECK(message->objectName()=="applyFailure"&&message->icon()==QMessageBox::Warning);
                CHECK(message->buttonRole(verify)==QMessageBox::ActionRole&&verify->isVisible()&&verify->isEnabled());
                auto text=late?"適用結果が不明です。コピーを再実行せず、結果を確認してください。":
                    "変更は保存されていません。条件を確認して再試行してください。";
                CHECK(message->text()==translated(text)&&message->defaultButton()!=verify);
                auto* hold=message->defaultButton();
                CHECK(hold&&hold==message->escapeButton()&&hold->text()==translated("保留"));
                CHECK(message->buttonRole(hold)==QMessageBox::RejectRole&&hold->isVisible()&&hold->isEnabled());
                CHECK(verify->text()==translated("結果を確認"));
                if(language!="ja")CHECK(message->text()!=QString::fromUtf8(text)&&verify->text()!="結果を確認");
                const auto snap=generation::inspect(stream(a));
                const auto ids=late?snap.uncertain:snap.pending;
                CHECK((late?snap.pending:snap.uncertain).isEmpty());
                CHECK(ids.size()==1&&registry::uuid4(ids.first()));
                CHECK(message->informativeText()==translated("操作 ID %1").arg(ids.first()));
                id=ids.first();++verified;verify->click();return;
            }
            if(auto* yes=message->button(QMessageBox::Yes)){
                current.stage="confirm";
                CHECK(message->icon()==QMessageBox::Question&&yes->isVisible()&&yes->isEnabled());
                CHECK(message->standardButtons()==(QMessageBox::Yes|QMessageBox::Cancel));
                auto* cancel=message->button(QMessageBox::Cancel);
                CHECK(cancel&&cancel->isVisible()&&cancel->isEnabled()&&message->defaultButton()==cancel);
                if(message->text()==translated("準備中の操作を中止しますか？")){
                    CHECK(!late&&verified==1&&approvals==1&&!aborts&&!notices);
                    ++aborts;
                }else{
                    CHECK(message->text()==translated("%1 通のローカル状態を変更します。直前の取り消し履歴は置き換わります。続けますか？").arg(1));
                    CHECK(previews==approvals+1&&approvals==notices&&approvals<2);
                    ++approvals;
                }
                yes->click();
            }else{
                current.stage="notice";
                CHECK(message->icon()==QMessageBox::Information&&verified==1);
                CHECK(approvals==notices+1&&aborts==int(!late));
                if(!notices){
                    CHECK(message->text()==translated(late?"保存済みです。現在この版が使われています。":
                        "変更は保存されていません。条件を確認して再試行してください。"));
                    if(!late){
                        auto* repeat=message->findChild<QPushButton*>("repeatTrial");
                        auto* hold=message->defaultButton();
                        CHECK(repeat&&repeat->text()==translated("もう一度試行"));
                        CHECK(message->buttonRole(repeat)==QMessageBox::ActionRole&&repeat->isVisible()&&repeat->isEnabled());
                        CHECK(hold&&hold!=repeat&&hold==message->escapeButton()&&hold->text()==translated("保留"));
                        CHECK(message->buttonRole(hold)==QMessageBox::RejectRole&&hold->isVisible()&&hold->isEnabled());
                        ++notices;hold->click();return;
                    }
                }else CHECK(message->text()==translated("適用 %1 通　 未処理 %2 通").arg(1).arg(0));
                ++notices;acknowledge(message);
            }
        }else{
            current.stage="preview";
            CHECK(dialog->windowTitle()==translated("振り分け結果の確認"));
            auto* button=dialog->findChild<QPushButton*>("applyPreview");
            CHECK(button&&button->window()==dialog&&button->isVisible()&&button->isEnabled());
            CHECK(button->text()==translated("変更を適用（%1 通）").arg(1));
            CHECK(previews==notices&&previews<2);
            ++previews;button->click();
        }
    };
    current.stage=late?"after-commit-link":"before-commit-link";
    drive([&]{showPreview(nullptr,a,{"受信"},a.book(),true);},handle);
    current.stage="after-verification";
    CHECK(fault&&previews==1&&approvals==1&&aborts==int(!late)&&verified==1&&notices==1);
    CHECK(f.account().verifyOperation(id)==(late?Status::Current:Status::NotSaved));
    CHECK(count(f.account(),"受信/Chosen")==int(late));
    auto again=f.account();
    current.stage="new-approval";
    drive([&]{showPreview(nullptr,again,{"受信"},again.book(),true);},handle);
    current.stage="after-new-approval";
    CHECK(previews==2&&approvals==2&&aborts==int(!late)&&verified==1&&notices==2);
    CHECK(count(f.account(),"受信/Chosen")==1+int(late));
    const auto state=again.state();
    const auto next=state["version"].toString();
    CHECK(registry::uuid4(next)&&next!=id&&state["undo"].toObject()["run"]==next);
    CHECK(again.verifyOperation(next)==Status::Current);
    CHECK(again.verifyOperation(id)==(late?Status::Historical:Status::NotSaved));
    std::cout<<"G7 lang="<<language.toStdString()<<" late="<<late<<" verify="<<verified
             <<" copies-after-verify="<<late<<" copies-new-approval="<<1+int(late)<<'\n';
}
#include "generation_snapshot_cases.hpp"
}
int main(int argc,char** argv){
    ::umask(0077);QApplication app(argc,argv);app.setQuitOnLastWindowClosed(false);
    std::cout<<std::unitbuf;
    try {
        undoApproval();detachedRule();stalePlan();branchResolution();recoverCopy(false);recoverCopy(true);
        generationSnapshotCases();
        for(QString language:{"ja","en","zh_CN"}){
            current={"G7 translations",language,0,"load"};
            QTranslator translator;
            if(language!="ja"){
                CHECK(translator.load("mail_"+language+".qm",QString::fromUtf8(GG_QM_DIR)));
                CHECK(app.installTranslator(&translator));
            }
            copyDialog(language,false);copyDialog(language,true);
            if(language!="ja"){
                current.stage="remove-translator";
                CHECK(app.removeTranslator(&translator));
            }
        }
        return 0;
    }catch(const Failure& e){std::cerr<<"failed at "<<e.line<<" condition="<<e.condition;}
    catch(const registry::Error& e){std::cerr<<"registry_code="<<int(e.code);}
    catch(const std::exception& e){std::cerr<<e.what();}
    catch(...){std::cerr<<"unexpected exception";}
    std::cerr<<" case="<<current.name<<" variant="<<current.variant<<" lang="<<current.language.toStdString()
             <<" stage="<<current.stage<<'\n';
    return 1;
}
