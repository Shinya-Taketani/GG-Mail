#pragma once
#include "types.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <fcntl.h>
#include <iconv.h>
#include <stdexcept>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>
#include <utility>

namespace mail::native_detail {
using View = std::string_view;
constexpr std::size_t maxFile = 64u * 1024 * 1024;
constexpr std::size_t maxHeader = 512u * 1024;
constexpr std::size_t maxRecords = 50000;

[[noreturn]] inline void invalid() {
    throw std::runtime_error("秀丸メールの保存形式を確認できません。");
}
inline std::string lower(View input) {
    std::string out(input);
    for (auto& c : out) if ('A' <= c && c <= 'Z') c += 'a'-'A';
    return out;
}
inline View trim(View s) {
    const auto first = s.find_first_not_of(" \t\r");
    if (first == View::npos) return {};
    return s.substr(first, s.find_last_not_of(" \t\r") - first + 1);
}
inline bool safePart(View name) {
    return !name.empty() && name != "." && name != ".." && name.size() <= 255
        && name.find_first_of(":\\/") == View::npos
        && std::none_of(name.begin(), name.end(), [](unsigned char c){ return c < 32 || c == 127; });
}

// 先祖ディレクトリも含めリンクをたどらない。添付・HTML は O_PATH で属性だけを取得する。
struct Handle {
    int fd = -1;
    explicit Handle(int f): fd(f) {}
    Handle(const Handle&) = delete;
    Handle& operator=(const Handle&) = delete;
    Handle(Handle&& h) noexcept: fd(std::exchange(h.fd, -1)) {}
    ~Handle() { if (fd >= 0) ::close(fd); }
};
inline Handle openFile(const fs::path& path, bool metadataOnly) {
    constexpr int dirFlags = O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC;
    if (!path.is_absolute() || !path.has_filename()) return Handle(-1);
    Handle cur(::open("/", dirFlags));
    auto relative = path.relative_path();
    for (auto it = relative.begin(); it != relative.end(); ) {
        auto component = *it++;
        if (cur.fd < 0 || !safePart(component.native())) return Handle(-1);
        int flags = it != relative.end() ? dirFlags :
            (O_CLOEXEC | O_NOFOLLOW | (metadataOnly ? O_PATH : O_RDONLY | O_NONBLOCK | O_NOCTTY));
        Handle next(::openat(cur.fd, component.c_str(), flags));
        std::swap(next.fd, cur.fd);
    }
    struct stat st{};
    if (cur.fd < 0 || ::fstat(cur.fd, &st) || !S_ISREG(st.st_mode)) return Handle(-1);
    return cur;
}
inline bool resourceDir(View s) {
    return s == "受信HTML" || s == "送信HTML" || s == "受信添付" || s == "送信添付";
}
inline std::string load(const fs::path& account, const fs::path& path) {
    const auto rel = path.lexically_relative(account);
    if (!account.is_absolute() || account == account.root_path() || !path.is_absolute()
        || !rel.has_parent_path() || lower(path.extension().native()) != ".txt") invalid();
    for (const auto& part : account.relative_path()) if (!safePart(part.native())) invalid();
    for (const auto& part : rel) {
        const auto& p = part.native();
        if (!safePart(p) || resourceDir(p) || p == "受信ログ" || p == "送信ログ") invalid();
    }
    auto in = openFile(path, false);
    if (in.fd < 0) throw std::runtime_error("メールファイルを安全に開けません。");
    std::string buf;
    std::array<char, 65536> block{};
    while (true) {
        auto n = ::read(in.fd, block.data(), block.size());
        if (n == 0) break;
        if (n < 0) {
            if (errno == EINTR) continue;
            throw std::runtime_error("メールファイルの読み込みに失敗しました。");
        }
        if (buf.size() + static_cast<std::size_t>(n) > maxFile)
            throw std::runtime_error("メールファイルが読み込み上限の64 MiBを超えています。");
        buf.append(block.data(), static_cast<std::size_t>(n));
    }
    if (buf.empty() || buf.find('\0') != View::npos) invalid();
    return buf;
}

// FF は通常の改行として扱わない。先頭または LF 直後の管理行だけが区切りになる。
inline char marker(View line) {
    if (!line.starts_with("\f! ") || line.size() > 1024) invalid();
    line = trim(line.substr(3));
    if (line.empty() || View("rwq").find(line.front()) == View::npos) invalid();
    const char kind = line.front();
    while (!line.empty()) {
        const auto token = line.substr(0, line.find_first_of(" \t"));
        if (token.size() < 3 || token[1] != ':' || token[0] < 'a' || token[0] > 'z'
            || token.substr(2).find_first_not_of("0123456789abcdefABCDEF") != View::npos) invalid();
        line = trim(line.substr(token.size()));
    }
    return kind;
}

using Headers = std::vector<std::pair<std::string,std::string>>;
inline Headers headers(View& record) {
    Headers h;
    const auto size = record.size();
    while (!record.empty()) {
        auto newline = record.find('\n');
        if (newline == View::npos || size - record.size() + newline > maxHeader) invalid();
        View line = record.substr(0, newline);
        record.remove_prefix(newline + 1);
        if (line.ends_with('\r')) line.remove_suffix(1);
        if (line.empty()) {
            if (h.empty()) invalid();
            return h;
        }
        if (line.front() == ' ' || line.front() == '\t') {
            if (h.empty()) invalid();
            h.back().second.append(line);
            continue;
        }
        auto colon = line.find(':');
        if (colon == 0 || colon == View::npos || h.size() >= 4096) invalid();
        auto key = line.substr(0, colon);
        for (unsigned char c : key) if (c < 33 || c > 126) invalid();
        h.emplace_back(lower(key), trim(line.substr(colon + 1)));
    }
    invalid();
}
inline View get(const Headers& h, View name) {
    for (const auto& [key, value] : h) if (key == name) return trim(value);
    return {};
}
inline std::string charset(View contentType) {
    auto text = lower(contentType);
    auto pos = text.find("charset");
    if (pos == std::string::npos) return {};
    auto rest = trim(View(text).substr(pos + 7));
    if (!rest.starts_with('=')) return {};
    rest = trim(rest.substr(1));
    if (rest.starts_with('"')) rest.remove_prefix(1);
    return std::string(rest.substr(0, rest.find_first_of(";\" \t")));
}

// MIME の charset は通信時の情報。解析済みの日本語は ISO-2022-JP 表記でも主に CP932。
inline const char* encoding(const Headers& h, bool& lossy) {
    auto storage = lower(get(h, "x-turukame-charset"));
    if (storage == "utf-8" || storage == "utf8") return "UTF-8";
    if (!storage.empty() && storage != "cp932" && storage != "shift_jis") lossy = true;
    auto cs = charset(get(h, "x-body-content-type"));
    if (cs.empty()) cs = charset(get(h, "content-type"));
    if (cs == "gb2312" || cs == "gbk" || cs == "gb18030") return "GB18030";
    if (cs == "iso-8859-1") return "ISO-8859-1";
    if (cs == "windows-1252") return "WINDOWS-1252";
    if (cs == "big5") return "BIG5";
    if (cs == "euc-kr") return "CP949";
    if (!cs.empty() && cs != "us-ascii" && cs != "iso-2022-jp" && cs != "shift_jis"
        && cs != "windows-31j" && cs != "cp932") lossy = true;
    return "CP932";
}
class Decoder {
    iconv_t cd;
public:
    explicit Decoder(const char* src) : cd(::iconv_open("UTF-8", src)) {
        if (cd == reinterpret_cast<iconv_t>(-1))
            throw std::runtime_error("メールの文字コードを変換できません。");
    }
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;
    ~Decoder() { ::iconv_close(cd); }
    std::string operator()(View bytes, bool& lossy) const {
        ::iconv(cd, nullptr, nullptr, nullptr, nullptr);
        char* p = const_cast<char*>(bytes.data());
        std::size_t left = bytes.size();
        std::string out;
        std::array<char, 8192> block;
        while (left) {
            auto dst = block.data();
            auto free = block.size();
            auto code = ::iconv(cd, &p, &left, &dst, &free);
            const auto e = errno;
            out.append(block.data(), block.size()-free);
            if (code != static_cast<std::size_t>(-1) || e == E2BIG) continue;
            if ((e != EILSEQ && e != EINVAL) || !left) invalid();
            lossy = true;
            out += "\xef\xbf\xbd";
            ++p;
            --left;
        }
        return out;
    }
};

inline fs::path resource(const fs::path& account, std::string ref, bool isHtml) {
    // CP932 の 2 バイト目にも 0x5c が現れるため、UTF-8 に変換してから分解する。
    std::replace(ref.begin(), ref.end(), '\\', '/');
    const View text(ref);
    const auto dir = text.substr(0, text.find('/'));
    if (!resourceDir(dir) || dir.ends_with("HTML") != isHtml) return {};
    fs::path target = account;
    View rest = text;
    while (!rest.empty()) {
        const auto pos = rest.find('/');
        const auto part = rest.substr(0, pos);
        if (!safePart(part)) return {};
        target /= part;
        if (pos == View::npos) break;
        rest.remove_prefix(pos + 1);
        if (rest.empty()) return {};
    }
    if (openFile(target, true).fd < 0) return {};
    return target;
}
inline Message parse(const fs::path& account, const fs::path& file, View data) {
    const auto bytes = data.size();
    auto h = headers(data);
    Message msg;
    msg.file = file;
    Decoder decode(encoding(h, msg.lossy));
    msg.subject = decode(get(h, "subject"), msg.lossy);
    msg.from = decode(get(h, "from"), msg.lossy);
    msg.to = decode(get(h, "to"), msg.lossy);
    msg.date = decode(get(h, "date"), msg.lossy);
    msg.body = decode(data, msg.lossy);
    msg.bytes = bytes;
    for (const auto& [name,value] : h) {
        bool issue = false;
        const auto decoded = decode(trim(value), issue);
        if (issue) msg.unreadableHeaders.push_back(name);
        msg.headers.emplace_back(name, decoded);
    }
    // 添付参照は秀丸の内部記録。外国語の本文と同一のコードとは限らない。
    const auto storage = lower(get(h, "x-turukame-charset"));
    Decoder decodePath(storage == "utf-8" || storage == "utf8" ? "UTF-8" : "CP932");
    for (const auto& [key,value] : h) {
        const bool html = key == "x-html";
        if (!html && key != "x-attach") continue;
        bool broken = false;
        auto ref = decodePath(trim(value), broken);
        auto target = broken ? fs::path{} : resource(account, std::move(ref), html);
        msg.lossy |= broken;
        if (target.empty()) ++msg.missing;
        else (html ? msg.html : msg.attachments).push_back(std::move(target));
    }
    return msg;
}
} // namespace mail::native_detail

namespace mail {
template<class Tag>
inline std::vector<Message> readTagged(const fs::path& account, const fs::path& file, Tag tag) {
    const auto data = native_detail::load(account, file);
    std::string_view input(data);
    std::vector<Message> out;
    std::size_t count = 0;
    while (!input.empty()) {
        const auto record = input;
        auto eol = input.find('\n');
        if (eol == input.npos || ++count > native_detail::maxRecords) native_detail::invalid();
        auto kind = native_detail::marker(input.substr(0, eol));
        input.remove_prefix(eol+1);
        auto next = input.find("\n\f! ");
        const auto len = next == input.npos ? input.size() : next+1;
        // q: は本文を持たない補助レコード。受信メールと二重に計上しない。
        if (kind != 'q') {
            out.push_back(native_detail::parse(account, file, input.substr(0, len)));
            out.back().outgoing = kind == 'w';
            tag(out.back(), record.substr(0, eol + 1 + len));
        }
        input.remove_prefix(len);
    }
    return out;
}
inline std::vector<Message> readNative(const fs::path& account, const fs::path& file) {
    return readTagged(account, file, [](Message&,std::string_view){});
}
} // namespace mail
