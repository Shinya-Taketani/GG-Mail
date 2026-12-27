#include "migration.hpp"
#include <QTemporaryDir>
#include <iostream>
#include <fstream>
using namespace gg;
#define VERIFY(op) do{if(!(op))throw __LINE__;}while(false)
void synthetic(){
    QTemporaryDir d;
    auto account=fs::path(d.path().toStdString())/"MailData"/"Local";
    mail::initialize(account.parent_path());
    Account a(account);
    a.createFolder("受信/Billing");
    Source s{"Local","New\n\t\"From:\" が \"a\" を含む\n\t→ \"Billing\"に移動する\n",{}};
    auto input=parse(s.bytes,a.folders().keys(),"UTF-8");
    VERIFY(input.rules.size()==1);
    Migration initial(a.book(),s,input);
    VERIFY(initial.rows.size()==1&&initial.rows.first().choice==1&&!initial.identical);
    VERIFY(!fs::exists(a.base/"rules"));
    a.save(initial.candidate());
    auto user=a.book();
    Arr rules=user["rules"].toArray();
    auto local=rules.first().toObject();
    local["name"]="Manually edited";rules[0]=local;user["rules"]=rules;
    a.save(user);
    Migration same(a.book(),s,input);
    VERIFY(same.identical);
    s.bytes.replace("New","Other");
    auto revision=parse(s.bytes,a.folders().keys(),"UTF-8");
    Migration conflict(a.book(),s,revision);
    VERIFY(!conflict.identical&&conflict.rows.first().choice==0);
    bool blocked=false;
    try{(void)conflict.candidate();}catch(...){blocked=true;}
    VERIFY(blocked);
    conflict.rows.first().choice=2;
    VERIFY(conflict.candidate()["rules"].toArray().first().toObject()["name"]=="Manually edited");
    conflict.rows.first().choice=1;
    a.save(conflict.candidate());
    VERIFY(a.book()["rules"].toArray().first().toObject()["name"]=="Other");
    VERIFY(a.history().size()==3);
    // Updating a set must preserve a manually inserted higher-priority rule.
    s.bytes+=s.bytes;
    auto extra=parse(s.bytes,a.folders().keys(),"UTF-8");
    Migration two(a.book(),s,extra);
    auto added=two.candidate();
    auto list=added["rules"].toArray();
    VERIFY(list.size()==2);
    auto standalone=list.first().toObject();
    standalone.remove("sourceKey");standalone["id"]=uuid();standalone["name"]="manual";
    list.insert(1,standalone);
    added["rules"]=list;
    a.save(added);
    s.bytes.replace("Other","Three");
    auto revised=parse(s.bytes,a.folders().keys(),"UTF-8");
    Migration update(a.book(),s,revised);
    const auto combined=update.candidate()["rules"].toArray();
    VERIFY(combined.size()==3&&combined.at(1).toObject()==standalone);
    VERIFY(combined.at(0).toObject()["name"]=="Three" && combined.at(2).toObject()["name"]=="Three");
}
void acceptance(const fs::path& root,QString zip){
    // This command accepts ONLY an isolated test copy created for this process.
    auto in=sources(zip);
    int migrated=0, total=0,hits=0,held=0,moves=0;
    for(const auto& s:in) {
        if(s.bytes.isEmpty())continue;
        auto account=root/s.account.toStdString();
        Account a(account);auto rules=parse(s.bytes,a.folders().keys());
        VERIFY(rules.rules.size()==23);
        for(auto r:rules.rules)VERIFY(validate(r.toObject(),a.folders().keys()).isEmpty());
        auto before=a.book();
        Migration m(before,s,rules);
        VERIFY(m.rows.size()==23);
        QSet<QString> targets;
        for(auto& r:m.rows)targets.insert(r.incoming["actions"].toArray().first().toObject()["value"].toString());
        VERIFY(targets.size()==17);
        auto book=m.candidate();
        Job job;
        auto p=a.trial({"受信",true},book,job);
        VERIFY(!fs::exists(a.base));
        ++migrated;
        total+=p.items.size();hits+=p.matched;held+=p.held;moves+=p.changed;
    }
    VERIFY(migrated==1);
    std::cout<<"Read-only trial: total="<<total<<" matched="<<hits<<" held="<<held<<" would_change="<<moves<<"\n";
}
int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    try {synthetic(); if(argc==3)acceptance(argv[1],QString::fromLocal8Bit(argv[2]));}
    catch(int n){std::cerr<<"Migration check failed at "<<n<<"\n";return 1;}
    catch(...){std::cerr<<"Migration failed\n";return 2;}
}
