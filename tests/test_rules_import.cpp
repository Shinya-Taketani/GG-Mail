#include "filters.hpp"

#include <QDir>
#include <QFile>
#include <QSet>
#include <QTemporaryDir>
#include <QtEndian>
#include <iconv.h>
#include <zlib.h>
#include <iostream>

using namespace gg;

// Never print imported fields, account names or folder paths, even on failure.
#define CHECK(condition) do { if (!(condition)) throw __LINE__; } while (false)

static QByteArray cp932(const QByteArray& utf8) {
    QByteArray result(utf8.size()*2+10,0);
    auto cd = iconv_open("CP932","UTF-8");
    CHECK(cd != iconv_t(-1));
    char* in = const_cast<char*>(utf8.data());
    char* out = result.data();
    size_t left=utf8.size(), space=result.size();
    auto rc = iconv(cd,&in,&left,&out,&space);
    iconv_close(cd);
    CHECK(rc != size_t(-1) && !left);
    result.chop(space);
    return result;
}

static void writeFile(const QString& name, const QByteArray& data) {
    QFile f(name);
    CHECK(f.open(QIODevice::WriteOnly));
    CHECK(f.write(data)==data.size() && f.flush());
}

static bool rejected(const QString& path) {
    try { sources(path); }
    catch (const std::exception&) { return true; }
    return false;
}

static QByteArray zip(const QList<QByteArray>& names, const QByteArray& data) {
    // Tiny classic stored ZIP for negative tests. The optional real-world
    // acceptance mode also exercises deflate and CP932 path decoding.
    QByteArray files, central, end;
    auto u16=[](int n) {
        quint16 x=qToLittleEndian<quint16>(n);
        return QByteArray(reinterpret_cast<const char*>(&x),2);
    };
    auto u32=[](quint32 n) {
        quint32 x=qToLittleEndian<quint32>(n);
        return QByteArray(reinterpret_cast<const char*>(&x),4);
    };
    const auto crc=crc32(0,reinterpret_cast<const Bytef*>(data.constData()),data.size());
    for (const auto& name : names) {
        auto info = u16(20)+u16(0)+u16(0)+u32(0)+u32(crc)+u32(data.size())+u32(data.size())
                    +u16(name.size())+u16(0);
        central += "PK\x01\x02"+u16(20)+info+QByteArray(10,0)+u32(files.size())+name;
        files += "PK\x03\x04"+info+name+data;
    }
    end = "PK\x05\x06"+u32(0)+u16(names.size())+u16(names.size())
          +u32(central.size())+u32(files.size())+u16(0);
    return files+central+end;
}

