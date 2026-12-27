#include "filters.hpp"

#include <QCoreApplication>
#include <QDateTime>
#include <QDeadlineTimer>
#include <algorithm>
#include <memory>
#include <optional>

#define PCRE2_CODE_UNIT_WIDTH 16
#include <pcre2.h>

namespace {

// PCRE2 の既定値だけに頼らない。単一の検索にも時間、深さ、ヒープ、
// バックトラックの上限を設ける。上限超過は「不一致」ではなく判定保留。
using Pattern = std::unique_ptr<pcre2_code, decltype(&pcre2_code_free)>;
Pattern compilePattern(const QString& pattern, bool caseSensitive) {
    if (pattern.size() > 2048) return {nullptr, pcre2_code_free};
    int error;
    PCRE2_SIZE offset;
    uint32_t flags = PCRE2_UTF | PCRE2_UCP | PCRE2_AUTO_CALLOUT | PCRE2_NEVER_BACKSLASH_C;
    if (!caseSensitive) flags |= PCRE2_CASELESS;
    return {pcre2_compile(pattern.utf16(), pattern.size(), flags, &error, &offset, nullptr),
            pcre2_code_free};
}

int checkDeadline(pcre2_callout_block*, void* context) {
    return static_cast<QDeadlineTimer*>(context)->hasExpired() ? PCRE2_ERROR_CALLOUT : 0;
}

std::optional<bool> regexTest(const Pattern& code, const QString& text) {
    if (!code) return std::nullopt;
    std::unique_ptr<pcre2_match_data, decltype(&pcre2_match_data_free)> data(
        pcre2_match_data_create_from_pattern(code.get(), nullptr), pcre2_match_data_free);
    std::unique_ptr<pcre2_match_context, decltype(&pcre2_match_context_free)> context(
        pcre2_match_context_create(nullptr), pcre2_match_context_free);
    if (!data || !context) return std::nullopt;
    QDeadlineTimer deadline(75, Qt::PreciseTimer);
    pcre2_set_match_limit(context.get(), 100000);
    pcre2_set_depth_limit(context.get(), 512);
    pcre2_set_heap_limit(context.get(), 4096);
    pcre2_set_callout(context.get(), checkDeadline, &deadline);
    int result = pcre2_match(code.get(), text.utf16(), text.size(), 0, 0, data.get(), context.get());
    if (deadline.hasExpired()) return std::nullopt;
    if (result == PCRE2_ERROR_NOMATCH) return false;
    if (result < 0) return std::nullopt;
    return true;
}

using gg::Obj;
using gg::Arr;

bool oneOf(const QString& s, std::initializer_list<const char*> items) {
    for (auto item : items) if (s == QLatin1String(item)) return true;
    return false;
}

bool optionalBool(const Obj& obj, const char* key) {
    return !obj.contains(key) || obj[key].isBool();
}

bool validFolder(const QString& name, const QStringList& folders) {
    if (name.isEmpty() || name.contains('\\') || name.contains(':')) return false;
    for (auto ch : name) if (ch.unicode() < 32 || ch.unicode() == 127) return false;
    for (const auto& part : name.split('/'))
        if (part.isEmpty() || part == "." || part == "..") return false;
    return folders.contains(name);
}

// '/' は複数種類のヘッダーの区切り。末尾のコロンの有無は区別しない。
QStringList headerNames(const QString& input) {
    if (input.size() > 1024) return {};
    auto names = input.trimmed().toLower().split('/');
    for (auto& name : names) {
        name = name.trimmed();
        if (name.endsWith(':')) name.chop(1);
        if (name.isEmpty()) return {};
        for (auto c : name)
            if (c.unicode() < 33 || c.unicode() > 126 || c == ':') return {};
    }
    return names;
}

QString invalidCondition() {
    return QCoreApplication::translate("Filters", "条件の対象・比較方法・値を確認してください。");
}

QString validateNode(const Obj& node, int depth, int& remaining) {
    if (--remaining < 0 || depth > 7)
        return QCoreApplication::translate("Filters", "条件の上限は括弧7階層、合計256項目です。");
    if (!optionalBool(node, "not")) return invalidCondition();
    if (node.contains("all") || node.contains("any")) {
        for (auto it = node.begin(); it != node.end(); ++it)
            if (!oneOf(it.key(), {"all","any","not"})) return invalidCondition();
        if (node.contains("all") && node.contains("any")) return invalidCondition();
        const Arr children = node[node.contains("all") ? "all" : "any"].toArray();
        if (children.isEmpty()) return invalidCondition();
        for (const auto& child : children) {
            auto problem = validateNode(child.toObject(), depth + 1, remaining);
            if (!problem.isEmpty()) return problem;
        }
        return {};
    }

    for (auto it = node.begin(); it != node.end(); ++it)
        if (!oneOf(it.key(), {"field","name","op","value","case","not"})) return invalidCondition();
    const auto field = node["field"].toString();
    const auto op = node["op"].toString();
    const auto value = node["value"].toString();
    if (!node["value"].isString() || value.size() > 65536 || value.contains(QChar::Null)
        || !optionalBool(node, "case")) return invalidCondition();
    if (field == "date" || field == "size") {
        if (!oneOf(op, {"eq","lt","le","gt","ge"})) return invalidCondition();
        if (field == "size") {
            bool ok;
            value.toULongLong(&ok);
            if (!ok || value.contains('-') || value.trimmed() != value) return invalidCondition();
        } else if (!QDateTime::fromString(value, Qt::ISODate).isValid()) return invalidCondition();
    } else if (field == "read" || field == "mark") {
        if (op != "eq" || !oneOf(value, {"1","0"})) return invalidCondition();
    } else {
        if (!oneOf(field, {"from","reply-to","to","cc","bcc","subject","header","body",
                           "bodyPlain","attachment","extension","color"})
            || !oneOf(op, {"eq","contains","starts","ends","regex"})
            || (value.isEmpty() && op != "eq")) return invalidCondition();
        if (field == "header" && headerNames(node["name"].toString()).isEmpty())
            return invalidCondition();
        if (op == "regex" && !compilePattern(value, node["case"].toBool()))
            return QCoreApplication::translate("Filters", "正規表現が不正、または2,048文字を超えています。");
    }
    return {};
}

template<class T> bool compare(const T& a, const T& b, const QString& op) {
    if (op == "lt") return a < b;
    if (op == "le") return a <= b;
    if (op == "gt") return a > b;
    if (op == "ge") return a >= b;
    return a == b;
}

QString header(const mail::Message& message, const QString& field) {
    auto key = field.toStdString();
    QStringList values;
    bool present = false;
    for (const auto& [name, value] : message.headers) {
        if (name != key) continue;
        present = true;
        if (!value.empty()) values.append(QString::fromStdString(value));
    }
    if (present) return values.join('\n');
    // 草稿など、主要ヘッダーしか持たない入力にも対応。
    if (field == "from") return QString::fromStdString(message.from);
    if (field == "to") return QString::fromStdString(message.to);
    if (field == "subject") return QString::fromStdString(message.subject);
    if (field == "date") return QString::fromStdString(message.date);
    return {};
}

QString withoutQuotes(const QString& body) {
    QString result;
    result.reserve(body.size());
    bool first = true;
    for (auto line : QStringView(body).tokenize(u'\n')) {
        auto trimmed = line.trimmed();
        if (trimmed.startsWith(u'>') || trimmed.startsWith(u'＞')) continue;
        if (!first) result += '\n';
        result += line;
        first = false;
    }
    return result;
}

QString fieldLabel(const QString& field) {
    if (field == "from") return QCoreApplication::translate("Filters", "差出人");
    if (field == "reply-to") return QCoreApplication::translate("Filters", "返信先");
    if (field == "to") return QCoreApplication::translate("Filters", "宛先");
    if (field == "cc") return "Cc";
    if (field == "bcc") return "Bcc";
    if (field == "subject") return QCoreApplication::translate("Filters", "件名");
    if (field == "body") return QCoreApplication::translate("Filters", "本文");
    if (field == "bodyPlain") return QCoreApplication::translate("Filters", "本文（引用を除く）");
    if (field == "attachment") return QCoreApplication::translate("Filters", "添付名");
    if (field == "extension") return QCoreApplication::translate("Filters", "拡張子");
    if (field == "date") return QCoreApplication::translate("Filters", "日時");
    if (field == "size") return QCoreApplication::translate("Filters", "サイズ（バイト）");
    if (field == "read") return QCoreApplication::translate("Filters", "既読");
    if (field == "mark") return QCoreApplication::translate("Filters", "マーク");
    if (field == "color") return QCoreApplication::translate("Filters", "色");
    return field;
}

struct Evaluation {
    const mail::Message& message;
    const Obj& state;
    QStringList* trace;
    QString error;

