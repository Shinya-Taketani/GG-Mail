#include "generation_ui.hpp"
#include "generation_migration.hpp"
#include <QtConcurrent>
#include <QApplication>
#include <QDialog>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>

namespace gg {
namespace {
QString tr(const char* s){return QCoreApplication::translate("Storage",s);}
bool ask(QWidget* parent,const QString& text){
    QMessageBox q(QMessageBox::Question,tr("保存先と履歴"),text,QMessageBox::Yes|QMessageBox::Cancel,parent);
    q.setTextFormat(Qt::PlainText);
    q.setDefaultButton(QMessageBox::Cancel);
    return q.exec()==QMessageBox::Yes;
}
void blocked(QWidget* parent){
    QMessageBox::warning(parent,"GG-Mail",tr("照合できません。保存先を保全し、実体、アクセス権、空き容量と履歴を確認してください。"));
}
// One outstanding request per modal window. Do not let a close or a delayed
// completion dispatch the result to a different selection.
template<class F> void work(QWidget* parent,F task,const char* waitName=nullptr){
    QDialog wait(parent);
    // 自己試験が異常を検出しても、ワーカーの待機画面を強制終了させない。
    wait.setProperty("ggWorkerWait",true);
    if(waitName)wait.setObjectName(waitName);
    wait.setWindowTitle(tr("照合中"));
    wait.setWindowModality(Qt::ApplicationModal);
    wait.setWindowFlag(Qt::WindowCloseButtonHint,false);
    auto layout=new QVBoxLayout(&wait);
    layout->addWidget(new QLabel(tr("保存先の検査が終わるまでお待ちください。")));
    QFutureWatcher<void> watcher;
    QEventLoop loop;
    QObject::connect(&watcher,&QFutureWatcher<void>::finished,&loop,&QEventLoop::quit);
    std::exception_ptr error;
    wait.show();
    watcher.setFuture(QtConcurrent::run([&]{try{task();}catch(...){error=std::current_exception();}}));
    if(!watcher.isFinished())loop.exec(QEventLoop::ExcludeUserInputEvents);
    watcher.waitForFinished();
    if(error)std::rethrow_exception(error);
}
QPushButton* action(QLayout* layout,const QString& name){
    auto button=new QPushButton(name);
    button->setAutoDefault(false);button->setDefault(false);
    layout->addWidget(button);
    return button;
}
QString description(const generation::Stream& stream,const generation::Snapshot& snap,const QString& id){
    auto values=snap.commits.value(id)["values"].toObject();
    QStringList fields;
    for(auto it=values.constBegin();it!=values.constEnd();++it){
        const auto r=it->toObject();
        auto data=r.isEmpty()?Obj{}:generation::readObject(stream,r);
        QStringList info;
        for(auto item=data.constBegin();item!=data.constEnd();++item){
            if(item->isArray())info<<item.key()+" "+QString::number(item->toArray().size());
            if(item->isObject())info<<item.key()+" "+QString::number(item->toObject().size());
        }
        fields<<it.key()+"  "+r["id"].toString()+"  "+info.join(", ");
    }
    return fields.join("\n");
}
QStringList ancestry(const generation::Snapshot& snap){
    QStringList order=snap.heads;
    QSet<QString> seen(order.begin(),order.end());
    for(qsizetype i=0;i<order.size();++i){
        const auto ps=snap.commits.value(order[i])["parents"].toArray();
        for(const auto& v:ps){
            auto id=v.toObject()["id"].toString();
            if(!seen.contains(id)){seen<<id;order<<id;}
        }
    }
    return order;
}
}
bool setupStorage(QWidget* parent,const fs::path& suggested,const fs::path& config,fs::path& selected){
    QDialog dialog(parent);
    dialog.setWindowTitle(tr("保存先と履歴"));
    auto layout=new QVBoxLayout(&dialog);
    auto note=new QLabel(tr("旧版を終了してください。移行元は変更されません。新しい保存先での変更は旧版に戻せません。"));
    note->setWordWrap(true);layout->addWidget(note);
    auto form=new QFormLayout;
    auto source=new QLineEdit;
    auto target=new QLineEdit;
    if(migration2::detect(suggested)==migration2::Format::Legacy)source->setText(pathString(suggested));
    else target->setText(pathString(suggested));
    form->addRow(tr("移行元または退避先（新設時は空欄）"),source);
    form->addRow(tr("別の空の保存先"),target);
    layout->addLayout(form);
    auto proceed=action(layout,tr("新設・移行・復元の内容を確認"));
    auto cancel=action(layout,tr("保留"));
    cancel->setDefault(true);
    QObject::connect(cancel,&QPushButton::clicked,&dialog,&QDialog::reject);
    QObject::connect(proceed,&QPushButton::clicked,&dialog,[&]{
        try{
            auto src=fs::path(source->text().toStdString()),dst=fs::path(target->text().toStdString());
            registry::require(dst.is_absolute()&&(src.empty()||src.is_absolute()));
            migration2::Plan p;
            work(&dialog,[&]{p=migration2::plan(src,dst,config);});
            auto summary=tr("対象 %1\nファイル %2 件、%3 バイト、メール %4 通、草稿 %5 通、添付 %6 件、ルール %7 件、除外 %8 件")
                .arg(pathString(dst)).arg(p.files).arg(p.bytes).arg(p.messages).arg(p.drafts).arg(p.attachments).arg(p.rules).arg(p.excluded);
            summary+="\n"+p.accounts.join("\n");
            if(!ask(&dialog,summary+"\n"+(p.resume?tr("同じ計画を再開しますか？"):tr("この内容で実行しますか？"))))return;
            p.confirmBindings=[&](const QStringList& lines){
                bool accepted=false;
                QMetaObject::invokeMethod(&dialog,[&]{
                    accepted=ask(&dialog,tr("複製先のフォルダとの対応を確認してください。")+"\n"+lines.join("\n"));
                },Qt::BlockingQueuedConnection);
                return accepted;
            };
            work(&dialog,[&]{migration2::execute(p);});
            selected=dst;
            dialog.accept();
        }catch(...){blocked(&dialog);}
    });
    dialog.resize(640,280);
    return dialog.exec()==QDialog::Accepted;
}
void storageHistory(QWidget* parent,const std::shared_ptr<registry::StorageLocator>& locator,
                    const std::shared_ptr<Account>& selected){
    QDialog dialog(parent);
    dialog.setObjectName("historyDialog");
    dialog.setWindowTitle(tr("保存先と履歴"));
    auto layout=new QVBoxLayout(&dialog);
    auto heading=new QLabel(pathString(locator->root()));heading->setTextFormat(Qt::PlainText);
    heading->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(heading);
    auto table=new QTableWidget(0,3);
    table->setObjectName("historyTable");
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setHorizontalHeaderLabels({tr("状態"),tr("操作 ID"),tr("変更内容")});
    table->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    layout->addWidget(table);
    auto detail=new QPlainTextEdit;detail->setReadOnly(true);layout->addWidget(detail);
    auto controls=new QHBoxLayout;layout->addLayout(controls);
    auto more=action(controls,tr("次の50件"));
    auto verify=action(controls,tr("結果を確認"));
    auto resolve=action(controls,tr("比較して解決"));
    auto catalog=action(controls,tr("台帳を比較"));
    auto footer=new QHBoxLayout;layout->addLayout(footer);
    auto copy=action(footer,tr("退避"));
    auto migrate=action(footer,tr("新設・移行・復元"));
    auto hold=action(footer,tr("保留"));hold->setDefault(true);
    QObject::connect(hold,&QPushButton::clicked,&dialog,&QDialog::reject);
    generation::Stream stream;
    generation::Snapshot snap;
    QStringList order;
    std::optional<AccountReference> original;
    auto valid=[&]{registry::require(selected&&original&&selected->reference()==*original,registry::Code::Reconfirm);};
    auto append=[&]{
        auto count=std::min(qsizetype(table->rowCount()+50),order.size());
        while(table->rowCount()<count){
            int i=table->rowCount();
            auto id=order.at(i);
            table->insertRow(i);
            auto state=snap.uncertain.contains(id)?tr("結果不明"):snap.pending.contains(id)?tr("準備中"):
                snap.heads.contains(id)?tr("先端"):tr("履歴");
            const QStringList row{state,id,snap.commits.value(id)["kind"].toString()};
            for(int j=0;j<row.size();++j)table->setItem(i,j,new QTableWidgetItem(row[j]));
        }
        more->setEnabled(count<order.size());
    };
    try{
        if(selected&&locator->format2()){
            work(&dialog,[&]{
                original=selected->reference();
                auto p=selected->storage.profileId;
                stream={selected->base/"meta",locator->config()/"profiles"/p.toStdString()/"checks",p,
                    locator->installationId(),"box/"+pathString(selected->base.filename())};
                snap=generation::inspect(stream);
                valid();
                order=snap.pending+snap.uncertain+ancestry(snap);
            },"historyInitialWait");
            if(generation::space(stream.path,4*1024*1024,snap.entries)!=generation::Capacity::Normal)
                detail->setPlainText(tr("空き容量または世代数が上限に近づいています。全履歴を退避してください。"));
        }
    }catch(...){original.reset();order.clear();detail->setPlainText(tr("保存先の再確認が必要です。"));}
    append();
    resolve->setEnabled(false);
    QObject::connect(more,&QPushButton::clicked,&dialog,append);
    QObject::connect(table,&QTableWidget::itemSelectionChanged,&dialog,[&]{
        int n=table->currentRow();
        resolve->setEnabled(false);
        if(n<0||n>=order.size())return;
        auto id=order.at(n);
        try{
            QString text;
            work(&dialog,[&]{valid();text=description(stream,snap,id);});
            detail->setPlainText(text);
            resolve->setEnabled(snap.heads.size()>1&&snap.heads.contains(id)&&snap.uncertain.isEmpty()&&snap.pending.isEmpty());
        }catch(...){blocked(&dialog);}
    });
    QObject::connect(verify,&QPushButton::clicked,&dialog,[&]{
        try{
            auto n=table->currentRow();
            if(n<0){
                work(&dialog,[&]{migration2::verifyReady(locator->root(),locator->config());});
                detail->setPlainText(tr("保存先を確認しました。"));
                return;
            }
            valid();
            const auto id=order.at(n);
            using Status=generation::Result;
            auto status=selected->verifyOperation(id);
            if(status==Status::Pending||status==Status::Uncertain){
                const bool abort=status==Status::Pending;
                if(!ask(&dialog,id+"\n"+(abort?tr("未確定の操作を中止しますか？"):tr("この操作の結果を再照合して確定しますか？"))))return;
                work(&dialog,[&]{valid();status=selected->verifyOperation(id,!abort,abort);});
            }
            detail->setPlainText(id+"\n"+(status==Status::Current?tr("保存済み・使用中"):status==Status::Historical?
                tr("保存済み・履歴"):status==Status::NotSaved?tr("未保存"):tr("結果不明")));
        }catch(...){blocked(&dialog);}
    });
    QObject::connect(resolve,&QPushButton::clicked,&dialog,[&]{
        try{
            auto id=order.at(table->currentRow());
            std::shared_ptr<const Approval> approval;
            QStringList summary;
            work(&dialog,[&]{
                valid();
                approval=selected->confirmResolution(snap);
                for(auto head:snap.heads)summary<<head+"\n"+description(stream,snap,head);
            });
            if(!ask(&dialog,summary.join("\n")+"\n"+tr("選択した %1 の一組を使いますか？ 他の枝の変更は履歴にだけ残ります。").arg(id)))return;
            work(&dialog,[&]{valid();selected->resolveBranch(snap,id,approval);});
            dialog.accept();
        }catch(...){blocked(&dialog);}
    });
    QObject::connect(catalog,&QPushButton::clicked,&dialog,[&]{
        try{
            Obj proposal;
            work(&dialog,[&]{proposal=locator->compareCatalog();});
            if(proposal.isEmpty()){detail->setPlainText(tr("台帳の分岐はありません。"));return;}
            QStringList summary;
            for(auto v:proposal["heads"].toArray()){
                auto h=v.toObject();summary<<tr("%1　登録 %2 件").arg(h["id"].toString()).arg(h["count"].toInt());
            }
            detail->setPlainText(summary.join("\n"));
            registry::require(!proposal["merged"].toObject().isEmpty());
            if(!ask(&dialog,summary.join("\n")+"\n"+tr("全ての登録を保って統合しますか？")))return;
            work(&dialog,[&]{locator->mergeCatalog(proposal);});
            dialog.accept();
        }catch(...){blocked(&dialog);}
    });
    QObject::connect(copy,&QPushButton::clicked,&dialog,[&]{
        auto path=QFileDialog::getExistingDirectory(&dialog,tr("別の空の保存先"),{},QFileDialog::ShowDirsOnly|QFileDialog::DontResolveSymlinks);
        if(path.isEmpty()||!ask(&dialog,tr("全ての世代を退避しますか？")+"\n"+path))return;
        try{work(&dialog,[&]{migration2::backup(locator->root(),path.toStdString());});detail->setPlainText(tr("退避しました。"));}
        catch(...){blocked(&dialog);}
    });
    QObject::connect(migrate,&QPushButton::clicked,&dialog,[&]{
        fs::path destination;
        if(setupStorage(&dialog,locator->root(),locator->config(),destination))
            detail->setPlainText(tr("作成しました。次回は --data-dir でこの保存先を指定してください。")+"\n"+pathString(destination));
    });
    dialog.resize(800,540);
    dialog.exec();
}
}
