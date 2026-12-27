#include "filters.hpp"

#include <iostream>
#include <stdexcept>

namespace {
using namespace gg;
#define CHECK(x) do { if (!(x)) throw std::runtime_error("check failed at line " + std::to_string(__LINE__)); } while (false)
const QStringList folders{"受信", "受信/経理", "受信/作業", "ゴミ箱"};
const Obj initial{{"folder","受信"},{"read",false},{"mark",false},{"color","blue"},{"extra","retained"}};

Obj leaf(QString field, QString op, QString value) {
    return {{"field",field},{"op",op},{"value",value}};
}
Obj action(QString type, QString value) {
    return {{"type",type},{"value",value}};
}
Obj rule(Obj condition, QString name = "first") {
    return {{"id",uuid()},{"name",name},{"mode","both"},{"direction","both"},
            {"enabled",true},{"next",false},{"condition",condition},
            {"actions",Arr{action("mark","1")}}};
}
mail::Message sample() {
    mail::Message m;
    m.from = "Sender <a@example.invalid>";
    m.subject = "請求書 #2026";
    m.to = "team@example.invalid";
    m.date = "Sun, 27 Dec 2026 02:00:00 +0900";
    m.body = "Hello\n > quoted\n  ＞全角引用\nend";
    m.headers = {{"from",m.from}, {"to",m.to}, {"cc","other@example.invalid"},
                 {"reply-to","b@example.invalid"}, {"x-list","one"}, {"x-list",""}, {"x-list","two"}};
    m.attachments = {"reports/file.bin","請求明細.PDF"};
    m.bytes = 1234;
    return m;
}
Plan check(const Obj& condition, const mail::Message& m=sample(), const Obj& state=initial) {
    return evaluate(m,state,{{"rules",Arr{rule(condition)}}},folders,false,false);
}
bool matches(const Obj& condition) {
    const auto result = check(condition);
    CHECK(result.hold.isEmpty());
    return !result.hits.isEmpty();
}

void scopes() {
    auto r = rule(leaf("subject","starts","請求"));
    auto run = [&](bool sent, bool automatic, bool autoIn, bool autoOut) {
        auto plan = evaluate(sample(),initial,{{"rules",Arr{r}},{"autoIn",autoIn},{"autoOut",autoOut}},
                             folders,sent,automatic);
        CHECK(plan.hold.isEmpty());
        return !plan.hits.isEmpty();
    };
    CHECK(!run(false,true,false,true) && !run(true,true,true,false));
    CHECK(run(false,true,true,false) && run(true,true,false,true));
    CHECK(run(false,false,false,false) && run(true,false,false,false));
    r["direction"]="out";
    r["mode"]="manual";
    CHECK(!run(false,false,true,true) && !run(true,true,true,true) && run(true,false,false,false));
    r["direction"]="in";
    r["mode"]="auto";
    CHECK(!run(true,true,true,true) && !run(false,false,true,true) && run(false,true,true,true));
    r["enabled"]=false;
    CHECK(!run(false,true,true,true));
}

void comparisons() {
    CHECK(matches(leaf("from","contains","A@EXAMPLE")));
    CHECK(!matches(leaf("from","eq","a@example.invalid")));
    CHECK(matches(leaf("reply-to","eq","b@example.invalid")));
    CHECK(!matches(leaf("from","contains","b@example.invalid")));
    CHECK(matches(leaf("bcc","eq","")));
    auto hdr = leaf("header","eq","one\ntwo");
    hdr["name"]="X-LIST:";
    CHECK(matches(hdr));
    hdr["name"]="To:/Cc:";
    hdr["value"]="other@example.invalid";
    CHECK(matches(hdr));
    hdr["not"]=true;
    CHECK(!matches(hdr));
    hdr["value"]="missing@example.invalid";
    CHECK(matches(hdr));
    auto uncertain = sample();
    uncertain.unreadableHeaders.push_back("cc");
    CHECK(!check(hdr,uncertain).hold.isEmpty());
    CHECK(!check(leaf("reply-to","contains","b@"),uncertain).hits.isEmpty());

    CHECK(matches(leaf("body","contains","quoted")));
    CHECK(!matches(leaf("bodyPlain","contains","quoted")));
    CHECK(matches(leaf("bodyPlain","eq","Hello\nend")));
    CHECK(matches(leaf("attachment","ends","明細.pdf")));
    CHECK(matches(leaf("extension","eq",".pdf")));
    CHECK(matches(leaf("date","eq","2026-12-27")));
    CHECK(matches(leaf("date","eq","2026-12-26T17:00:00Z")));
    CHECK(matches(leaf("date","gt","2026-12-26")));
    CHECK(!matches(leaf("date","lt","2026-12-27")));
    CHECK(matches(leaf("size","ge","1234")));
    CHECK(!matches(leaf("size","gt","1234")));
    CHECK(matches(leaf("read","eq","0")));
    CHECK(matches(leaf("mark","eq","0")));
    CHECK(matches(leaf("color","eq","blue")));
    CHECK(!check(leaf("read","eq","0"), sample(), {}).hold.isEmpty());
    CHECK(!check(leaf("size","eq","0"), {}).hold.isEmpty());
    uncertain.bodyAvailable = false;
    CHECK(!check(leaf("body","contains","Hello"),uncertain).hold.isEmpty());

    auto regex = leaf("subject","regex",R"(^請求書 #\d+$)");
    CHECK(matches(regex));
    regex = leaf("body","regex","hello");
    regex["case"]=true;
    CHECK(!matches(regex));
    regex["value"]="(";
    CHECK(!check(regex).hold.isEmpty());
    regex["value"]="^(a+)+$";
    auto hostile=sample();
    hostile.body=std::string(800,'a')+"!";
    CHECK(!check(regex,hostile).hold.isEmpty());

    Obj node{{"any",Arr{leaf("subject","eq","absent"),leaf("from","contains","Sender")}}};
    for (int i=0;i<6;++i) node={{"all",Arr{node,leaf("attachment","ends","BIN")}}};
    CHECK(matches(node));
    node["not"]=true;
    CHECK(!matches(node));
    CHECK(!check(Obj{{"any",Arr{node}}}).hold.isEmpty());
}

void actions() {
    auto a = rule(leaf("from","contains","Sender"));
    auto b = rule(leaf("subject","contains","請求書"), "second");
    auto before = action("copy","受信/作業");
    before["before"]=true;
    a["actions"]=Arr{action("mark","1"),action("move","受信/作業"),before};
    b["actions"]=Arr{action("move","受信/経理"),action("read","1"),action("color","red"),
                     action("memo","note"),action("copy","受信"),action("copy","受信"),
                     action("copy","受信"),action("copy","ゴミ箱")};
    auto run = [&](){return evaluate(sample(),initial,{{"rules",Arr{a,b}}},folders,false,false);};
    const auto stop = run();
    CHECK(stop.hold.isEmpty() && stop.hits.size()==1);
    CHECK(stop.after["folder"]=="受信/作業" && !stop.after["read"].toBool());
    CHECK(stop.copies.size()==1 && !stop.copies[0]["mark"].toBool());
    a["next"]=true;
    const auto merged = run();
    CHECK(merged.hold.isEmpty() && merged.hits.size()==2);
    CHECK(merged.after["folder"]=="受信/経理" && merged.after["mark"].toBool());
    CHECK(merged.after["color"]=="red" && merged.after["extra"]=="retained");
    CHECK(merged.copies.size()==4 && !merged.copies[0]["mark"].toBool());
    CHECK(merged.copies[1]["mark"].toBool() && merged.copies[1]["memo"]=="note");
    CHECK(merged.copies[3]["folder"]=="受信" && merged.reasons.last().contains('4'));
    CHECK(!initial["mark"].toBool());
    auto first=run();
    b["actions"]=Arr{action("mark","0")};
    CHECK(!run().after["mark"].toBool() && first.after["mark"].toBool());
    for (auto actionType: {"forward", "exec", "delete", "unknown"}) {
        b["actions"]=Arr{action("move","受信/経理"),action(actionType,"blocked")};
        const auto held=run();
        CHECK(!held.hold.isEmpty() && held.after==initial && held.copies.isEmpty());
    }
    b["actions"]=Arr{action("copy","../other/受信")};
    CHECK(!run().hold.isEmpty());
    b["actions"]=Arr{action("move","消失")};
    CHECK(!run().hold.isEmpty());
    b["actions"]=Arr{action("move","受信/経理")};
    a["enabled"]=false;
    a["error"]="unresolved";
    CHECK(!run().hold.isEmpty() && run().after==initial);
    a["excluded"]=true;
    CHECK(run().hold.isEmpty() && run().after["folder"]=="受信/経理");
    a=rule(leaf("unknown","eq",""));
    CHECK(!run().hold.isEmpty() && run().after==initial);
}

} // namespace

int main() {
    try {
        scopes();
        comparisons();
        actions();
        std::cout << "PASS: rule scopes, matching, merging and hold\n";
        return 0;
    } catch (const std::exception& e) {
        std::cerr << e.what() << '\n';
        return 1;
    }
}