    bool unavailable() {
        error = QCoreApplication::translate("Filters", "判定に必要な本文・ヘッダー・添付または状態を確認できません。");
        return false;
    }
    bool canRead(const QString& field) const {
        const auto& failed = message.unreadableHeaders;
        return failed.empty() || std::find(failed.begin(), failed.end(), field.toStdString()) == failed.end();
    }
    bool leaf(const Obj& node) {
        const auto field = node["field"].toString();
        const auto op = node["op"].toString();
        auto value = node["value"].toString();
        if (field == "size") {
            if (message.bytes == 0) return unavailable();
            return compare<qulonglong>(message.bytes, value.toULongLong(), op);
        }
        if (field == "read" || field == "mark") {
            if (!state[field].isBool()) return unavailable();
            return state[field].toBool() == (value == "1");
        }
        if (field == "date") {
            if (!canRead(field)) return unavailable();
            const auto input = header(message, field);
            auto date = QDateTime::fromString(input, Qt::RFC2822Date);
            if (!date.isValid()) date = QDateTime::fromString(input, Qt::ISODate);
            if (!date.isValid()) return unavailable();
            const auto target = QDateTime::fromString(value, Qt::ISODate);
            if (value.size() == 10) return compare(date.date(), target.date(), op);
            return compare(date, target, op);
        }

        QStringList texts;
        if (field == "color") {
            if (!state[field].isString()) return unavailable();
            texts.append(state[field].toString());
        } else if (field == "attachment" || field == "extension") {
            if (message.missing) return unavailable();
            if (field == "extension" && op == "eq" && value.startsWith('.')) value.remove(0, 1);
            for (const auto& path : message.attachments) {
                if (field == "attachment") texts.append(QString::fromStdString(path.filename().string()));
                else texts.append(QString::fromStdString(path.extension().string()).mid(1));
            }
        } else if (field == "body" || field == "bodyPlain") {
            if (!message.bodyAvailable || message.lossy) return unavailable();
            auto text = QString::fromStdString(message.body);
            texts.append(field == "bodyPlain" ? withoutQuotes(text) : text);
        } else {
            const auto fields = field == "header" ? headerNames(node["name"].toString()) : QStringList{field};
            for (const auto& name : fields) {
                if (!canRead(name)) return unavailable();
                texts.append(header(message, name));
            }
        }

        const bool exactCase = node["case"].toBool();
        const auto sensitivity = exactCase ? Qt::CaseSensitive : Qt::CaseInsensitive;
        Pattern pattern(nullptr, pcre2_code_free);
        if (op == "regex") pattern = compilePattern(value, exactCase);
        // 複数ヘッダーの肯定は OR。否定は OR の結果を反転するため AND になる。
        for (const auto& text : texts) {
            if (op == "eq" && text.compare(value, sensitivity) == 0) return true;
            if (op == "contains" && text.contains(value, sensitivity)) return true;
            if (op == "starts" && text.startsWith(value, sensitivity)) return true;
            if (op == "ends" && text.endsWith(value, sensitivity)) return true;
            if (op == "regex") {
                const auto match = regexTest(pattern, text);
                if (!match) {
                    error = QCoreApplication::translate("Filters", "正規表現の処理上限を超えたか、判定に失敗しました。");
                    return false;
                }
                if (*match) return true;
            }
        }
        return false;
    }

