#include "filters.hpp"
#include "native.hpp"

#include <QFile>
#include <QFileInfo>
#include <QMap>
#include <QRegularExpression>
#include <QSet>
#include <QtEndian>
#include <zlib.h>

#include <optional>

namespace gg {
namespace {

constexpr int maxFileBytes = 4 * 1024 * 1024;
constexpr int maxTotalBytes = 16 * 1024 * 1024;
constexpr int maxAccounts = 1024;
constexpr int maxRules = 10000;
constexpr int maxLine = 65536;

[[noreturn]] void badInput() {
    throw std::runtime_error(QCoreApplication::translate("Filters",
        "入力形式、パス、容量、破損、読み取り権限を確認してください。").toStdString());
}
void require(bool ok) { if (!ok) badInput(); }
QString missing() { return QCoreApplication::translate("Filters", "filter.txt が見つかりません。"); }

// iconv rejects malformed byte sequences. Silently accepting a replacement character
// could change a condition or make two destination folders indistinguishable.
std::optional<QString> decode(const QByteArray& bytes, const char* codec) {
    bool lossy = false;
    const auto result = mail::native_detail::Decoder(codec)(
        {bytes.constData(), static_cast<size_t>(bytes.size())}, lossy);
    if (lossy || result.find('\0') != std::string::npos) return {};
    return QString::fromStdString(result);
}
bool isRuleFile(const QString& name) {
    return name.compare("filter.txt", Qt::CaseInsensitive) == 0;
}
bool isMailFolder(const QString& name) {
    static const QStringList names{"受信","送信済み","未送信","草稿","ゴミ箱","User"};
    return names.contains(name);
}

struct Detected {
    QMap<QString,Source> accounts;
    int total = 0;
    void found(const QString& account) {
        if (!accounts.contains(account)) accounts.insert(account, {account, {}, missing()});
        require(accounts.size() <= maxAccounts);
    }
    void add(const QString& account, QByteArray bytes) {
        found(account);
        auto& src = accounts[account];
        require(!src.error.isEmpty() && bytes.size() <= maxFileBytes);
        total += bytes.size();
        require(total <= maxTotalBytes);
        src.bytes = std::move(bytes);
        src.error.clear();
    }
};

QByteArray readAt(QFile& file, qint64 pos, qint64 n) {
    require(pos >= 0 && n >= 0 && n <= maxFileBytes + 65536 && file.seek(pos));
    auto data = file.read(n);
    require(data.size() == n);
    return data;
}

quint16 u16(const QByteArray& a, int pos) { return qFromLittleEndian<quint16>(a.constData()+pos); }
quint32 u32(const QByteArray& a, int pos) { return qFromLittleEndian<quint32>(a.constData()+pos); }

// Only classic, single-volume ZIP is read. No member is ever extracted to disk.
// Matching entries are bounded before allocation, checked against their local
// headers, inflated as raw deflate, and checked against the declared CRC.
QByteArray readEntry(QFile& file, const QByteArray& header, const QByteArray& name,
                     qint64 directoryStart) {
    const qint64 pos = u32(header,42), packed = u32(header,20), size = u32(header,24);
    const auto crc = u32(header,16);
    require(size <= maxFileBytes && packed <= maxFileBytes + 65536);
    const auto local = readAt(file,pos,30);
    require(u32(local,0) == 0x04034b50 && u16(local,6) == u16(header,8)
            && u16(local,8) == u16(header,10) && u16(local,26) == name.size()
            && readAt(file,pos+30,name.size()) == name);
    if (!(u16(local,6) & 8)) {
        require(u32(local,14) == crc && u32(local,18) == packed && u32(local,22) == size);
    }
    const auto start = pos + 30 + name.size() + u16(local,28);
    require(start + packed <= directoryStart);
    auto input = readAt(file,start,packed);
    QByteArray bytes;
    if (u16(header,10) == 0) {
        require(packed == size);
        bytes = std::move(input);
    } else {
        bytes.resize(size + 1);
        z_stream stream{};
        stream.next_in = reinterpret_cast<Bytef*>(input.data());
        stream.avail_in = input.size();
        stream.next_out = reinterpret_cast<Bytef*>(bytes.data());
        stream.avail_out = bytes.size();
        require(inflateInit2(&stream,-MAX_WBITS) == Z_OK);
        const int rc = inflate(&stream,Z_FINISH);
        inflateEnd(&stream);
        require(rc == Z_STREAM_END && stream.total_in == quint64(packed)
                && stream.total_out == quint64(size));
        bytes.resize(size);
    }
    require(crc32(0, reinterpret_cast<const Bytef*>(bytes.constData()), bytes.size()) == crc);
    return bytes;
}

// Include implicit parents in the conflict check, including those of skipped
// files. Detect normalized/case-insensitive collisions without altering names.
class Names {
    struct Node { QString name; bool dir; bool explicitEntry; };
    QHash<QString,Node> nodes;
    qint64 keyBytes = 0;
public:
    QStringList check(QString path, bool dir) {
        if (dir) path.chop(1);
        require(path.toUtf8().size() <= 4095);
        const QStringList parts = path.split('/');
        require(parts.size() <= 64);
        QString key;
        for (int i=0; i<parts.size(); ++i) {
            const auto& part = parts.at(i);
            const bool last = i+1 == parts.size(), folder = !last || dir;
            require(mail::native_detail::safePart(part.toStdString()));
            const auto normalized = part.normalized(QString::NormalizationForm_C).toCaseFolded();
            require(normalized != ".mailfiles-v1" && normalized != ".ggmail");
            key += '/' + normalized;
            auto it = nodes.find(key);
            if (it == nodes.end()) {
                keyBytes += key.size()*2;
                require(keyBytes <= 32*1024*1024 && nodes.size() < 200000);
                nodes.insert(key,{part,folder,last});
            } else {
                require(it->name == part && it->dir == folder && !(last && it->explicitEntry));
                if (last) it->explicitEntry = true;
            }
        }
        return parts;
    }
};

QList<Source> scanZip(QFile& file) {
    const auto length = file.size();
    const auto tailSize = std::min<qint64>(length,65557);
    const auto tail = readAt(file,length-tailSize,tailSize);
    const int i = tail.lastIndexOf("PK\x05\x06");
    require(i >= 0 && i+22 <= tail.size() && i+22+u16(tail,i+20) == tail.size());
    const int count = u16(tail,i+10);
    const qint64 offset = u32(tail,i+16), size = u32(tail,i+12);
    require(u32(tail,i+4) == 0 && u16(tail,i+8) == count && count != 65535
            && offset+size == length-tailSize+i && size <= 64*1024*1024);
    qint64 cursor = offset, sum = 0;
    Detected found;
    Names names;
    for (int j=0; j<count; ++j) {
        const auto h = readAt(file,cursor,46);
        const int flags = u16(h,8), method = u16(h,10), n = u16(h,28);
        require(u32(h,0)==0x02014b50 && u16(h,34)==0 && !(flags & ~0x080e)
                && (method==0 || method==8) && n>0 && n<=4095);
        const auto nameBytes = readAt(file,cursor+46,n);
        const auto name = decode(nameBytes, (flags & 0x800) ? "UTF-8" : "CP932");
        require(name.has_value());
        cursor += 46+n+u16(h,30)+u16(h,32);
        require(cursor <= offset+size && qint64(u32(h,42))+30+n+u32(h,20) <= offset);
        const bool dir = name->endsWith('/');
        const auto attrs = u32(h,38), type = (attrs>>16)&S_IFMT;
        sum += u32(h,24);
        require(sum <= 16LL*1024*1024*1024 && !(attrs&0x400)
                && (!type || type == unsigned(dir ? S_IFDIR : S_IFREG))
                && (dir ? u32(h,24)==0 : !(attrs&0x10)));
        const auto parts = names.check(*name, dir);
        if (parts.size()<3 || parts[0]!="MailData" || parts[1].toCaseFolded()=="remote")
            continue;
        if (!dir && parts.size()==3 && isRuleFile(parts[2]))
            found.add(parts[1], readEntry(file,h,nameBytes,offset));
        else if ((dir || parts.size()>3) && isMailFolder(parts[2])) found.found(parts[1]);
    }
    require(cursor == offset+size);
    return found.accounts.values();
}

namespace fs = mail::fs;
QList<Source> scanFile(const fs::path& path, const QString& account = {}) {
    auto handle = mail::native_detail::openFile(path,false);
    QFile f;
    require(handle.fd >= 0 && f.open(handle.fd,QIODevice::ReadOnly));
    const auto name = QString::fromStdString(path.filename().string());
    if (name.endsWith(".zip",Qt::CaseInsensitive)) return scanZip(f);
    require(isRuleFile(name) && f.size() <= maxFileBytes);
    return {{account,readAt(f,0,f.size()),{}}};
}

QList<Source> scanDirectory(const fs::path& root) {
    Detected found;
    int entries = 0;
    QSet<QString> seen;
    // Do not treat a message named filter.txt inside a mailbox as a rule
    // file when the user has selected an individual account directory.
    bool selectedAccount = false;
    std::optional<fs::path> single;
    for (const auto& entry : fs::directory_iterator(root)) {
        require(++entries <= 100000);
        const auto name = QString::fromStdString(entry.path().filename().string());
        if (isRuleFile(name)) {
            require(!single.has_value());
            single = entry.path();
        }
        if (isMailFolder(name) && fs::is_directory(entry.symlink_status())) selectedAccount = true;
    }
    if (selectedAccount || single.has_value()) {
        const QString account = QString::fromStdString(root.filename().string());
        if (single) return scanFile(*single,account);
        return {{account,{},missing()}};
    }
    for (const auto& entry : fs::directory_iterator(root)) {
        const auto name = QString::fromStdString(entry.path().filename().string());
        if (name.toCaseFolded()==".ggmail" || name.toCaseFolded()=="remote" ||
            !fs::is_directory(entry.symlink_status())) continue;
        const QString key = name.normalized(QString::NormalizationForm_C).toCaseFolded();
        require(!seen.contains(key));
        seen.insert(key);
        for (const auto& child : fs::directory_iterator(entry.path())) {
            require(++entries <= 100000);
            const auto leaf = QString::fromStdString(child.path().filename().string());
            if (isRuleFile(leaf)) found.add(name,scanFile(child.path()).first().bytes);
            if (isMailFolder(leaf) && fs::is_directory(child.symlink_status())) found.found(name);
        }
    }
    return found.accounts.values();
}

} // namespace

QList<Source> sources(const QString& path) {
    try {
        const fs::path p = QFileInfo(path).absoluteFilePath().toStdString();
        require(p != p.root_path());
        if (!fs::is_directory(fs::symlink_status(p))) return scanFile(p);
        for (auto ancestor = p; ancestor != p.root_path(); ancestor = ancestor.parent_path())
            require(fs::is_directory(fs::symlink_status(ancestor)));
        return scanDirectory(p);
    } catch (const fs::filesystem_error&) {
        badInput();
    }
}


namespace {
struct Unsupported {};
void supported(bool yes) { if (!yes) throw Unsupported{}; }

struct Tokens {
    QStringView left;
    void space() {
        while (!left.isEmpty() && left.front().isSpace()) left = left.sliced(1);
    }
    bool take(QStringView s) {
        space();
        if (!left.startsWith(s)) return false;
        left = left.sliced(s.size());
        return true;
    }
    bool done() { space(); return left.isEmpty(); }
    QString quoted() {
        supported(take(u"\""));
        QString result;
        while (!left.isEmpty()) {
            QChar ch = left.front();
            left = left.sliced(1);
            if (ch == '"') return result;
            if (ch == '\\') {
                supported(!left.isEmpty());
                ch = left.front();
                left = left.sliced(1);
                supported(ch == '\\' || ch == '"');
            }
            supported(ch.unicode() >= 32 && ch.unicode()!=127);
            result += ch;
        }
        throw Unsupported{};
    }
};

Obj predicate(Tokens& t) {
    const auto label = t.quoted();
    supported(t.take(u"が"));
    const auto value = t.quoted();
    Obj node{{"value",value},{"case",false}};
    if (label=="本文") node["field"]="body";
    else if (label=="本文(引用行除外)") node["field"]="bodyPlain";
    else if (label=="添付ファイル名") node["field"]="attachment";
    else {
        static const QRegularExpression header(R"(^[a-zA-Z0-9_-]+:(?:/[a-zA-Z0-9_-]+:)*$)");
        supported(header.match(label).hasMatch());
        const auto key = label.chopped(1).toLower();
        static const QStringList builtins{"from","reply-to","subject","to","cc","bcc"};
        if (builtins.contains(key)) node["field"]=key;
        else { node["field"]="header"; node["name"]=label; }
    }
    if (t.take(u"を含まない")) { node["op"]="contains"; node["not"]=true; }
    else if (t.take(u"を含む")) node["op"]="contains";
    else if (t.take(u"である")) node["op"]="eq";
    else if (t.take(u"でない")) { node["op"]="eq"; node["not"]=true; }
    else if (t.take(u"で始まる")) node["op"]="starts";
    else if (t.take(u"で終わる")) node["op"]="ends";
    else throw Unsupported{}; // Includes unverified regular-expression dialects.
    if (t.take(u"(大文字小文字を区別)")) node["case"]=true;
    supported(!value.isEmpty() || node["op"]=="eq");
    return node;
}

// At one level only AND or only OR is legal; there is no implicit precedence.
Obj expression(Tokens& t, int depth, int& count) {
    supported(depth <= 7);
    Arr children;
    QString join;
    while (true) {
        supported(++count <= 256);
        if (t.take(u"(")) {
            children.append(expression(t,depth+1,count));
            supported(t.take(u")"));
        } else children.append(predicate(t));
        QString op;
        if (t.take(u"かつ")) op="all";
        else if (t.take(u"または")) op="any";
        else break;
        supported(join.isEmpty() || op==join);
        join = op;
    }
    if (join.isEmpty()) return children.at(0).toObject();
    return {{join,children}};
}

QString resolve(const QString& raw, const QSet<QString>& folders) {
    // Unqualified paths in filter.txt are relative to the receive tree.
    // A leading escaped backslash denotes an explicit account-level folder.
    QString name = raw;
    const bool absolute = name.startsWith('\\');
    if (absolute) name.remove(0,1);
    name.replace('\\','/');
    const auto parts = name.split('/');
    supported(parts.size()<=64 && name.toUtf8().size()<=4095);
    for (const auto& part : parts)
        supported(mail::native_detail::safePart(part.toStdString()));
    if (absolute) {
        supported(isMailFolder(parts.first()));
        return folders.contains(name) ? name : QString{};
    }
    const auto relative = "受信/" + name;
    const bool explicitFolder = isMailFolder(parts.first()) && folders.contains(name);
    if (explicitFolder && folders.contains(relative)) return {}; // do not guess
    if (explicitFolder) return name;
    return folders.contains(relative) ? relative : QString{};
}

Arr actions(Tokens& t, const QSet<QString>& folders, Obj& rule, bool& unresolved) {
    Arr list;
    bool copyFirst = false;
    do {
        Obj item;
        if (t.take(u"合成") || t.take(u"継続")) rule["next"]=true;
        else if (t.take(u"コピーを先にする")) copyFirst=true;
        else if (t.take(u"既読にする") || t.take(u"既読")) item={{"type","read"},{"value","1"}};
        else if (t.take(u"未読にする") || t.take(u"未読")) item={{"type","read"},{"value","0"}};
        else if (t.take(u"マークを外す")) item={{"type","mark"},{"value","0"}};
        else if (t.take(u"マークする") || t.take(u"マーク")) item={{"type","mark"},{"value","1"}};
        else {
            const auto raw = t.quoted();
            if (t.take(u"に移動する")) item["type"]="move";
            else if (t.take(u"にコピーする")) item["type"]="copy";
            else throw Unsupported{};
            item["target"]=raw;
            const auto value = resolve(raw,folders);
            item["value"]=value;
            unresolved |= value.isEmpty();
        }
        if (!item.isEmpty()) list.append(item);
        supported(list.size() <= 64);
    } while (t.take(u"+"));
    supported(t.done() && !list.isEmpty());
    if (copyFirst) {
        bool copied=false;
        for (qsizetype i=0; i<list.size(); ++i) {
            auto obj=list.at(i).toObject();
            if (obj["type"]=="copy") {
                obj["before"]=true;
                list[i]=obj;
                copied=true;
            }
        }
        supported(copied);
    }
    return list;
}

Obj fromRecord(const QStringList& lines, int start, int end, const QSet<QString>& folders) {
    auto header = lines.at(start).split('\t');
    QString name = header.takeFirst();
    const auto raw = lines.sliced(start,end-start).join('\n');
    Obj rule{{"id",uuid()},{"name",name},{"enabled",true},{"direction","in"},
             {"mode","both"},{"next",false},{"line",start+1},{"raw",raw}};
    try {
        supported(!name.trimmed().isEmpty() && name.size()<=512 && raw.size()<=maxLine);
        bool mode=false, dir=false;
        for (const auto& f : header) {
            if (f=="無効") rule["enabled"]=false;
            else if (f=="合成") rule["next"]=true;
            else if (!dir && (f=="受信メール用" || f=="送信メール用" || f=="送受信用")) {
                rule["direction"]=f=="送信メール用" ? "out" : f=="送受信用" ? "both" : "in";
                dir=true;
            } else if (!mode && (f=="手動のみ" || f=="自動のみ")) {
                rule["mode"]=f=="手動のみ" ? "manual" : "auto";
                mode=true;
            } else throw Unsupported{};
        }
        const auto body = lines.sliced(start+1,end-start-1).join('\n');
        Tokens tokens{body};
        int count=0;
        const auto test = expression(tokens,0,count);
        supported(tokens.take(u"→"));
        bool unresolved=false;
        const auto result = actions(tokens,folders,rule,unresolved);
        rule["condition"]=test;
        rule["actions"]=result;
        if (unresolved) {
            rule["unresolved"]=true;
            rule["error"]=QCoreApplication::translate("Filters", "移動先またはコピー先を指定してください。");
        }
    } catch (const Unsupported&) {
        rule["error"]=QCoreApplication::translate("Filters", "未対応または禁止された設定です。原文を確認してください。");
    }
    return rule;
}

} // namespace

Import parse(const QByteArray& bytes, const QStringList& folders, const QString& encoding) {
    Import result;
    const auto invalid = QCoreApplication::translate("Filters",
        "設定を読み取れません。文字コード、構文、サイズを確認してください。");
    if (bytes.size()>maxFileBytes || bytes.contains('\0')) {
        result.error=invalid;
        return result;
    }
    const bool bom = bytes.startsWith("\xef\xbb\xbf");
    const auto utf8 = decode(bom ? bytes.mid(3) : bytes, "UTF-8");
    const auto cp932 = bom ? std::optional<QString>{} : decode(bytes,"CP932");
    result.ambiguous = encoding.isEmpty() && utf8 && cp932 && *utf8!=*cp932;
    result.encoding = encoding.isEmpty() ? (utf8 ? "UTF-8" : "CP932") : encoding.toUpper();
    if ((result.encoding!="UTF-8" && result.encoding!="CP932")
        || !(result.encoding=="UTF-8" ? utf8 : cp932)) {
        result.error=invalid;
        return result;
    }
    QString text = result.encoding=="UTF-8" ? *utf8 : *cp932;
    if (text.trimmed().isEmpty()) return result;
    text.replace("\r\n","\n");
    if (text.contains('\r') || text.count('\n') > 100000) {
        result.error=invalid;
        return result;
    }

    const auto lines = text.split('\n');
    const QSet<QString> known(folders.cbegin(),folders.cend());
    int begin = -1;
    for (int i=0; i<=lines.size(); ++i) {
        if (i<lines.size()) {
            const auto& line = lines.at(i);
            if (line.trimmed().isEmpty()) continue;
            if (line.front().isSpace()) {
                if (begin<0) { result.error=invalid; return result; }
                continue;
            }
        }
        if (begin>=0) {
            int end=i;
            while (end>begin && lines.at(end-1).trimmed().isEmpty()) --end;
            // A title with no indented record could also be a broken continuation.
            // Do not light up the other rules when boundaries are ambiguous.
            if (end<=begin+1 || result.rules.size()>=maxRules) {
                result.error=invalid;
                result.rules={};
                return result;
            }
            result.rules.append(fromRecord(lines,begin,end,known));
        }
        begin=i;
    }
    return result;
}

} // namespace gg
