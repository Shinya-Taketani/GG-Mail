#include "editor.hpp"
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QInputDialog>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTimer>
#include <QTreeWidget>
#include <cstdio>
#include <cstdlib>

using namespace gg;
static void check(bool success,int line) {
    if (!success) {
        std::fprintf(stderr,"Editor test failure at line %d\n",line);
        std::abort();
    }
}
#define CHECK(x) check(bool(x),__LINE__)

static QWidget* dialog(const char *name) {
    auto* w=QApplication::activeModalWidget();
    CHECK(w && w->objectName()==name);
    return w;
}
template<typename T> static T* child(QWidget* w,const char* name) {
    T* c=w->findChild<T*>(name);
    CHECK(c && c->isVisible());
    return c;
}
static void click(QWidget* w,const char* name) {
    auto* btn=child<QPushButton>(w,name);
    CHECK(btn->isEnabled());
    btn->click();
}
static void choose(QComboBox* box,const QString& data) {
    int index=box->findData(data);
    CHECK(index>=0);
    box->setCurrentIndex(index);
}
static void yes() {
    auto* box=qobject_cast<QMessageBox*>(QApplication::activeModalWidget());
    CHECK(box);
    box->button(QMessageBox::Yes)->click();
}
int main(int argc,char** argv) {
    QApplication app(argc,argv);
    int trialCount=0;
    Editor ctx{"Local",{"受信","送信済み","受信/News","ゴミ箱"},
        [&](QWidget*,const Obj& staged){
            CHECK(staged["autoIn"].toBool());
            CHECK(staged["rules"].toArray().size()==1);
            ++trialCount;
        },[](QString path){return path=="受信/News/Sub";}};
    Obj rules{{"format",1}};
    mail::Message m;
    m.subject="Report";
    m.from="test@example.org";
    m.headers={{"reply-to","other@example.org"}};
    QTimer::singleShot(0,[] {
        auto* w=dialog("ruleEditor");
        choose(child<QComboBox>(w,"messageField"),"subject");
        click(w,"useField");
        CHECK(child<QComboBox>(w,"conditionField")->currentData().toString()=="subject");
        CHECK(child<QLineEdit>(w,"conditionValue")->text()=="Report");
        CHECK(child<QLineEdit>(w,"ruleName")->text()=="Report");
        child<QLineEdit>(w,"ruleName")->setText("For testing");
        choose(child<QComboBox>(w,"messageField"),"reply-to");
        click(w,"useField");
        CHECK(child<QLineEdit>(w,"conditionValue")->text()=="other@example.org");
        CHECK(child<QLineEdit>(w,"ruleName")->text()=="For testing");
        choose(child<QComboBox>(w,"conditionOp"),"eq");
        CHECK(child<QComboBox>(w,"actionValue")->currentData().toString()=="受信/News");
        QTimer::singleShot(0,[]{
            auto* name=qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
            CHECK(name);
            name->setTextValue("Sub");
            name->accept();
        });
        click(w,"newFolder");
        CHECK(child<QComboBox>(w,"actionValue")->currentData().toString()=="受信/News/Sub");
        QTimer::singleShot(0,[] {
            auto* manager=dialog("ruleManager");
            click(manager,"cloneRule");
            auto* table=child<QTreeWidget>(manager,"rules");
            CHECK(table->topLevelItemCount()==2);
            auto* duplicate=table->topLevelItem(1);
            CHECK(duplicate->checkState(0)==Qt::Unchecked);
            duplicate->setCheckState(0,Qt::Checked);
            click(manager,"moveRuleUp");
            CHECK(table->indexOfTopLevelItem(table->currentItem())==0);
            click(manager,"moveRuleDown");
            QTimer::singleShot(0,yes);
            click(manager,"removeRule");
            child<QCheckBox>(manager,"autoIn")->click();
            click(manager,"trialRules");
            click(manager,"saveRules");
        });
        click(w,"confirmRule");
    });
    CHECK(manage(nullptr,ctx,rules,&m,"受信/News"));
    CHECK(trialCount==1 && rules["format"]==1);
    const Obj first=rules["rules"].toArray().first().toObject();
    CHECK(first["name"]=="For testing");
    CHECK(first["condition"].toObject()["field"]=="reply-to");
    CHECK(first["actions"].toArray().first().toObject()["value"]=="受信/News/Sub");
    CHECK(ruleSummary(first).contains("other@example.org"));
    CHECK(validate(first,ctx.folders).isEmpty());
    QTimer::singleShot(0,[] {
        auto* manager=dialog("ruleManager");
        QTimer::singleShot(0,[] {
            auto* w=dialog("ruleEditor");
            click(w,"addGroup");
            QApplication::processEvents();
            const auto fields=w->findChildren<QComboBox*>("conditionField");
            CHECK(fields.size()==2);
            choose(fields.last(),"read");
            choose(w->findChildren<QComboBox*>("conditionFlag").last(),"0");
            click(w,"addAction");
            QApplication::processEvents();
            const auto actions=w->findChildren<QComboBox*>("actionType");
            CHECK(actions.size()==2);
            choose(actions.last(),"mark");
            click(w,"confirmRule");
        });
        click(manager,"editRule");
        click(manager,"saveRules");
    });
    CHECK(manage(nullptr,ctx,rules));
    const Obj changed=rules["rules"].toArray().first().toObject();
    CHECK(changed["condition"].toObject()["all"].toArray().size()==2);
    CHECK(changed["actions"].toArray().size()==2);
    CHECK(validate(changed,ctx.folders).isEmpty());
    const Obj saved=rules;
    QTimer::singleShot(0,[] {
        auto* manager=dialog("ruleManager");
        click(manager,"cloneRule");
        qobject_cast<QDialog*>(manager)->reject();
    });
    CHECK(!manage(nullptr,ctx,rules) && rules==saved);
    Obj unmapped=first;
    unmapped["unresolved"]=true;
    unmapped["error"]="choose a folder";
    unmapped["actions"]=Arr{Obj{{"type","move"},{"value",""},{"target","Archive"}}};
    rules["rules"]=Arr{unmapped};
    QTimer::singleShot(0,[] {
        auto* manager=dialog("ruleManager");
        CHECK(!child<QCheckBox>(manager,"autoIn")->isEnabled());
        QTimer::singleShot(0,[] {
            auto* w=dialog("ruleEditor");
            choose(child<QComboBox>(w,"actionValue"),"受信/News");
            click(w,"confirmRule");
        });
        click(manager,"editRule");
        CHECK(child<QCheckBox>(manager,"autoIn")->isEnabled());
        CHECK(!child<QCheckBox>(manager,"autoIn")->isChecked());
        click(manager,"saveRules");
    });
    CHECK(manage(nullptr,ctx,rules));
    const Obj resolved=rules["rules"].toArray().first().toObject();
    CHECK(!resolved.contains("unresolved") && !resolved.contains("error"));
    CHECK(validate(resolved,ctx.folders).isEmpty());

    rules["rules"]=Arr{Obj{{"name","pending"},{"error","blocked"},{"raw","raw source"},{"line",1}}};
    QTimer::singleShot(0,[] {
        auto* manager=dialog("ruleManager");
        CHECK(!child<QPushButton>(manager,"editRule")->isEnabled());
        CHECK(child<QPlainTextEdit>(manager,"ruleDetails")->toPlainText().contains("raw source"));
        QTimer::singleShot(0,yes);
        click(manager,"excludeRule");
        click(manager,"saveRules");
    });
    CHECK(manage(nullptr,ctx,rules) && rules["rules"].toArray().first().toObject()["excluded"].toBool());
}