    bool test(const Obj& node, const QString& path) {
        const bool all = node.contains("all");
        bool matched = all;
        if (all || node.contains("any")) {
            const Arr children = node[all ? "all" : "any"].toArray();
            int n = 0;
            for (const auto& child : children) {
                auto childPath = trace ? path + "." + QString::number(++n) : QString();
                bool yes = test(child.toObject(), childPath);
                if (!error.isEmpty()) return false;
                matched = all ? (matched && yes) : (matched || yes);
            }
        } else {
            matched = leaf(node);
            if (!error.isEmpty()) return false;
        }
        if (node["not"].toBool()) matched = !matched;
        if (trace) {
            auto field = node["field"].toString();
            if (field == "header") field = node["name"].toString();
            else if (field.isEmpty()) field = all ? "AND" : "OR";
            else field = fieldLabel(field);
            if (node["not"].toBool()) field.prepend("NOT ");
            trace->append(path + "  " + field + "  " + (matched
                ? QCoreApplication::translate("Filters", "一致")
                : QCoreApplication::translate("Filters", "不一致")));
        }
        return matched;
    }
};

} // namespace

namespace gg {

QString validate(const Obj& rule, const QStringList& folders) {
    if (!rule["error"].toString().isEmpty()) return rule["error"].toString();
    const auto name = rule["name"].toString();
    if (name.trimmed().isEmpty() || name.size() > 512
        || !rule["enabled"].isBool() || !rule["next"].isBool()
        || (!optionalBool(rule, "excluded") && !rule["excluded"].isNull())
        || (rule.contains("error") && !rule["error"].isNull() && !rule["error"].isString())
        || !oneOf(rule["direction"].toString(), {"in","out","both"})
        || !oneOf(rule["mode"].toString(), {"manual","auto","both"}))
        return QCoreApplication::translate("Filters", "ルール名・有効状態・適用範囲を確認してください。");

    int remaining = 256;
    auto bad = validateNode(rule["condition"].toObject(), 0, remaining);
    if (!bad.isEmpty()) return bad;
    const auto actions = rule["actions"].toArray();
    if (actions.isEmpty() || actions.size() > 64)
        return QCoreApplication::translate("Filters", "動作は1件から64件まで指定してください。");
    for (const auto& item : actions) {
        const auto action = item.toObject();
        const auto type = action["type"].toString();
        const auto value = action["value"].toString();
        bool valid = oneOf(type, {"move","copy","read","mark","color","memo"})
            && action["value"].isString() && value.size() <= 65536 && !value.contains(QChar::Null)
            && optionalBool(action, "before") && (type == "copy" || !action["before"].toBool());
        for (auto it = action.begin(); it != action.end(); ++it)
            valid &= oneOf(it.key(), {"type","value","before","target"});
        if (type == "read" || type == "mark") valid &= oneOf(value, {"1","0"});
        if (!valid)
            return QCoreApplication::translate("Filters", "未対応または不正な動作が含まれています。");
        if ((type == "move" || type == "copy") && !validFolder(value, folders))
            return QCoreApplication::translate("Filters", "移動先またはコピー先を確認してください。");
    }
    return {};
}

Plan evaluate(const mail::Message& message, const Obj& state, const Obj& book,
              const QStringList& folders, bool outgoing, bool automatic, bool trace) {
    Plan plan;
    plan.after = state;
    if (automatic && !book[outgoing ? "autoOut" : "autoIn"].toBool()) return plan;
    const Arr rules = book["rules"].toArray();
    QList<Obj> copyActions;
    int position = 0;
    for (const auto& item : rules) {
        ++position;
        const Obj rule = item.toObject();
        if (rule["excluded"].toBool()) continue;
        const auto direction = rule["direction"].toString();
        const auto mode = rule["mode"].toString();
        // 無効な移行項目でも、解決待ちなら明示除外されるまで下位へ進めない。
        if (!rule.contains("error") || rule["error"].isNull() || (rule["error"].isString() && rule["error"].toString().isEmpty())) {
            if ((rule["enabled"].isBool() && !rule["enabled"].toBool())
                || direction == (outgoing ? "in" : "out")
                || mode == (automatic ? "manual" : "auto")) continue;
        }
        auto name = rule["name"].toString();
        auto why = validate(rule, folders);
        const auto number = trace ? QString::number(position) : QString();
        if (trace) plan.reasons.append(number + "  " + name);
        if (!why.isEmpty()) {
            plan.hold = name + "  " + why;
            break;
        }
        Evaluation evaluator{message, state, trace ? &plan.reasons : nullptr, {}};
        if (!evaluator.test(rule["condition"].toObject(), number)) {
            if (evaluator.error.isEmpty()) continue;
            plan.hold = name + "  " + evaluator.error;
            break;
        }
        plan.hits.append(name);
        const Arr actions = rule["actions"].toArray();
        for (const auto& item : actions) {
            auto action = item.toObject();
            auto type = action["type"].toString();
            auto value = action["value"].toString();
            if (type == "copy") copyActions.append(action);
            else if (type == "move") plan.after["folder"] = value;
            else if (type == "read" || type == "mark") plan.after[type] = (value == "1");
            else plan.after[type] = value;
        }
        if (!rule["next"].toBool()) {
            if (trace) plan.reasons.append(QCoreApplication::translate("Filters", "このルールで終了"));
            break;
        }
    }

    if (!plan.hold.isEmpty()) {
        plan.after = state;
        if (trace) plan.reasons.append(plan.hold);
        return plan;
    }
    // 合成後に複製することで、後のルールで変更された属性も反映する。
    for (const auto& action : copyActions) {
        if (plan.copies.size() == 4) {
            plan.reasons.append(QCoreApplication::translate("Filters", "コピーは先頭4件のみ適用します。"));
            break;
        }
        Obj copy = action["before"].toBool() ? state : plan.after;
        copy["folder"] = action["value"];
        plan.copies.append(copy);
    }
    return plan;
}

} // namespace gg
