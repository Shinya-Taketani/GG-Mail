#include "editor.hpp"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QDialogButtonBox>
#include <QHeaderView>
#include <QInputDialog>
#include <QLabel>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QSplitter>
#include <QToolButton>
#include <QTreeWidget>
#include <QVBoxLayout>

namespace gg {
namespace {
using Options = QList<QPair<QString, QString>>;

Options fields() {
    return {{"from",QCoreApplication::translate("Filters", "差出人")},
            {"reply-to",QCoreApplication::translate("Filters", "返信先")},
            {"to",QCoreApplication::translate("Filters", "宛先")},
            {"cc","Cc"},
            {"bcc","Bcc"},
            {"subject",QCoreApplication::translate("Filters", "件名")},
            {"header",QCoreApplication::translate("Filters", "ヘッダー")},
            {"body",QCoreApplication::translate("Filters", "本文")},
            {"bodyPlain",QCoreApplication::translate("Filters", "本文（引用を除く）")},
            {"attachment",QCoreApplication::translate("Filters", "添付名")},
            {"extension",QCoreApplication::translate("Filters", "拡張子")},
            {"date",QCoreApplication::translate("Filters", "日時")},
            {"size",QCoreApplication::translate("Filters", "サイズ（バイト）")},
            {"read",QCoreApplication::translate("Filters", "既読")},
            {"mark",QCoreApplication::translate("Filters", "マーク")},
            {"color",QCoreApplication::translate("Filters", "色")}};
}
Options comparators(const QString& f) {
    if (f=="mark" || f=="read") return {{"eq","="}};
    if (f=="date" || f=="size")
        return {{"eq","="},{"lt","<"},{"le","≤"},{"gt",">"},{"ge","≥"}};
    return {{"contains",QCoreApplication::translate("Filters", "を含む")},
            {"eq",QCoreApplication::translate("Filters", "完全一致")},
            {"starts",QCoreApplication::translate("Filters", "で始まる")},
            {"ends",QCoreApplication::translate("Filters", "で終わる")},
            {"regex",QCoreApplication::translate("Filters", "正規表現")}};
}
Options actionTypes() {
    return {{"move",QCoreApplication::translate("Filters", "移動")},
            {"copy",QCoreApplication::translate("Filters", "コピー")},
            {"read",QCoreApplication::translate("Filters", "既読状態")},
            {"mark",QCoreApplication::translate("Filters", "マーク")},
            {"color",QCoreApplication::translate("Filters", "色")},
            {"memo",QCoreApplication::translate("Filters", "メモ")}};
}
Options flags(const QString& key) {
    if (key=="read") return {{"1",QCoreApplication::translate("Filters", "既読")},
                             {"0",QCoreApplication::translate("Filters", "未読")}};
    return {{"1",QCoreApplication::translate("Filters", "付ける")},
            {"0",QCoreApplication::translate("Filters", "外す")}};
}
Options directions() {
    return {{"in",QCoreApplication::translate("Filters", "受信メール")},
            {"out",QCoreApplication::translate("Filters", "送信")},
            {"both",QCoreApplication::translate("Filters", "送受信")}};
}
Options modes() {
    return {{"both",QCoreApplication::translate("Filters", "自動・手動")},
            {"auto",QCoreApplication::translate("Filters", "自動のみ")},
            {"manual",QCoreApplication::translate("Filters", "手動のみ")}};
}
QString s(const Obj& o,const char* k) { return o.value(k).toString(); }
bool b(const Obj& o,const char* k) { return o.value(k).toBool(); }
QString lookup(const Options& opts,const QString& key) {
    for (auto& p:opts) if (p.first==key) return p.second;
    return key;
}
QString folderLabel(const QString& path) {
    const auto base=path.section('/',0,0);
    QString prefix=lookup({{"受信",QCoreApplication::translate("Filters", "受信")},
                           {"送信済み",QCoreApplication::translate("Filters", "送信済み")},
                           {"草稿",QCoreApplication::translate("Filters", "草稿")},
                           {"未送信",QCoreApplication::translate("Filters", "未送信")},
                           {"ゴミ箱",QCoreApplication::translate("Filters", "ゴミ箱")},
                           {"User",QCoreApplication::translate("Filters", "ユーザーフォルダ")}},base);
    return prefix+path.mid(base.size());
}
QString describeCondition(const Obj& node,int level=0) {
    if (level>7) return QCoreApplication::translate("Filters", "保留");
    QString result;
    const bool any=node.contains("any");
    if (any || node.contains("all")) {
        QStringList parts;
        for (auto v:node[any?"any":"all"].toArray()) parts << describeCondition(v.toObject(),level+1);
        result="("+parts.join(any?" OR ":" AND ")+")";
    } else {
        const auto field=s(node,"field");
        const auto label=field=="header" ? s(node,"name") : lookup(fields(),field);
        const auto value=s(node,"value");
        const auto detail=(field=="read" || field=="mark") ? lookup(flags(field),value) : "“"+value+"”";
        result=label+" "+lookup(comparators(field),s(node,"op"))+" "+detail;
        if (b(node,"case")) result+=" · "+QCoreApplication::translate("Filters", "大小文字を区別");
    }
    return b(node,"not") ? "NOT "+result : result;
}
QString describeActions(const Obj& rule) {
    QStringList parts;
    for (const auto a:rule["actions"].toArray()) {
        const auto obj=a.toObject();
        const auto type=s(obj,"type"), value=s(obj,"value");
        QString detail=lookup(actionTypes(),type)+"  ";
        if (type=="read" || type=="mark") detail+=lookup(flags(type),value);
        else if (type=="move" || type=="copy") detail+=folderLabel(value);
        else detail+=value;
        if (b(obj,"before")) detail+=" ("+QCoreApplication::translate("Filters", "変更前")+")";
        parts << detail;
    }
    return parts.join("  /  ");
}
QString flow(const Obj& rule) { return b(rule,"next") ? QCoreApplication::translate("Filters", "継続") : QCoreApplication::translate("Filters", "停止"); }

void fill(QComboBox *box,const Options& opts,const QString& value) {
    QSignalBlocker mute(box);
    box->clear();
    for (const auto& [key,label]:opts) box->addItem(label,key);
    box->setCurrentIndex(box->findData(value));
}
QComboBox* combo(const QString& name,const Options& opts={},const QString& value={}) {
    auto* box=new QComboBox;
    box->setObjectName(name);
    box->setSizePolicy(QSizePolicy::MinimumExpanding,QSizePolicy::Fixed);
    fill(box,opts,value);
    return box;
}
QString value(const QComboBox* c) { return c->currentData().toString(); }
QPushButton* button(const QString& name,const QString& label) {
    auto* item=new QPushButton(label);
    item->setObjectName(name);
    item->setAutoDefault(false);
    return item;
}
QLabel* plain(const QString& text) {
    auto* item=new QLabel(text);
    item->setTextFormat(Qt::PlainText);
    return item;
}
QHBoxLayout* row(QBoxLayout* parent) {
    auto* r=new QHBoxLayout;
    parent->addLayout(r);
    return r;
}
QVBoxLayout* list(QBoxLayout* parent,int stretch) {
    auto* scroll=new QScrollArea;
    scroll->setWidgetResizable(true);
    auto* body=new QWidget;
    scroll->setWidget(body);
    auto* items=new QVBoxLayout(body);
    items->setAlignment(Qt::AlignTop);
    parent->addWidget(scroll,stretch);
    return items;
}
void addRemove(QWidget* item,QBoxLayout* layout,QBoxLayout* parent) {
    auto* remove=new QToolButton;
    remove->setObjectName("removeItem");
    remove->setIcon(item->style()->standardIcon(QStyle::SP_DialogDiscardButton));
    remove->setToolTip(QCoreApplication::translate("Filters", "この行を削除"));
    remove->setAccessibleName(remove->toolTip());
    layout->addWidget(remove);
    QObject::connect(remove,&QToolButton::clicked,item,[=]{
        parent->removeWidget(item);
        item->hide();
        item->setParent(nullptr);
        item->deleteLater();
    });
}
Obj leaf(const QString& field="from",const QString& term={}) {
    return {{"field",field},{"op","contains"},{"value",term}};
}

// Rebuild JSON from visual order, retaining any source metadata.
class Condition final:public QFrame {
    Obj base;
    QCheckBox *negate=nullptr, *caseSensitive=nullptr;
    QComboBox *join=nullptr, *field=nullptr, *op=nullptr, *flag=nullptr;
    QLineEdit *header=nullptr, *term=nullptr;
    QVBoxLayout *items=nullptr;
    void selectField(const QString& operation,const QString& flagValue) {
        const QString key=value(field);
        bool boolean=key=="read" || key=="mark";
        bool number=key=="size" || key=="date";
        header->setVisible(key=="header");
        caseSensitive->setVisible(!boolean && !number);
        term->setVisible(!boolean);
        term->setPlaceholderText(key=="date"?"YYYY-MM-DD":key=="size"?"1024":
                                 key=="color"?"#2277aa":QCoreApplication::translate("Filters", "比較する値"));
        flag->setVisible(boolean);
        fill(flag,flags(key),flagValue);
        const auto choices=comparators(key);
        fill(op,choices,operation.isEmpty()?choices.front().first:operation);
    }
public:
    Condition(QVBoxLayout* parent,const Obj& data,int level) : base(data) {
        parent->addWidget(this);
        auto* layout=new QVBoxLayout(this);
        auto* line=row(layout);
        negate=new QCheckBox(QCoreApplication::translate("Filters", "否定"));
        negate->setChecked(b(data,"not"));
        if (data.contains("all") || data.contains("any")) {
            const QString kind=data.contains("all")?"all":"any";
            setFrameShape(level?QFrame::StyledPanel:QFrame::NoFrame);
            layout->setContentsMargins(level?9:0,3,level?3:0,3);
            join=combo("conditionJoin",{{"all",QCoreApplication::translate("Filters", "すべてに一致（AND）")},{"any",QCoreApplication::translate("Filters", "いずれかに一致（OR）")}},kind);
            auto* add=button("addCondition",QCoreApplication::translate("Filters", "条件を追加"));
            auto* group=button("addGroup",QCoreApplication::translate("Filters", "グループを追加"));
            group->setEnabled(level<6);
            line->addWidget(join);
            line->addWidget(negate);
            line->addStretch();
            line->addWidget(add);
            line->addWidget(group);
            items=new QVBoxLayout;
            layout->addLayout(items);
            for (auto v:data[kind].toArray()) new Condition(items,v.toObject(),level+1);
            connect(add,&QPushButton::clicked,this,[this,level]{new Condition(items,leaf(),level+1);});
            connect(group,&QPushButton::clicked,this,[this,level]{
                new Condition(items,{{"any",Arr{leaf()}}},level+1);
            });
        } else {
            layout->setContentsMargins(0,1,0,1);
            field=combo("conditionField",fields(),s(data,"field"));
            header=new QLineEdit(s(data,"name"));
            header->setPlaceholderText("To:/Cc:");
            op=combo("conditionOp");
            flag=combo("conditionFlag");
            term=new QLineEdit; term->setMaxLength(65536); term->setText(s(data,"value"));
            term->setObjectName("conditionValue");
            caseSensitive=new QCheckBox(QCoreApplication::translate("Filters", "大小文字を区別"));
            caseSensitive->setChecked(b(data,"case"));
            line->addWidget(field);
            line->addWidget(header,1);
            line->addWidget(negate);
            line->addWidget(op);
            line->addWidget(flag);
            line->addWidget(term,3);
            line->addWidget(caseSensitive);
            selectField(s(data,"op"),s(data,"value"));
            connect(field,&QComboBox::currentIndexChanged,this,[this]{selectField({},"1");});
        }
        if (level) addRemove(this,line,parent);
    }
    Obj json() const {
        Obj result=base;
        if (join) {
            result.remove("any");
            result.remove("all");
            Arr children;
            for (int i=0;i<items->count();++i)
                children.append(static_cast<Condition*>(items->itemAt(i)->widget())->json());
            result[value(join)]=children;
            if (base.contains("_single") && children.size()==1 && !negate->isChecked())
                return children[0].toObject();
            result.remove("_single");
        } else {
            result["field"]=value(field);
            result["op"]=value(op);
            if (value(field)=="header") result["name"]=header->text().trimmed();
            else result.remove("name");
            result["value"]=flag->isHidden()?term->text():value(flag);
            const bool sensitive=!caseSensitive->isHidden() && caseSensitive->isChecked();
            if (sensitive || result.contains("case")) result["case"]=sensitive;
        }
        if (negate->isChecked() || result.contains("not")) result["not"]=negate->isChecked();
        return result;
    }
};

Options folderOptions(const Editor& editor) {
    Options opts;
    for (const QString& path:editor.folders) opts.append({path,folderLabel(path)});
    return opts;
}
class Action final:public QWidget {
    Editor& editor;
    Obj base;
    QComboBox *type,*option;
    QLineEdit *term;
    QCheckBox *before;
    QPushButton *add;
    void selectType(const QString& current) {
        const auto key=value(type);
        bool folder=key=="move" || key=="copy";
        bool boolean=key=="read" || key=="mark";
        bool text=!folder && !boolean;
        before->setVisible(key=="copy");
        add->setVisible(folder && bool(editor.createFolder));
        term->setVisible(text);
        term->setPlaceholderText(key=="color"?"#2277aa":QCoreApplication::translate("Filters", "メモ"));
        option->setVisible(!text);
        if (folder) {
            fill(option,folderOptions(editor),current);
            option->setPlaceholderText(QCoreApplication::translate("Filters", "フォルダを選択"));
        } else if (boolean) fill(option,flags(key),current.isEmpty()?"1":current);
        add->setEnabled(folder && !value(option).isEmpty());
    }
    void create() {
        bool ok=false;
        auto name=QInputDialog::getText(this,QCoreApplication::translate("Filters", "新しいフォルダ"),QCoreApplication::translate("Filters", "選択したフォルダの下に作成"),
                                       QLineEdit::Normal,{},&ok).trimmed();
        if (!ok || name.isEmpty()) return;
        auto path=value(option)+"/"+name;
        if (name=="." || name==".." || name.contains('/') || name.contains('\\')
            || editor.folders.contains(path) || !editor.createFolder(path)) {
            QMessageBox::warning(this,QCoreApplication::translate("Filters", "新しいフォルダ"),QCoreApplication::translate("Filters", "フォルダ名と保存先を確認してください。"));
            return;
        }
        if (!editor.folders.contains(path)) editor.folders.append(path);
        // Keep all folder choosers in the same dialog in sync.
        for (auto* box:window()->findChildren<QComboBox*>("actionValue"))
            if (box->property("isFolder").toBool()) {
                const auto previous=box==option ? path : value(box);
                fill(box,folderOptions(editor),previous);
            }
    }
public:
    Action(QVBoxLayout* parent,Editor& context,const Obj& data) : editor(context),base(data) {
        parent->addWidget(this);
        auto* line=new QHBoxLayout(this);
        line->setContentsMargins(0,1,0,1);
        type=combo("actionType",actionTypes(),s(data,"type"));
        option=combo("actionValue");
        option->setMinimumContentsLength(14);
        option->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
        add=button("newFolder",QCoreApplication::translate("Filters", "新しいフォルダ"));
        before=new QCheckBox(QCoreApplication::translate("Filters", "変更前にコピー"));
        before->setChecked(b(data,"before"));
        term=new QLineEdit;
        term->setMaxLength(65536);
        if (value(type)=="memo" || value(type)=="color") term->setText(s(data,"value"));
        line->addWidget(type);
        line->addWidget(option,2);
        line->addWidget(add);
        line->addWidget(term,2);
        line->addWidget(before);
        addRemove(this,line,parent);
        connect(type,&QComboBox::currentIndexChanged,this,[this]{
            const auto key=value(type);
            bool path=key=="move" || key=="copy";
            const QString old=option->property("isFolder").toBool() && path ? value(option) : QString();
            option->setProperty("isFolder",path);
            selectType(old);
        });
        connect(option,&QComboBox::currentIndexChanged,this,[this]{add->setEnabled(!value(option).isEmpty());});
        connect(add,&QPushButton::clicked,this,&Action::create);
        option->setProperty("isFolder",value(type)=="move" || value(type)=="copy");
        selectType(s(data,"value"));
    }
    Obj json() const {
        Obj out=base;
        out["type"]=value(type);
        out["value"]=term->isHidden()?value(option):term->text();
        if (value(type)=="copy") out["before"]=before->isChecked();
        else out.remove("before");
        if (s(out,"type")!=s(base,"type")) out.remove("target");
        return out;
    }
};

QString fromMessage(const mail::Message& m,const QString& field) {
    if (field=="subject") return QString::fromStdString(m.subject);
    if (field=="to") return QString::fromStdString(m.to);
    if (field=="from") return QString::fromStdString(m.from);
    for (const auto& [k,v]:m.headers) if (k=="reply-to") return QString::fromStdString(v);
    return {};
}

Obj makeRule(const mail::Message* seed,const QString& destination) {
    const QString sender=seed?fromMessage(*seed,"from"):QString();
    Obj action=destination.isEmpty()?Obj{{"type","mark"},{"value","1"}}
                                   :Obj{{"type","move"},{"value",destination}};
    return {{"id",uuid()},{"name",sender.left(512)},{"enabled",true},{"next",false},
            {"direction",seed&&seed->outgoing?"out":"in"},{"mode","both"},
            {"condition",leaf("from",sender)},{"actions",Arr{action}}};
}

bool editRule(QWidget* parent,Editor& editor,Obj& rule,const mail::Message* seed) {
    QDialog dialog(parent);
    dialog.setObjectName("ruleEditor");
    dialog.setWindowTitle(QCoreApplication::translate("Filters", "振り分けルールの編集"));
    dialog.resize(840,555);
    auto* layout=new QVBoxLayout(&dialog);
    auto* top=row(layout);
    auto* name=new QLineEdit(s(rule,"name"));
    name->setMaxLength(512);
    name->setObjectName("ruleName");
    name->setPlaceholderText(QCoreApplication::translate("Filters", "ルール名"));
    auto* enabled=new QCheckBox(QCoreApplication::translate("Filters", "有効"));
    enabled->setChecked(b(rule,"enabled"));
    auto* direction=combo("ruleDirection",directions(),s(rule,"direction"));
    auto* mode=combo("ruleMode",modes(),s(rule,"mode"));
    top->addWidget(plain(QCoreApplication::translate("Filters", "ルール名")));
    top->addWidget(name,3);
    top->addWidget(direction);
    top->addWidget(mode);
    top->addWidget(enabled);
    auto* labels=row(layout);
    labels->addWidget(plain(QCoreApplication::translate("Filters", "条件")));
    labels->addStretch();
    Obj root=rule["condition"].toObject();
    if (!root.contains("all") && !root.contains("any"))
        root=Obj{{"all",Arr{root}},{"_single",true}};
    auto* area=list(layout,3);
    auto* expression=new Condition(area,root,0);
    if (seed) {
        auto* preset=combo("messageField");
        for (const auto& key:QStringList{"from","reply-to","to","subject"}) {
            auto v=fromMessage(*seed,key);
            if (!v.isEmpty()) preset->addItem(lookup(fields(),key),key);
        }
        auto* use=button("useField",QCoreApplication::translate("Filters", "選択メールから入力"));
        preset->setSizePolicy(QSizePolicy::Preferred,QSizePolicy::Fixed);
        labels->addWidget(preset);
        labels->addWidget(use);
        use->setEnabled(preset->count()>0);
        QObject::connect(use,&QPushButton::clicked,&dialog,[preset,seed,expression,name,&rule]{
            const auto key=value(preset);
            const auto v=fromMessage(*seed,key);
            // Use the selected header as the first comparison.
            auto* f=expression->findChild<QComboBox*>("conditionField");
            auto* t=expression->findChild<QLineEdit*>("conditionValue");
            if (!f || !t) {
                expression->findChild<QPushButton*>("addCondition")->click();
                f=expression->findChild<QComboBox*>("conditionField");
                t=expression->findChild<QLineEdit*>("conditionValue");
            }
            f->setCurrentIndex(f->findData(key));
            t->setText(v);
            if (name->text().isEmpty() || name->text()==s(rule,"name")) name->setText(v.left(512));
        });
    }
    auto* section=row(layout);
    section->addWidget(plain(QCoreApplication::translate("Filters", "動作")));
    section->addStretch();
    auto* add=button("addAction",QCoreApplication::translate("Filters", "動作を追加"));
    section->addWidget(add);
    auto* actionList=list(layout,2);
    for (auto action:rule["actions"].toArray()) new Action(actionList,editor,action.toObject());
    QObject::connect(add,&QPushButton::clicked,&dialog,[&]{
        new Action(actionList,editor,{{"type","move"},{"value",""}});
    });
    auto* next=new QCheckBox(QCoreApplication::translate("Filters", "一致後も下位のルールを評価して結果を合成する"));
    next->setChecked(b(rule,"next"));
    layout->addWidget(next);
    auto* buttons=new QDialogButtonBox;
    auto* accept=buttons->addButton(QCoreApplication::translate("Filters", "決定"),QDialogButtonBox::AcceptRole);
    accept->setObjectName("confirmRule");
    buttons->addButton(QCoreApplication::translate("Filters", "キャンセル"),QDialogButtonBox::RejectRole);
    layout->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
        Obj result=rule;
        result["name"]=name->text().trimmed();
        result["enabled"]=enabled->isChecked();
        result["direction"]=value(direction);
        result["mode"]=value(mode);
        result["condition"]=expression->json();
        result["next"]=next->isChecked();
        Arr effects;
        for (int i=0;i<actionList->count();++i)
            effects.append(static_cast<Action*>(actionList->itemAt(i)->widget())->json());
        result["actions"]=effects;
        const auto error=validate(result,editor.folders);
        if (!error.isEmpty()) {QMessageBox::warning(&dialog,QCoreApplication::translate("Filters", "設定を確認してください"),error); return;}
        rule=result;
        dialog.accept();
    });
    name->setFocus();
    name->selectAll();
    return dialog.exec()==QDialog::Accepted;
}
} // namespace