static void synthetic() {
    QTemporaryDir temp;
    CHECK(temp.isValid());
    QDir d(temp.path());
    CHECK(d.mkpath("A/受信") && d.mkpath("B/受信") && d.mkpath("C/送信済み"));
    const QString path = d.filePath("A/filter.txt");
    const QByteArray rule = "表記\r\n\t\"From:\" が \"EXAMPLE\" を含む\r\n\t→ \"表\"に移動する\r\n";
    const auto bytes = cp932(rule);
    writeFile(path,bytes);
    writeFile(d.filePath("B/filter.txt"),{});
    writeFile(d.filePath("A/filter.bk0"),"old");
    writeFile(d.filePath("A/FilterUpdateLog.txt"),"log");
    const auto dirs=sources(temp.path());
    CHECK(dirs.size()==3 && dirs[0].bytes==bytes && dirs[0].account=="A");
    CHECK(dirs[1].bytes.isEmpty() && dirs[1].error.isEmpty() && !dirs[2].error.isEmpty());
    auto single=sources(path);
    CHECK(single.size()==1 && single.first().account.isEmpty() && single.first().bytes==bytes);
    CHECK(rejected(d.filePath("A/filter.bk0")));
    writeFile(d.filePath("A/受信/filter.txt"),"not a rule");
    const auto account=sources(d.filePath("A"));
    CHECK(account.size()==1 && account[0].bytes==bytes && account[0].account=="A");
    CHECK(QFile::link(path,d.filePath("C/filter.txt")));
    CHECK(rejected(d.filePath("C/filter.txt")) && rejected(temp.path()));
    const auto archive = d.filePath("MailData.zip");
    const auto key = cp932("MailData/表/filter.txt");
    writeFile(archive,zip({key,"MailData/a/filter.bk0","MailData/a/FilterUpdateLog.txt"},bytes));
    auto app=sources(archive);
    CHECK(app.size()==1 && app.first().bytes==bytes && app.first().account=="表");
    for (const auto& invalid : QList<QByteArray>{key,"../file","/file","C:/path","a/b/../c",
              "a//b","MailData/.ggmail/x",key+"/child",cp932("MailData/表/FILTER.txt")}) {
        writeFile(archive,zip({key,invalid},bytes));
        CHECK(rejected(archive));
    }
    const auto data=zip({key},bytes);
    for (auto offset : {int(data.indexOf(bytes)), 6, 30, int(data.indexOf("PK\x01\x02"))+41}) {
        auto bad=data;
        bad[offset] = offset==data.indexOf("PK\x01\x02")+41 ? char(0xa0) : char(bad[offset]^1);
        writeFile(archive,bad);
        CHECK(rejected(archive));
    }
    writeFile(archive,data.chopped(4));
    CHECK(rejected(archive));

    QStringList folders{"受信/表","受信/案件/表","User/表"};
    auto decoded=parse(bytes,folders);
    CHECK(decoded.error.isEmpty() && decoded.encoding=="CP932" && !decoded.ambiguous);
    CHECK(decoded.rules.size()==1 && validate(decoded.rules.first().toObject(),folders).isEmpty());
    auto utf8=parse("\xef\xbb\xbf"+rule,folders);
    CHECK(utf8.encoding=="UTF-8" && utf8.rules.size()==1 && utf8.error.isEmpty());
    CHECK(!parse(bytes,folders,"UTF-8").error.isEmpty());
    CHECK(parse(QByteArray::fromHex("c2a1"),folders).ambiguous);
    CHECK(!parse(QByteArray::fromHex("c2a1"),folders,"CP932").ambiguous);
    CHECK(!parse("\xff\xff\xff",folders).error.isEmpty());
    CHECK(!parse("title\n"+rule,folders).error.isEmpty());
    CHECK(parse({},folders).rules.isEmpty() && parse({},folders).error.isEmpty());
    CHECK(!parse(QByteArray(4*1024*1024+1,'x'),folders).error.isEmpty());
    CHECK(!parse(QByteArray("x\0y",3),folders).error.isEmpty());
    auto pending=parse(bytes,{"受信/案件/表","User/表"});
    const auto wait=pending.rules.first().toObject();
    CHECK(wait["unresolved"].toBool() && !wait["error"].toString().isEmpty());
    CHECK(wait["actions"].toArray().first().toObject()["target"]=="表");
    const QByteArray nested =
        "組合せ\t送信メール用\t手動のみ\t無効\n"
        "\t(\"Subject:\" が \"\\\"ab\\\"\" で始まる または\n"
        "\t \"To:/Cc:\" が \"x\" を含まない) かつ \"本文(引用行除外)\" が \"z\" である\n"
        "\t→ マークする+\"案件\\\\表\"に移動する+\"\\\\User\\\\表\"にコピーする+合成\n";
    auto group=parse(nested+rule,folders,"UTF-8");
    CHECK(group.rules.size()==2);
    auto obj=group.rules.at(0).toObject();
    CHECK(validate(obj,folders).isEmpty() && !obj["enabled"].toBool() && obj["next"].toBool());
    CHECK(obj["direction"]=="out" && obj["mode"]=="manual" && obj["condition"].toObject().contains("all"));
    CHECK(obj["actions"].toArray().size()==3 && obj["actions"].toArray().at(1).toObject()["value"]=="受信/案件/表");
    CHECK(obj["actions"].toArray().last().toObject()["value"]=="User/表");
    CHECK(group.rules.at(1).toObject()["line"].toInt()==5);
    for (const auto& action : QList<QByteArray>{"\"../表\"に移動する","\"/表\"に移動する",
            "\"表\"に移動する+完全に削除する","転送する+マークする","プログラム実行","\"表\"にコピーする+run:unsafe"}) {
        auto test=parse("未対応\n\t\"From:\" が \"EXAMPLE\" を含む\n\t→ "+action+"\n"+rule,folders,"UTF-8");
        CHECK(test.rules.size()==2);
        auto first=test.rules.first().toObject();
        CHECK(first.contains("error") && !first.contains("actions") && !first.contains("unresolved"));
        CHECK(first["raw"].toString().contains(QString::fromUtf8(action)));
        mail::Message message;
        message.from="EXAMPLE";
        auto plan=evaluate(message,{{"folder","受信"}},{{"rules",test.rules}},folders,false,false);
        CHECK(!plan.hold.isEmpty() && plan.hits.isEmpty() && plan.after["folder"]=="受信");
    }
}

