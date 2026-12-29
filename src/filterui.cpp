#include "filterui.hpp"
#include "editor.hpp"
#include "migration.hpp"
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QTableWidget>
#include <QMessageBox>
#include <QLabel>
#include <QProgressDialog>
#include <QFutureWatcher>
#include <QPushButton>
#include <QFormLayout>
#include <QSplitter>
#include <QPlainTextEdit>
#include <QComboBox>
#include <QInputDialog>
#include <QTimer>
#include <QEventLoop>
#include <QtConcurrent/QtConcurrentRun>
#include <optional>
#include <exception>

namespace gg {
namespace {
class FilterUI { Q_DECLARE_TR_FUNCTIONS(FilterUI) };
// Work off the GUI thread. Keep the owning dialog and all references alive
// until completion, even when Esc is pressed or cancellation is requested.
template<class Fn> auto run(QWidget* parent,const QString& caption,Fn work) {
    using R=decltype(work(std::declval<Job&>()));
    Job job;
    std::optional<R> out;
    std::exception_ptr error;
    QProgressDialog progress(caption,FilterUI::tr("キャンセル"),0,0,parent);
    progress.setWindowTitle("GG-Mail");
    progress.setAutoClose(false);progress.setAutoReset(false);
    progress.setMinimumDuration(0);
    progress.setWindowModality(Qt::ApplicationModal);
    QTimer tick;
    QObject::connect(&progress,&QProgressDialog::canceled,&progress,[&]{job.cancel=true;});
    QObject::connect(&tick,&QTimer::timeout,&progress,[&]{
        auto max=job.total.load();
        if(max){progress.setMaximum(max);progress.setValue(job.count.load());}
    });
    QFutureWatcher<void> watcher;
    QEventLoop wait;
    QObject::connect(&watcher,&QFutureWatcher<void>::finished,&wait,&QEventLoop::quit);
    watcher.setFuture(QtConcurrent::run([&]{
        try {out.emplace(work(job));} catch(...) {error=std::current_exception();}
    }));
    tick.start(100);
    progress.show();
    if(!watcher.isFinished())wait.exec();
    watcher.waitForFinished();
    tick.stop();
    progress.reset();
    if(error)std::rethrow_exception(error);
    return std::move(*out);
}
QLabel* label(QString text) {
    auto l=new QLabel;
    l->setTextFormat(Qt::PlainText);l->setWordWrap(true);
    l->setText(text);return l;
}
bool ask(QWidget* parent,QString text) {
    QMessageBox question(QMessageBox::Question,"GG-Mail",{},QMessageBox::Yes|QMessageBox::Cancel,parent);
    question.setTextFormat(Qt::PlainText);question.setText(text);question.setDefaultButton(QMessageBox::Cancel);
    return question.exec()==QMessageBox::Yes;
}
void failed(QWidget* p) {
    QMessageBox::warning(p,"GG-Mail",FilterUI::tr("処理できません。元のメール、設定、移動先、アクセス権を確認して再試行してください。"));
}
bool verifyApply(QWidget* parent,const Account& a,const QString& id,bool uncertain) {
    using Status=generation::Result;
    const auto notSaved=FilterUI::tr("変更は保存されていません。条件を確認して再試行してください。");
    const auto unknown=FilterUI::tr("適用結果が不明です。コピーを再実行せず、結果を確認してください。");
    QMessageBox warning(QMessageBox::Warning,"GG-Mail",uncertain?unknown:notSaved,QMessageBox::NoButton,parent);
    warning.setObjectName("applyFailure");
    warning.setTextFormat(Qt::PlainText);
    warning.setTextInteractionFlags(Qt::TextSelectableByMouse|Qt::TextSelectableByKeyboard);
    warning.setInformativeText(FilterUI::tr("操作 ID %1").arg(id));
    auto hold=warning.addButton(FilterUI::tr("保留"),QMessageBox::RejectRole);
    auto verify=warning.addButton(FilterUI::tr("結果を確認"),QMessageBox::ActionRole);
    verify->setObjectName("verifyApply");
    warning.setDefaultButton(hold);warning.setEscapeButton(hold);
    warning.exec();
    if(warning.clickedButton()!=verify)return false;
    auto check=[&](bool complete=false,bool abort=false){
        try {
            return run(parent,FilterUI::tr("結果を確認"),[&](Job&){
                return a.verifyOperation(id,complete,abort);
            });
        }catch(...){return Status::Conflict;}
    };
    auto status=check();
    if(status==Status::Pending&&ask(parent,FilterUI::tr("準備中の操作を中止しますか？")))
        status=check(false,true);
    else if(status==Status::Uncertain)status=check(true);
    QString text;
    switch(status){
        case Status::Current:text=FilterUI::tr("保存済みです。現在この版が使われています。");break;
        case Status::Historical:text=FilterUI::tr("保存済みです。現在は別の版が使われています。");break;
        case Status::NotSaved:text=notSaved;break;
        default:text=FilterUI::tr("まだ結果を確定できません。保存先と履歴で確認してください。");break;
    }
    if(status==Status::NotSaved){
        QMessageBox choice(QMessageBox::Information,"GG-Mail",text,QMessageBox::NoButton,parent);
        auto close=choice.addButton(FilterUI::tr("保留"),QMessageBox::RejectRole);
        auto repeat=choice.addButton(FilterUI::tr("もう一度試行"),QMessageBox::ActionRole);
        repeat->setObjectName("repeatTrial");
        choice.setDefaultButton(close);choice.setEscapeButton(close);choice.exec();
        return choice.clickedButton()==repeat;
    }
    QMessageBox::information(parent,"GG-Mail",text);
    return false;
}
QString destinations(const Plan& p) {
    QStringList result;
    for(auto& o:p.copies)result<<displayFolder(o["folder"].toString());
    return result.join(" · ");
}
QString status(const Change& c){
    if(!c.plan.hold.isEmpty())return FilterUI::tr("保留");
    if(c.plan.hits.isEmpty())return FilterUI::tr("不一致");
    return changed(c)?FilterUI::tr("変更あり"):FilterUI::tr("一致・変更なし");
}
class ResultModel final: public QAbstractTableModel {
    const Preview& p;
    QStringList names{FilterUI::tr("結果"),FilterUI::tr("件名"),FilterUI::tr("一致したルール"),FilterUI::tr("現在"),FilterUI::tr("変更後"),FilterUI::tr("コピー先")};
public:
    explicit ResultModel(const Preview& p):p(p){}
    int rowCount(const QModelIndex& i={}) const override {return i.isValid()?0:int(p.items.size());}
    int columnCount(const QModelIndex& ={}) const override{return names.size();}
    QVariant headerData(int n, Qt::Orientation way,int role) const override{
        if(role==Qt::DisplayRole&&way==Qt::Horizontal)return names.value(n);
        return QAbstractTableModel::headerData(n,way,role);
    }
    QVariant data(const QModelIndex& i,int role) const override{
        if(!i.isValid()||role!=Qt::DisplayRole)return {};
        const auto& c=p.items.at(i.row());
        switch(i.column()){
        case 0:return status(c);
        case 1:return c.subject;
        case 2:return c.plan.hits.join(" · ");
        case 3:return describe(c.before);
        case 4:return c.plan.hold.isEmpty()?describe(c.plan.after):c.plan.hold;
        default:return destinations(c.plan);
        }
    }
};
void tableDefaults(QTableView* table){
    table->setSelectionBehavior(QAbstractItemView::SelectRows);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->setAlternatingRowColors(true);
    table->setWordWrap(false);
    table->verticalHeader()->hide();
    table->setShowGrid(false);
    table->horizontalHeader()->setStretchLastSection(true);
}
}
QString describe(const Obj& s) {
    QStringList fields{displayFolder(s["folder"].toString())};
    if(s.contains("read")) fields<<(s["read"].toBool()?FilterUI::tr("既読"):FilterUI::tr("未読"));
    if(s.contains("mark"))fields<<(s["mark"].toBool()?FilterUI::tr("マークあり"):FilterUI::tr("マークなし"));
    if(s.contains("color"))fields<<FilterUI::tr("色 %1").arg(s["color"].toString());
    if(s.contains("memo"))fields<<FilterUI::tr("メモ %1").arg(s["memo"].toString());
    return fields.join(" · ");
}
static void previewDialog(QWidget* parent,const Account& a,const Query& q,Obj book,bool allowApply,bool simulateAuto,bool& repeat) {
    if(book["rules"].toArray().isEmpty()){
        QMessageBox::information(parent,"GG-Mail",FilterUI::tr("先にルールを作成するか、秀丸メールから移行してください。"));return;
    }
    if(!allowApply)book.remove("bindings");
    if(simulateAuto){book["autoIn"]=true;book["autoOut"]=true;}
    auto p=run(parent,FilterUI::tr("メールを判定しています…"),[&](Job& job){return a.trial(q,book,job,simulateAuto);});
    if(p.cancelled)return;
    QDialog d(parent);d.resize(970,595);
    d.setWindowTitle(simulateAuto?FilterUI::tr("自動振り分けの試行"):FilterUI::tr("振り分け結果の確認"));
    auto layout=new QVBoxLayout(&d);
    layout->addWidget(label(pathString(a.account.filename())+"  /  "+displayFolder(q.folder)+
        (q.recursive?FilterUI::tr("（配下を含む）"):QString())));
    auto summary=label(FilterUI::tr("対象 %1 通　 一致 %2　 不一致 %3　 保留 %4　 変更予定 %5")
        .arg(p.items.size()).arg(p.matched).arg(p.items.size()-p.matched-p.held).arg(p.held).arg(p.changed));
    summary->setStyleSheet("font-size: 110%; font-weight: bold; padding: 6px 0;");layout->addWidget(summary);
    auto splitter=new QSplitter(Qt::Vertical);
    ResultModel model(p);
    auto table=new QTableView;table->setObjectName("previewTable");table->setModel(&model);tableDefaults(table);
    table->setColumnWidth(0,115);table->setColumnWidth(1,250);table->setColumnWidth(2,155);
    table->setColumnWidth(3,135);table->setColumnWidth(4,150);
    splitter->addWidget(table);
    auto detail=new QPlainTextEdit;detail->setReadOnly(true);splitter->addWidget(detail);
    splitter->setSizes({315,145});layout->addWidget(splitter,1);
    QObject::connect(table->selectionModel(),&QItemSelectionModel::currentRowChanged,&d,[&](const QModelIndex& i){
        if(!i.isValid())return;
        const auto& c=p.items.at(i.row());
        QStringList lines{c.subject,describe(c.before)+"   →   "+describe(c.plan.after)};
        for(const auto& copy:c.plan.copies)lines<<FilterUI::tr("コピー先")+"   "+describe(copy);
        lines<<c.plan.reasons;
        detail->setPlainText(lines.join('\n'));
    });
    if(!p.items.isEmpty())table->selectRow(0);
    auto buttons=new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setText(FilterUI::tr("閉じる"));
    if(allowApply&&!simulateAuto){
        auto apply=buttons->addButton(FilterUI::tr("変更を適用（%1 通）").arg(p.changed),QDialogButtonBox::AcceptRole);
        apply->setObjectName("applyPreview");apply->setAutoDefault(false);
        apply->setEnabled(p.changed>0);
        QObject::connect(buttons,&QDialogButtonBox::accepted,&d,&QDialog::accept);
    }
    QObject::connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    layout->addWidget(buttons);
    if(d.exec()!=QDialog::Accepted||!allowApply||simulateAuto||!p.changed)return;
    if(!ask(parent,FilterUI::tr("%1 通のローカル状態を変更します。直前の取り消し履歴は置き換わります。続けますか？").arg(p.changed)))return;
    Result result;
    try{
        result=run(parent,FilterUI::tr("変更を再確認して適用しています…"),[&](Job& job){return a.apply(p,job);});
    }catch(const registry::Error& error){
        repeat=verifyApply(parent,a,p.operationId,error.code==registry::Code::Uncertain);
        return;
    }catch(...){
        repeat=verifyApply(parent,a,p.operationId,false);
        return;
    }
    QMessageBox::information(parent,"GG-Mail",FilterUI::tr("適用 %1 通　 未処理 %2 通").arg(result.committed).arg(p.changed-result.committed));
}
void showPreview(QWidget* parent,const Account& a,const Query& q,Obj book,bool allowApply,bool simulateAuto) {
    // The query survives a failed write. Only an explicit request after
    // verified non-publication can start a fresh trial with a new operation.
    for(;;){
        bool repeat=false;
        previewDialog(parent,a,q,std::move(book),allowApply,simulateAuto,repeat);
        if(!repeat)return;
        book=a.book();
    }
}
void editRules(QWidget* parent,const Account& a,const Query& q,Obj book,const mail::Message* seed,const QString& dest) {
    auto approval=a.confirmChange();
    Editor e{pathString(a.account.filename()),a.folders().keys(),{},{}};
    e.trial=[&](QWidget* window,const Obj& candidate){
        try{
            QMessageBox mode(QMessageBox::Question,"GG-Mail",FilterUI::tr("試行する条件を選んでください。"),QMessageBox::Cancel,window);
            auto manual=mode.addButton(FilterUI::tr("手動で試行"),QMessageBox::AcceptRole);
            auto autoButton=mode.addButton(FilterUI::tr("自動で試行"),QMessageBox::ActionRole);
            mode.exec();
            const bool automatic=mode.clickedButton()==autoButton;
            if(!automatic&&mode.clickedButton()!=manual)return;
            showPreview(window,a,q,candidate,false,automatic);
        }catch(...){failed(window);}
    };
    e.createFolder=[&](const QString& name){
        try{a.createFolder(name);approval=a.confirmChange();return true;}catch(...){return false;}
    };
    if(!manage(parent,e,book,seed,dest))return;
    if(pending(book)){book["autoIn"]=false;book["autoOut"]=false;}
    if((book["autoIn"].toBool()||book["autoOut"].toBool()) &&
        !ask(parent,FilterUI::tr("保存したルールを、選択した方向の新着・送信確定イベントに自動適用しますか？ 過去のメールには適用しません。")))return;
    a.save(book,{},approval);
}
void undo(QWidget* parent,const Account& a) {
    const auto confirmed=a.confirmUndo();
    if(!confirmed.available()){
        QMessageBox::information(parent,"GG-Mail",FilterUI::tr("取り消せる振り分けはありません。"));return;
    }
    if(!ask(parent,FilterUI::tr("このアカウントで最後に行った振り分けを取り消しますか？")))return;
    try{a.undo(confirmed);}
    catch(const registry::Error& error){
        if(error.code!=registry::Code::Conflict&&error.code!=registry::Code::Reconfirm)throw;
        QMessageBox::warning(parent,"GG-Mail",FilterUI::tr("振り分け履歴が変わりました。最新の内容を確認してから取り消してください。"));
    }
}
void restore(QWidget* parent,const Account& a){
    const auto approval=a.confirmChange();
    const auto history=run(parent,FilterUI::tr("過去の設定を復元"),[&](Job& job){
        auto list=a.ruleVersions();
        if(job.cancel)list.clear();
        return list;
    });
    if(history.isEmpty())return;
    if(history.size()<2){
        QMessageBox::information(parent,"GG-Mail",FilterUI::tr("復元できる過去の設定はありません。"));return;
    }
    constexpr qsizetype page=50;
    qsizetype first=1;
    while(first<history.size()){
        const auto last=std::min(first+page,history.size());
        QStringList choices;
        for(auto i=first;i<last;++i){
            const auto& entry=history.at(i);
            choices<<FilterUI::tr("%1　%2 件　%3").arg(entry.time).arg(entry.count).arg(entry.id);
        }
        const auto previous=FilterUI::tr("前の50件"),next=FilterUI::tr("次の50件");
        if(first>1)choices<<previous;
        if(last<history.size())choices<<next;
        bool ok=false;
        auto selected=QInputDialog::getItem(parent,FilterUI::tr("過去の設定を復元"),
            FilterUI::tr("保存日時（UTC）・ルール数・版"),choices,0,false,&ok);
        if(!ok)return;
        if(selected==previous){first-=page;continue;}
        if(selected==next){first+=page;continue;}
        const auto id=history.at(first+choices.indexOf(selected)).id;
        const auto old=a.book(id);
        const auto targets=old["bindings"].toObject().keys();
        QStringList lines;
        if(!targets.isEmpty()){
            const auto folders=a.folders();
            lines<<FilterUI::tr("現在の移動先とコピー先を確認してください。");
            for(const auto& target:targets){
                registry::require(folders.contains(target),registry::Code::Reconfirm);
                lines<<displayFolder(target)+"  "+folders[target].toString();
            }
        }
        lines<<FilterUI::tr("自動実行をオフにして復元します。適用済みのメールは移動しません。続けますか？");
        if(ask(parent,lines.join('\n')))
            a.save(Obj{{"version",history.first().id}},id,approval);
        return;
    }
}
namespace {
QString summaryOf(const Obj& r) {
    if(r.isEmpty())return "—";
    return r["name"].toString()+"   "+(r["error"].toString().isEmpty()?ruleSummary(r):r["error"].toString());
}
bool resolve(QWidget* parent,Obj& r,const Account& account) {
    auto list=r["actions"].toArray();
    for(int i=0;i<list.size();++i){
        auto a=list.at(i).toObject();
        if(!a.contains("target"))continue;
        QStringList paths=account.folders().keys();
        auto index=paths.indexOf(a["value"].toString());
        paths.prepend(FilterUI::tr("新しいフォルダを作成…"));
        bool ok=false;
        QInputDialog choose(parent);
        choose.setWindowTitle(FilterUI::tr("フォルダの対応付け"));
        choose.setComboBoxItems(paths);
        choose.setTextValue(paths.at(index<0?1:index+1));
        choose.setLabelText(FilterUI::tr("移行元の指定　%1").arg(a["target"].toString().toHtmlEscaped()));
        if(!choose.exec())return false;
        auto where=choose.textValue();
        if(where==paths.front()){
            where=QInputDialog::getText(parent,FilterUI::tr("フォルダの作成"),FilterUI::tr("既存の親を含むパス"),
                                         QLineEdit::Normal,"受信/",&ok);
            if(!ok||!ask(parent,FilterUI::tr("ローカルフォルダ「%1」を作成しますか？").arg(where)))return false;
            account.createFolder(where);
        }
        a["value"]=where;list[i]=a;
    }
    r["actions"]=list;r.remove("unresolved");r.remove("error");
    auto why=validate(r,account.folders().keys());
    if(!why.isEmpty())r["error"]=why;
    return true;
}
void reviewImport(QWidget* parent,const Account& a,const Query& q,Migration& m) {
    if(m.identical) {
        QMessageBox::information(parent,"GG-Mail",FilterUI::tr("同じ設定を取り込み済みです。既存の編集を維持し、追加は行いません。"));return;
    }
    QDialog d(parent);
    d.setWindowTitle(FilterUI::tr("振り分けルールの移行を確認"));
    d.resize(985,640);
    auto layout=new QVBoxLayout(&d);
    auto count=label({});layout->addWidget(count);
    auto table=new QTableWidget(m.rows.size(),5);table->setObjectName("migrationTable");tableDefaults(table);
    table->setHorizontalHeaderLabels({FilterUI::tr("行"),FilterUI::tr("状態"),FilterUI::tr("採用する設定"),FilterUI::tr("現在の設定"),FilterUI::tr("今回の設定")});
    table->setColumnWidth(0,52);table->setColumnWidth(1,110);table->setColumnWidth(2,150);table->setColumnWidth(3,230);
    auto detail=new QPlainTextEdit;detail->setReadOnly(true);
    auto split=new QSplitter(Qt::Vertical);split->addWidget(table);split->addWidget(detail);split->setSizes({315,150});
    layout->addWidget(split,1);
    auto buttons=new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(FilterUI::tr("キャンセル"));
    auto mapping=buttons->addButton(FilterUI::tr("移動先の指定…"),QDialogButtonBox::ActionRole);
    auto trial=buttons->addButton(FilterUI::tr("メールで試行…"),QDialogButtonBox::ActionRole);
    auto save=buttons->addButton(FilterUI::tr("設定を取り込む…"),QDialogButtonBox::AcceptRole);
    save->setObjectName("saveMigration");
    layout->addWidget(label(FilterUI::tr("設定のみを保存します。受信時・送信後の自動実行はオフになります。")));
    layout->addWidget(buttons);
    auto update=[&]{
        int pending=0,unsupported=0,conflict=0,deleted=0,ready=0;
        for(auto& r:m.rows) {
            if(!r.choice)++conflict;
            if(r.incoming.isEmpty())++deleted;
            else if(r.incoming["unresolved"].toBool())++pending;
            else if(!r.incoming["error"].toString().isEmpty())++unsupported;
            else ++ready;
        }
        count->setText(FilterUI::tr("%1　%2　 変換可 %3　対応待ち %4　未対応 %5　削除候補 %6　未選択 %7")
            .arg(pathString(a.account.filename()),m.encoding).arg(ready).arg(pending).arg(unsupported).arg(deleted).arg(conflict));
        trial->setEnabled(!conflict);save->setEnabled(!conflict);
        int i=table->currentRow();mapping->setEnabled(false);
        if(i<0)return;
        const auto& r=m.rows.at(i);
        QStringList lines{FilterUI::tr("前回")+ "   "+summaryOf(r.old),FilterUI::tr("現在の設定")+"   "+summaryOf(r.local),
            FilterUI::tr("今回の設定")+"   "+summaryOf(r.incoming),r.incoming["raw"].toString()};
        detail->setPlainText(lines.join('\n'));
        for(auto v:r.incoming["actions"].toArray())
            if(v.toObject().contains("target"))mapping->setEnabled(true);
    };
    auto populate=[&](int i){
        const auto& r=m.rows.at(i);
        const auto& obj=r.incoming;
        QString status;
        if(obj.isEmpty())status=FilterUI::tr("削除候補");
        else if(obj["unresolved"].toBool())status=FilterUI::tr("要確認");
        else if(!obj["error"].toString().isEmpty())status=FilterUI::tr("未対応");
        else if(r.old.isEmpty())status=FilterUI::tr("追加");
        else status=r.old["raw"]==obj["raw"]?FilterUI::tr("同一"):FilterUI::tr("変更");
        table->setItem(i,0,new QTableWidgetItem(QString::number(obj["line"].toInt())));
        table->setItem(i,1,new QTableWidgetItem(status));
        table->setItem(i,3,new QTableWidgetItem(summaryOf(r.local)));
        table->setItem(i,4,new QTableWidgetItem(summaryOf(obj)));
        auto choices=new QComboBox;
        choices->addItems({FilterUI::tr("要選択"),obj.isEmpty()?FilterUI::tr("削除する"):FilterUI::tr("今回の設定"),
                           r.local.isEmpty()?FilterUI::tr("追加しない"):FilterUI::tr("現在を維持")});
        choices->setCurrentIndex(r.choice);
        QObject::connect(choices,&QComboBox::currentIndexChanged,&d,[&,i](int index){m.rows[i].choice=index;update();});
        table->setCellWidget(i,2,choices);
    };
    for(int i=0;i<m.rows.size();++i)populate(i);
    QObject::connect(table,&QTableWidget::currentCellChanged,&d,update);
    table->selectRow(0);update();
    QObject::connect(mapping,&QPushButton::clicked,&d,[&]{
        try{
            const auto i=table->currentRow(); if(i<0)return;
            auto& r=m.rows[i];
            if(resolve(&d,r.incoming,a)){r.choice=1;populate(i);update();}
        }catch(...){failed(&d);}
    });
    QObject::connect(trial,&QPushButton::clicked,&d,[&]{
        try{showPreview(&d,a,q,m.candidate(),false);}catch(...){failed(&d);}
    });
    QObject::connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    std::shared_ptr<const Approval> approval;
    QObject::connect(save,&QPushButton::clicked,&d,[&]{
        try{approval=a.confirmChange();}catch(...){failed(&d);return;}
        if(ask(&d,FilterUI::tr("%1 に設定を保存しますか？ 保留中のルールは実行されません。").arg(pathString(a.account.filename()))))d.accept();
    });
    if(!d.exec())return;
    auto settings=m.candidate();
    a.save(settings,{},approval);
    QMessageBox::information(parent,"GG-Mail",FilterUI::tr("保存しました。必要に応じて「ルール管理」で自動実行を有効にしてください。"));
}
}
void migrate(QWidget* parent,const Account& active,const Query& q,QString path) {
    auto input=run(parent,FilterUI::tr("振り分け設定を検査しています…"),[&](Job& job){
        auto data=sources(path);if(job.cancel)data.clear();return data;
    });
    if(input.isEmpty()){
        QMessageBox::information(parent,"GG-Mail",FilterUI::tr("移行できる設定が見つからないか、検査が取り消されました。"));
        return;
    }
    QDialog d(parent);d.setWindowTitle(FilterUI::tr("秀丸メールから移行"));d.resize(650,260);
    auto layout=new QFormLayout(&d);
    auto from=new QComboBox;auto to=new QComboBox;auto encoding=new QComboBox;
    from->setObjectName("sourceAccount");to->setObjectName("targetAccount");
    layout->addRow(FilterUI::tr("移行元"),from);
    layout->addRow(FilterUI::tr("移行先"),to);
    layout->addRow(FilterUI::tr("文字コード"),encoding);
    encoding->addItems({FilterUI::tr("自動検出"),"UTF-8","CP932"});
    QStringList accounts;
    std::vector<AccountReference> targets;
    for(const auto& box:active.locator->list()){
        if(!box.writable||box.needsReview)continue;
        const auto name=pathString(box.account.filename());
        if(accounts.contains(name))continue;
        try{targets.push_back(Account::listEntry(box,active.locator).first);}
        catch(const registry::Error& e){
            if(e.code==registry::Code::Permission||e.code==registry::Code::Reconfirm)continue;
            throw;
        }
        accounts<<name;
    }
    to->addItem(FilterUI::tr("アカウントを選択"));to->addItems(accounts);
    int first=-1;
    for(auto& source:input){
        auto title=source.account.isEmpty()?"filter.txt":source.account;
        if(!source.error.isEmpty())title+="   "+source.error;
        else if(source.bytes.isEmpty())title+="   "+FilterUI::tr("空");
        else {
            title+=FilterUI::tr("   %1 バイト").arg(source.bytes.size());
            if(first<0||source.account==pathString(active.account.filename()))first=from->count();
        }
        from->addItem(title);
    }
    auto info=label({});layout->addRow(info);
    auto buttons=new QDialogButtonBox(QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Cancel)->setText(FilterUI::tr("キャンセル"));
    auto inspect=buttons->addButton(FilterUI::tr("解析して確認"),QDialogButtonBox::AcceptRole);
    inspect->setObjectName("inspectMigration");
    layout->addRow(buttons);
    auto update=[&]{
        const auto& s=input.at(from->currentIndex());
        inspect->setEnabled(!s.bytes.isEmpty()&&s.error.isEmpty()&&to->currentIndex()>0);
        info->setText(!s.error.isEmpty()?s.error:s.bytes.isEmpty()?FilterUI::tr("設定は空です。移行先のルールは変更しません。"):
            FilterUI::tr("ルールだけを移行します。メール・添付ファイルはそのままです。"));
    };
    auto select=[&]{
        auto name=input.at(from->currentIndex()).account;
        to->setCurrentIndex(name.isEmpty()?0:accounts.indexOf(name)+1);
        update();
    };
    QObject::connect(from,&QComboBox::currentIndexChanged,&d,select);
    QObject::connect(to,&QComboBox::currentIndexChanged,&d,update);
    from->setCurrentIndex(std::max(first,0));select();
    QObject::connect(buttons,&QDialogButtonBox::accepted,&d,&QDialog::accept);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&d,&QDialog::reject);
    while(d.exec()){
        auto src=input.at(from->currentIndex());
        // A single file carries no source name. Bind to the chosen account so
        // a later import via the matching archive cannot duplicate the rules.
        if(src.account.isEmpty())src.account=to->currentText();
        const auto& target=targets.at(std::size_t(to->currentIndex()-1));
        // The active account and a matching migration target must share only
        // their already-checked selection. Its own exclusive first creation can
        // then be carried back to the caller without adopting another creator.
        std::shared_ptr<Account> selected;
        if(target.storage.account==active.account){
            registry::require(active.reference()==target,registry::Code::Reconfirm);
            selected=std::make_shared<Account>(active);
        }else selected=std::make_shared<Account>(target,active.locator);
        const auto& account=*selected;
        auto parsed=run(parent,FilterUI::tr("ルールを解析しています…"),[&,codec=encoding->currentIndex()?encoding->currentText():QString()](Job& job){
            auto out=parse(src.bytes,account.folders().keys(),codec);
            if(job.cancel)out.rules={};
            return out;
        });
        if(!parsed.error.isEmpty()||parsed.ambiguous||parsed.rules.isEmpty()){
            info->setText(parsed.ambiguous?FilterUI::tr("判別できません。文字コードを指定してください。"):
                !parsed.error.isEmpty()?parsed.error:FilterUI::tr("有効な入力がありません。"));continue;
        }
        auto names=account.folders().keys();
        mail::ensure(!names.isEmpty());
        for(int i=0;i<parsed.rules.size();++i) {
            auto r=parsed.rules.at(i).toObject();
            auto why=validate(r,names);
            if(!why.isEmpty()){r["error"]=why;parsed.rules[i]=r;}
        }
        Migration migration(account.book(),src,parsed);
        auto query=account.account==active.account?q:Query{names.contains("受信")?"受信":names.first()};
        reviewImport(parent,account,query,migration);
        return;
    }
}
} // namespace gg