QString displayFolder(const QString& path) { return folderLabel(path); }

QString ruleSummary(const Obj& rule) {
    const QString err=s(rule,"error");
    if (!err.isEmpty()) return (b(rule,"excluded")?QCoreApplication::translate("Filters", "除外"):QCoreApplication::translate("Filters", "保留"))+"  ·  "+err;
    return lookup(directions(),s(rule,"direction"))+"  ·  "+lookup(modes(),s(rule,"mode"))+
           "  ·  "+flow(rule)+"\n"+describeCondition(rule["condition"].toObject())+
           "  →  "+describeActions(rule);
}

bool manage(QWidget* parent,Editor& editor,Obj& book,const mail::Message* seed,const QString& destination) {
    QDialog window(parent);
    window.setWindowTitle(QCoreApplication::translate("Filters", "振り分けルール"));
    window.setObjectName("ruleManager");
    window.resize(970,584);
    auto* layout=new QVBoxLayout(&window);
    auto* heading=row(layout);
    auto* account=plain(editor.account);
    auto font=account->font();
    font.setBold(true);
    account->setFont(font);
    account->setSizePolicy(QSizePolicy::Ignored,QSizePolicy::Preferred);
    account->setToolTip(Qt::convertFromPlainText(editor.account));
    heading->addWidget(account,1);
    auto* in=new QCheckBox(QCoreApplication::translate("Filters", "受信時に自動実行"));
    auto* out=new QCheckBox(QCoreApplication::translate("Filters", "送信後に自動実行"));
    in->setObjectName("autoIn");
    out->setObjectName("autoOut");
    in->setChecked(b(book,"autoIn"));
    out->setChecked(b(book,"autoOut"));
    heading->addWidget(in);
    heading->addWidget(out);
    auto* notice=plain(QCoreApplication::translate("Filters", "保留中のルールがあります。確認して除外するまで自動実行はオフになります。"));
    notice->setWordWrap(true);
    layout->addWidget(notice);
    auto* bar=row(layout);
    auto* add=button("addRule",QCoreApplication::translate("Filters", "追加"));
    auto* edit=button("editRule",QCoreApplication::translate("Filters", "編集"));
    auto* clone=button("cloneRule",QCoreApplication::translate("Filters", "複製"));
    auto* remove=button("removeRule",QCoreApplication::translate("Filters", "削除"));
    auto* exclude=button("excludeRule",QCoreApplication::translate("Filters", "除外"));
    auto* up=button("moveRuleUp",QCoreApplication::translate("Filters", "上へ"));
    auto* down=button("moveRuleDown",QCoreApplication::translate("Filters", "下へ"));
    for (auto* btn:{add,edit,clone,remove,exclude}) bar->addWidget(btn);
    bar->addStretch();
    bar->addWidget(up);
    bar->addWidget(down);
    auto* split=new QSplitter(Qt::Vertical);
    split->setChildrenCollapsible(false);
    layout->addWidget(split,1);
    auto* table=new QTreeWidget(split);
    table->setObjectName("rules");
    table->setAlternatingRowColors(true);
    table->setUniformRowHeights(true);
    table->setRootIsDecorated(false);
    table->setHeaderLabels({QCoreApplication::translate("Filters", "有効"),QCoreApplication::translate("Filters", "ルール名"),QCoreApplication::translate("Filters", "対象"),QCoreApplication::translate("Filters", "実行方法"),
                            QCoreApplication::translate("Filters", "条件"),QCoreApplication::translate("Filters", "動作"),QCoreApplication::translate("Filters", "一致後"),QCoreApplication::translate("Filters", "移行")});
    table->header()->setSectionsMovable(false);
    table->setSelectionMode(QAbstractItemView::SingleSelection);
    const QList<int> widths{76,150,91,94,181,170,85,86};
    for (int i=0;i<widths.size();++i) table->setColumnWidth(i,widths[i]);
    auto* detail=new QPlainTextEdit(split);
    detail->setObjectName("ruleDetails");
    detail->setReadOnly(true);
    detail->setMinimumHeight(84);
    split->setSizes({272,108});
    auto* footer=row(layout);
    auto* count=plain("");
    footer->addWidget(count,1);
    auto* trial=button("trialRules",QCoreApplication::translate("Filters", "試行"));
    trial->setToolTip(QCoreApplication::translate("Filters", "保存前のルールで試行します。メールは変更しません。"));
    footer->addWidget(trial);
    auto* buttons=new QDialogButtonBox;
    auto* save=buttons->addButton(QCoreApplication::translate("Filters", "保存"),QDialogButtonBox::AcceptRole);
    save->setObjectName("saveRules");
    buttons->addButton(QCoreApplication::translate("Filters", "キャンセル"),QDialogButtonBox::RejectRole);
    footer->addWidget(buttons);

    Arr rules=book["rules"].toArray();
    auto current=[&]{return table->indexOfTopLevelItem(table->currentItem());};
    auto snapshot=[&]{
        Obj result=book;
        result["rules"]=rules;
        result["autoIn"]=in->isChecked();
        result["autoOut"]=out->isChecked();
        return result;
    };
    auto select=[&]{
        int i=current();
        bool has=i>=0 && i<rules.size();
        Obj rule=has?rules[i].toObject():Obj();
        bool held=!s(rule,"error").isEmpty();
        up->setEnabled(has && i>0);
        down->setEnabled(has && i+1<rules.size());
        // Imported actions with an unresolved folder have already been parsed.
        // Other unsupported rules must remain read-only, even when excluded.
        const bool remappable=b(rule,"unresolved") && !b(rule,"excluded")
                              && rule["condition"].isObject() && !rule["actions"].toArray().isEmpty();
        edit->setEnabled(has && (!held || remappable));
        clone->setEnabled(has && !held);
        remove->setEnabled(has && !held);
        exclude->setVisible(held);
        exclude->setText(b(rule,"excluded")?QCoreApplication::translate("Filters", "保留に戻す"):QCoreApplication::translate("Filters", "除外"));
        if (!has) {
            detail->setPlainText(QCoreApplication::translate("Filters", "「追加」でルールを作成します。ルールは一覧の上から順に評価します。"));
            return;
        }
        QString info=s(rule,"name")+"  ·  "+ruleSummary(rule);
        if (!s(rule,"raw").isEmpty())
            info+="\n\n"+QCoreApplication::translate("Filters", "秀丸メールの原文（%1 行目）").arg(rule["line"].toInt())+"\n"+s(rule,"raw");
        detail->setPlainText(info);
    };
    auto render=[&](int index) {
        QSignalBlocker block(table);
        table->clear();
        int i=0, total=0;
        bool blocked=false;
        for (auto v:rules) {
            auto rule=v.toObject();
            bool held=!s(rule,"error").isEmpty();
            bool imported=rule.contains("line") || rule.contains("raw");
            bool excluded=b(rule,"excluded");
            blocked|=held && !excluded;
            const auto status=held?(excluded?QCoreApplication::translate("Filters", "除外"):QCoreApplication::translate("Filters", "保留")):(imported?QCoreApplication::translate("Filters", "移行済み"):QString());
            auto* item=new QTreeWidgetItem(table,{QString::number(++i),s(rule,"name"),
                lookup(directions(),s(rule,"direction")),lookup(modes(),s(rule,"mode")),
                held?s(rule,"error"):describeCondition(rule["condition"].toObject()),
                held?QString():describeActions(rule),held?QString():flow(rule),status});
            if (!held) {
                item->setCheckState(0,b(rule,"enabled")?Qt::Checked:Qt::Unchecked);
                if (b(rule,"enabled")) ++total;
            } else {
                item->setFlags(item->flags() & ~Qt::ItemIsUserCheckable);
                item->setIcon(0,table->style()->standardIcon(excluded?QStyle::SP_DialogCancelButton:QStyle::SP_MessageBoxWarning));
            }
        }
        notice->setVisible(blocked);
        for (QCheckBox* automatic:{in,out}) {
            if (blocked) automatic->setChecked(false);
            automatic->setEnabled(!blocked);
        }
        count->setText(QCoreApplication::translate("Filters", "%1 件中 %2 件が有効").arg(rules.size()).arg(total));
        trial->setEnabled(bool(editor.trial) && !rules.isEmpty());
        if (!rules.isEmpty()) table->setCurrentItem(table->topLevelItem(qBound(0,index,int(rules.size()-1))));
        select();
    };
    auto update=[&](int i,Obj obj) {
        rules[i]=obj;
        render(i);
    };
    QObject::connect(table,&QTreeWidget::currentItemChanged,&window,select);
    QObject::connect(table,&QTreeWidget::itemChanged,&window,[&](QTreeWidgetItem* item,int){
        const int i=table->indexOfTopLevelItem(item);
        if (i<0 || i>=rules.size()) return;
        Obj rule=rules[i].toObject();
        rule["enabled"]=item->checkState(0)==Qt::Checked;
        rules[i]=rule;
        int active=0;
        for (auto v:rules)
            if (b(v.toObject(),"enabled") && s(v.toObject(),"error").isEmpty()) ++active;
        count->setText(QCoreApplication::translate("Filters", "%1 件中 %2 件が有効").arg(rules.size()).arg(active));
    });
    QObject::connect(table,&QTreeWidget::itemDoubleClicked,&window,[&](QTreeWidgetItem*,int col){
        if (col!=0) edit->click();
    });
    QObject::connect(add,&QPushButton::clicked,&window,[&]{
        auto candidate=makeRule(nullptr,{});
        if (editRule(&window,editor,candidate,nullptr)) {
            rules.append(candidate);
            render(rules.size()-1);
        }
    });
    QObject::connect(edit,&QPushButton::clicked,&window,[&]{
        int i=current();
        Obj candidate=rules[i].toObject();
        if (b(candidate,"unresolved")) {
            candidate.remove("error");
            candidate.remove("unresolved");
        }
        if (editRule(&window,editor,candidate,nullptr)) update(i,candidate);
    });
    QObject::connect(clone,&QPushButton::clicked,&window,[&]{
        const int i=current()+1;
        const Obj source=rules[i-1].toObject();
        Obj copy{{"id",uuid()},{"name",QCoreApplication::translate("Filters", "%1 のコピー").arg(s(source,"name")).left(512)},{"enabled",false}};
        for (const auto* key:{"condition","actions","next","direction","mode"}) copy[key]=source[key];
        rules.insert(i,copy);
        render(i);
    });
    QObject::connect(remove,&QPushButton::clicked,&window,[&]{
        if (QMessageBox::question(&window,QCoreApplication::translate("Filters", "削除"),QCoreApplication::translate("Filters", "選択したルールを削除しますか？"),
                                  QMessageBox::Yes|QMessageBox::No,QMessageBox::No)==QMessageBox::Yes) {
            const int i=current();
            rules.removeAt(i);
            render(i);
        }
    });
    QObject::connect(exclude,&QPushButton::clicked,&window,[&]{
        int i=current();
        if (i<0) return;
        Obj rule=rules[i].toObject();
        if (!b(rule,"excluded") &&
            QMessageBox::question(&window,QCoreApplication::translate("Filters", "除外"),QCoreApplication::translate("Filters", "保留中のルールを飛ばして下位の判定を許可しますか？"),
                                  QMessageBox::Yes|QMessageBox::No,QMessageBox::No)!=QMessageBox::Yes) return;
        rule["excluded"]=!b(rule,"excluded");
        update(i,rule);
    });
    auto move=[&](int by) {
        const int i=current();
        auto taken=rules.takeAt(i);
        rules.insert(i+by,taken);
        render(i+by);
    };
    QObject::connect(up,&QPushButton::clicked,&window,[&]{move(-1);});
    QObject::connect(down,&QPushButton::clicked,&window,[&]{move(1);});
    up->setShortcut(QKeySequence("Alt+Up"));
    down->setShortcut(QKeySequence("Alt+Down"));
    add->setShortcut(QKeySequence("Insert"));
    remove->setShortcut(QKeySequence("Delete"));
    QObject::connect(trial,&QPushButton::clicked,&window,[&]{editor.trial(&window,snapshot());});
    QObject::connect(buttons,&QDialogButtonBox::rejected,&window,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&window,[&]{
        for (int i=0;i<rules.size();++i) {
            const Obj rule=rules[i].toObject();
            if (b(rule,"excluded") || !s(rule,"error").isEmpty()) continue;
            const QString problem=validate(rule,editor.folders);
            if (!problem.isEmpty()) {
                table->setCurrentItem(table->topLevelItem(i));
                QMessageBox::warning(&window,QCoreApplication::translate("Filters", "設定を確認してください"),problem);
                return;
            }
        }
        window.accept();
    });
    if (seed) {
        auto proposal=makeRule(seed,destination);
        if (!editRule(parent,editor,proposal,seed)) return false;
        rules.append(proposal);
    }
    render(seed?rules.size()-1:0);
    if (window.exec()!=QDialog::Accepted) return false;
    book=snapshot();
    return true;
}
} // namespace gg