// Optional, never part of regular CTest. Retain only aggregate diagnostics.
static void acceptance(const QString& path) {
    auto input=sources(path);
    CHECK(input.size()==4);
    int empty=0, contains=0, exact=0, reply=0, probes=0;
    for (const auto& src : input) {
        CHECK(src.error.isEmpty());
        if (src.bytes.isEmpty()) { ++empty; continue; }
        auto pending=parse(src.bytes,{});
        CHECK(pending.encoding=="CP932" && pending.rules.size()==23 && pending.error.isEmpty());
        QSet<QString> names;
        for (const auto& r : pending.rules) {
            auto a=r.toObject()["actions"].toArray();
            CHECK(a.size()==1 && a.first().toObject()["type"]=="move");
            names.insert("受信/"+a.first().toObject()["target"].toString());
        }
        CHECK(names.size()==17);
        QFile archive(path);
        CHECK(archive.open(QIODevice::ReadOnly));
        const auto archiveData=archive.readAll();
        for (const auto& name : names)
            CHECK(archiveData.contains(cp932(("MailData/"+src.account+"/"+name+"/").toUtf8())));
        const auto folders=names.values();
        auto result=parse(src.bytes,folders);
        CHECK(result.rules.size()==23 && !result.ambiguous && result.error.isEmpty());
        int line=1;
        const auto rawLines=src.bytes.split('\n');
        for (const auto& entry : result.rules) {
            auto rule=entry.toObject();
            CHECK(validate(rule,folders).isEmpty() && rule["line"].toInt()==line);
            CHECK(cp932(rule["name"].toString().toUtf8())==rawLines.at(line-1).trimmed());
            CHECK(cp932(rule["actions"].toArray().first().toObject()["target"].toString().toUtf8())
                  ==rawLines.at(line+1).split('"').at(1));
            auto cond=rule["condition"].toObject();
            const auto field=cond["field"].toString(), op=cond["op"].toString();
            const auto original=cond["value"].toString().toStdString();
            CHECK(cp932(cond["value"].toString().toUtf8())==rawLines.at(line).split('"').at(3));
            line+=3;
            if (field=="from" && op=="contains") ++contains;
            else if (field=="from" && op=="eq") ++exact;
            else if (field=="reply-to" && op=="contains") ++reply;
            else CHECK(false);
            for (bool match : {true,false}) {
                mail::Message msg;
                msg.headers={{field.toStdString(), match ? (op=="eq" ? original : "x"+original+"x") :
                            (op=="eq" ? "different-"+original : "")},
                            {field=="from" ? "reply-to" : "from", original}};
                auto plan=evaluate(msg,{{"folder","受信"}},{{"rules",Arr{rule}}},folders,false,false);
                CHECK(plan.hold.isEmpty() && plan.hits.size()==int(match));
                CHECK(plan.after["folder"]==(match ? rule["actions"].toArray().first().toObject()["value"] : QJsonValue("受信")));
                // Determine the expected first hit independently for the full
                // simple ordered rule set as well as checking an isolated rule.
                const auto all=evaluate(msg,{{"folder","受信"}},{{"rules",result.rules}},folders,false,false);
                CHECK(all.hold.isEmpty());
                QString expected="受信";
                for (auto c : result.rules) {
                    auto other=c.toObject();
                    auto criterion=other["condition"].toObject();
                    QString actual;
                    for (const auto& [k,v] : msg.headers)
                        if (k==criterion["field"].toString().toStdString())
                            actual=QString::fromStdString(v);
                    const auto value=criterion["value"].toString();
                    const bool hit=criterion["op"]=="eq" ?
                        actual.compare(value,Qt::CaseInsensitive)==0 :
                        actual.contains(value,Qt::CaseInsensitive);
                    if (hit) {
                        expected=other["actions"].toArray().first().toObject()["value"].toString();
                        break;
                    }
                }
                CHECK(all.after["folder"]==expected);
                ++probes;
            }
        }
    }
    CHECK(empty==3 && contains==19 && exact==3 && reply==1 && probes==46);
    std::cout<<"accounts=4 empty=3 rules=23 destinations=17 positives=23 negatives=23\n";
}

int main(int argc,char** argv) {
    QCoreApplication app(argc,argv);
    try {
        synthetic();
        if (argc==2) acceptance(QString::fromLocal8Bit(argv[1]));
        return 0;
    } catch(int line) { std::cerr<<"Rule import check failed at line "<<line<<'\n'; }
      catch(...) { std::cerr<<"Rule import check raised an exception\n"; }
    return 1;
}
