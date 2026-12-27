#pragma once

#include "types.hpp"
#include "application/runtime_sources.hpp"

#include <algorithm>
#include <array>
#include <cerrno>
#include <cstdio>
#include <ctime>
#include <fcntl.h>
#include <functional>
#include <stdexcept>
#include <string_view>
#include <sys/random.h>
#include <sys/stat.h>
#include <unistd.h>

namespace mail {
class DraftResourceUnavailable : public std::runtime_error {
public:
    DraftResourceUnavailable():std::runtime_error("draft resources unavailable") {}
};
namespace draft_detail {
using View = std::string_view;
using std::string;
constexpr std::size_t MiB = 1024 * 1024;
constexpr View digits = "0123456789ABCDEF";
constexpr View alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
constexpr View plain = "Content-Type: text/plain; charset=UTF-8\r\nContent-Transfer-Encoding: base64\r\n\r\n";

inline void require(bool ok) {
    if (!ok) throw std::runtime_error("draft operation failed");
}

struct Fd {
    int value;
    explicit Fd(int fd) : value(fd) {
        if(fd<0&&(errno==EMFILE||errno==ENFILE))throw DraftResourceUnavailable();
        require(fd >= 0);
    }
    Fd(const Fd&) = delete;
    Fd& operator=(const Fd&) = delete;
    ~Fd() { if (value >= 0) ::close(value); }
};

// Anchor every lookup to a directory descriptor. O_NOFOLLOW on the last
// component alone would still let a parent symlink redirect a write.
inline int directory(const fs::path& path) {
    require(path.is_absolute() && path.native().find('\0') == string::npos);
    Fd current(::open("/", O_PATH | O_DIRECTORY | O_CLOEXEC));
    for (const auto& part : path.relative_path()) {
        if (part.empty() || part == ".") continue;
        require(part != "..");
        Fd next(::openat(current.value, part.c_str(), O_PATH | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        std::swap(current.value, next.value);
    }
    return ::openat(current.value, ".", O_DIRECTORY | O_RDONLY | O_CLOEXEC);
}

inline string readFile(const fs::path& path, std::size_t cap) {
    require(!path.empty() && path.native().find('\0') == string::npos);
    std::error_code ec;
    const auto absolute = fs::absolute(path, ec);
    require(!ec);
    Fd parent(directory(absolute.parent_path()));
    Fd file(::openat(parent.value, absolute.filename().c_str(),
                     O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NONBLOCK | O_NOCTTY));
    struct stat st{};
    require(::fstat(file.value, &st) == 0 && S_ISREG(st.st_mode)
            && st.st_size >= 0 && static_cast<std::size_t>(st.st_size) <= cap);
    string data;
    data.reserve(static_cast<std::size_t>(st.st_size));
    std::array<char, 32768> buffer{};
    for (;;) {
        const auto n = ::read(file.value, buffer.data(), buffer.size());
        if (n < 0 && errno == EINTR) continue;
        require(n >= 0 && data.size() + static_cast<std::size_t>(n) <= cap);
        if (!n) break;
        data.append(buffer.data(), static_cast<std::size_t>(n));
    }
    require(data.size() == static_cast<std::size_t>(st.st_size));
    return data;
}

inline string identifier() {
    if(const auto injected=runtime::injectedId()){
        string id;
        for(char c:*injected)if(c!='-')id+=c>='a'&&c<='f'?char(c-'a'+'A'):c;
        return id; // Keep the existing 32-digit uppercase draft format.
    }
    std::array<unsigned char, 16> data{};
    std::size_t pos = 0;
    while (pos < data.size()) {
        const auto n = ::getrandom(data.data() + pos, data.size() - pos, 0);
        if (n < 0 && errno == EINTR) continue;
        require(n > 0);
        pos += static_cast<std::size_t>(n);
    }
    string id;
    for (auto c : data) { id += digits[c >> 4]; id += digits[c & 15]; }
    return id;
}

inline string utcDate() {
    static constexpr const char* days[] = {"Sun","Mon","Tue","Wed","Thu","Fri","Sat"};
    static constexpr const char* months[] = {"Jan","Feb","Mar","Apr","May","Jun",
                                              "Jul","Aug","Sep","Oct","Nov","Dec"};
    const auto injected=runtime::injectedTime();
    const auto now = injected?*injected:std::time(nullptr);
    std::tm utc{};
    require(now != std::time_t(-1) && ::gmtime_r(&now, &utc) != nullptr);
    char date[64];
    const int n = std::snprintf(date, sizeof date, "%s, %02d %s %04d %02d:%02d:%02d +0000",
        days[utc.tm_wday], utc.tm_mday, months[utc.tm_mon], utc.tm_year + 1900,
        utc.tm_hour, utc.tm_min, utc.tm_sec);
    require(n > 0 && static_cast<std::size_t>(n) < sizeof date);
    return date;
}

inline void checkUtf8(View text, bool header) {
    for (std::size_t i = 0; i < text.size();) {
        const unsigned char c = text[i++];
        if (c < 128) {
            require(c != 0 && (!header || (c >= 32 && c != 127)));
            continue;
        }
        require(c >= 0xC2 && c <= 0xF4);
        const unsigned count = c < 0xE0 ? 1 : c < 0xF0 ? 2 : 3;
        require(i + count <= text.size());
        const unsigned char second = text[i];
        require(!(c == 0xE0 && second < 0xA0) && !(c == 0xED && second >= 0xA0)
             && !(c == 0xF0 && second < 0x90) && !(c == 0xF4 && second >= 0x90));
        for (unsigned k = 0; k < count; ++k)
            require((text[i++] & 0xC0) == 0x80);
    }
}

inline void checkName(View name) {
    checkUtf8(name, true);
    require(!name.empty() && name.size() <= 255 && name != "." && name != ".."
            && name.find_first_of("/\\") == View::npos);
}

// A draft may have no recipient or no sending account selected yet.
inline void checkAddress(View address) {
    if (address.empty()) return;
    const auto at = address.find('@');
    require(at > 0 && at <= 64 && at + 1 < address.size() && address.size() <= 254);
    const auto local = address.substr(0, at);
    require(local.front() != '.' && local.back() != '.' && local.find("..") == View::npos);
    constexpr View alnum = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789";
    constexpr View punctuation = ".!#$%&'*+-/=?^_`{|}~";
    for (const char c : local)
        require(alnum.find(c) != View::npos || punctuation.find(c) != View::npos);
    auto domain = address.substr(at + 1);
    for (;;) {
        const auto end = domain.find('.');
        const auto label = domain.substr(0, end);
        require(!label.empty() && label.size() <= 63 && label.front() != '-' && label.back() != '-');
        for (const char c : label) require(alnum.find(c) != View::npos || c == '-');
        if (end == View::npos) break;
        domain.remove_prefix(end + 1);
    }
}

inline string encode64(View bytes, bool wrap) {
    string out;
    out.reserve((bytes.size() + 2) / 3 * 4 + bytes.size() / 57 * 2);
    for (std::size_t i = 0; i < bytes.size(); i += 3) {
        if (wrap && i && i % 57 == 0) out += "\r\n";
        unsigned v = static_cast<unsigned char>(bytes[i]) << 16;
        if (i + 1 < bytes.size()) v |= static_cast<unsigned char>(bytes[i + 1]) << 8;
        if (i + 2 < bytes.size()) v |= static_cast<unsigned char>(bytes[i + 2]);
        out += alphabet[v >> 18];
        out += alphabet[(v >> 12) & 63];
        out += i + 1 < bytes.size() ? alphabet[(v >> 6) & 63] : '=';
        out += i + 2 < bytes.size() ? alphabet[v & 63] : '=';
    }
    return out;
}

inline string decode64(View data) {
    string out;
    out.reserve(data.size() / 4 * 3);
    unsigned bits = 0, left = 0, pad = 0;
    for (const char c : data) {
        if (c == '\r' || c == '\n') continue;
        if (c == '=') { require(++pad <= 2); continue; }
        const auto index = alphabet.find(c);
        require(!pad && index != View::npos);
        bits = (bits << 6) | static_cast<unsigned>(index);
        left += 6;
        if (left >= 8) {
            left -= 8;
            out += static_cast<char>((bits >> left) & 255);
        }
    }
    require(left == pad * 2 && (bits & ((1u << left) - 1)) == 0);
    return out;
}

// RFC 2047 encoded words must not split a UTF-8 character.
inline string subjectHeader(View text) {
    require(text.size() <= MiB);
    checkUtf8(text, true);
    string out = "Subject:";
    while (!text.empty()) {
        auto n = std::min<std::size_t>(42, text.size());
        while (n < text.size() && (text[n] & 0xC0) == 0x80) --n;
        out += " =?UTF-8?B?" + encode64(text.substr(0, n), false) + "?=\r\n";
        text.remove_prefix(n);
    }
    if (out == "Subject:") out += "\r\n";
    return out;
}

inline string canonicalText(View body) {
    require(body.size() <= MiB);
    checkUtf8(body, false);
    string text;
    for (std::size_t i = 0; i < body.size(); ++i) {
        if (body[i] == '\r' || body[i] == '\n') {
            if (body[i] == '\r' && i + 1 < body.size() && body[i + 1] == '\n') ++i;
            text += "\r\n";
        } else text += body[i];
    }
    return text;
}

inline string serialize(const Message& m, const string& id) {
    require(m.attachments.size() <= 1 && m.html.empty());
    checkAddress(m.from);
    checkAddress(m.to);
    string out = "Date: " + utcDate() + "\r\nMessage-ID: <" + id + "@localhost.invalid>\r\n";
    if (!m.from.empty()) out += "From: " + m.from + "\r\n";
    if (!m.to.empty()) out += "To: " + m.to + "\r\n";
    out += subjectHeader(m.subject) + "MIME-Version: 1.0\r\nX-Unsent: 1\r\n";
    const string boundary = "=_draft_" + id;
    if (!m.attachments.empty())
        out += "Content-Type: multipart/mixed; boundary=\"" + boundary + "\"\r\n\r\n--" + boundary + "\r\n";
    out += plain;
    out += encode64(canonicalText(m.body), true);
    out += "\r\n";
    if (!m.attachments.empty()) {
        const auto& path = m.attachments.front();
        const auto name = path.filename().string();
        checkName(name);
        out += "--" + boundary + "\r\nContent-Type: application/octet-stream\r\n"
            "Content-Transfer-Encoding: base64\r\nContent-Disposition: attachment;\r\n filename*=UTF-8''";
        // RFC 2231. Even a 255-byte basename fits the 998-octet hard line limit.
        for (unsigned char c : name) { out += '%'; out += digits[c >> 4]; out += digits[c & 15]; }
        out += "\r\n\r\n";
        out += encode64(readFile(path, 10 * MiB), true);
        out += "\r\n--" + boundary + "--\r\n";
    }
    return out;
}

// This reader is deliberately limited to the MIME layout written above.
// It never extracts an attachment or interprets a filename as a local path.
inline Message parse(View data) {
    auto take = [&](View prefix) {
        require(data.starts_with(prefix));
        data.remove_prefix(prefix.size());
    };
    auto until = [&](View marker) {
        const auto end = data.find(marker);
        require(end != View::npos);
        const auto value = data.substr(0, end);
        data.remove_prefix(end + marker.size());
        return value;
    };
    Message m;
    take("Date: ");
    m.date = until("\r\n");
    checkUtf8(m.date, true);
    require(m.date.size() == 31);
    take("Message-ID: <");
    const auto id = until("@localhost.invalid>\r\n");
    require(id.size() == 32 && id.find_first_not_of(digits) == View::npos);
    if (data.starts_with("From: ")) { take("From: "); m.from = until("\r\n"); }
    if (data.starts_with("To: ")) { take("To: "); m.to = until("\r\n"); }
    checkAddress(m.from);
    checkAddress(m.to);
    take("Subject:");
    if (data.starts_with("\r\n")) take("\r\n");
    else do {
        take(" =?UTF-8?B?");
        const auto word = until("?=\r\n");
        require(word.size() <= 56);
        m.subject += decode64(word);
        require(m.subject.size() <= MiB);
    } while (data.starts_with(" "));
    checkUtf8(m.subject, true);
    take("MIME-Version: 1.0\r\nX-Unsent: 1\r\n");
    const bool mixed = !data.starts_with(plain);
    const string boundary = "=_draft_" + string(id);
    if (mixed)
        take("Content-Type: multipart/mixed; boundary=\"" + boundary + "\"\r\n\r\n--" + boundary + "\r\n");
    take(plain);
    View body;
    if (mixed) {
        body = until("\r\n--" + boundary + "\r\n");
        take("Content-Type: application/octet-stream\r\nContent-Transfer-Encoding: base64\r\n"
             "Content-Disposition: attachment;\r\n filename*=UTF-8''");
        auto encoded = until("\r\n\r\n");
        require(encoded.size() <= 3 * 255);
        string name;
        while (!encoded.empty()) {
            require(encoded.size() >= 3 && encoded[0] == '%');
            const auto a = digits.find(encoded[1]), b = digits.find(encoded[2]);
            require(a < 16 && b < 16);
            name += static_cast<char>(a * 16 + b);
            encoded.remove_prefix(3);
        }
        checkName(name);
        m.attachments.emplace_back(name);
        require(data.ends_with("\r\n--" + boundary + "--\r\n"));
    } else {
        require(data.ends_with("\r\n"));
        body = data;
    }
    require(body.size() <= 3 * MiB);
    m.body = decode64(body);
    std::erase(m.body, '\r');
    require(m.body.size() <= MiB);
    checkUtf8(m.body, false);
    return m;
}
} // namespace draft_detail

class DraftSaveUncertain : public std::runtime_error {
public:
    DraftSaveUncertain():std::runtime_error("draft save result requires confirmation") {}
};
// Internal evidence for the caller's in-memory receipt. It is never serialized
// as settings or emitted in diagnostics, and does not retain a descriptor.
struct DraftSaveRecord {
    std::string name,bytes;
    dev_t device{};
    ino_t inode{};
    // renamed also covers EIO from publication: absence is then inconclusive.
    bool created=false,renamed=false;
};

// Validate and read an attachment once before creating any storage metadata.
// The prepared value is transient and is never persisted as settings.
struct PreparedDraft {
    std::string id,name,bytes;
};
inline PreparedDraft prepareDraft(const Message& message) {
    const auto id=draft_detail::identifier();
    return {id,"draft-"+id+".eml",draft_detail::serialize(message,id)};
}
namespace draft_detail {
// An anonymous inode cannot be substituted by changing a temporary pathname.
// Unsupported filesystems fail closed; there is no named-file fallback.
inline int anonymousFile(int directoryFd) {
    return ::openat(directoryFd,".",O_TMPFILE|O_RDWR|O_CLOEXEC,0600);
}
inline int linkFileAt(int fileFd,int directoryFd,const std::string& name) {
    // AT_EMPTY_PATH may require a capability. The procfs descriptor form also
    // links this exact open inode and works without that privilege.
    if(!::linkat(fileFd,"",directoryFd,name.c_str(),AT_EMPTY_PATH))return 0;
    if(errno!=EPERM&&errno!=ENOENT)return -1;
    const auto descriptor="/proc/self/fd/"+std::to_string(fileFd);
    return ::linkat(AT_FDCWD,descriptor.c_str(),directoryFd,name.c_str(),AT_SYMLINK_FOLLOW);
}
inline bool sameFileAt(int directoryFd,const std::string& name,int fileFd) {
    struct stat opened{},named{};
    return !::fstat(fileFd,&opened)&&!::fstatat(directoryFd,name.c_str(),&named,AT_SYMLINK_NOFOLLOW)&&
        S_ISREG(opened.st_mode)&&S_ISREG(named.st_mode)&&opened.st_dev==named.st_dev&&opened.st_ino==named.st_ino&&
        opened.st_uid==::geteuid()&&opened.st_nlink==1&&!(opened.st_mode&0077);
}
inline bool equalFileBytes(int fileFd,std::string_view bytes) {
    struct stat before{},after{};
    if(::fstat(fileFd,&before)||!S_ISREG(before.st_mode)||before.st_size<0||std::size_t(before.st_size)!=bytes.size())return false;
    std::array<char,32768> buffer{};std::size_t offset=0;
    while(offset<bytes.size()){
        const auto n=::pread(fileFd,buffer.data(),std::min(buffer.size(),bytes.size()-offset),off_t(offset));
        if(n<0&&errno==EINTR)continue;
        if(n<=0||std::string_view(buffer.data(),std::size_t(n))!=bytes.substr(offset,std::size_t(n)))return false;
        offset+=std::size_t(n);
    }
    return !::fstat(fileFd,&after)&&before.st_size==after.st_size&&before.st_mtim.tv_sec==after.st_mtim.tv_sec&&
        before.st_mtim.tv_nsec==after.st_mtim.tv_nsec&&before.st_ctim.tv_sec==after.st_ctim.tv_sec&&
        before.st_ctim.tv_nsec==after.st_ctim.tv_nsec;
}
}
// The caller owns and validates this descriptor. Never reopen its display path.
inline fs::path savePreparedDraftAt(int directoryFd,const fs::path& folder,const PreparedDraft& prepared,
                                   const std::function<void(const char*)>& validate={},
                                   DraftSaveRecord* record=nullptr) {
    using namespace draft_detail;
    require(prepared.name=="draft-"+prepared.id+".eml"&&prepared.id.size()==32&&
        prepared.id.find_first_not_of("0123456789ABCDEF")==std::string::npos);
    const auto& bytes=prepared.bytes;const auto& name=prepared.name;
    auto result=folder/name;
    if(record){*record={};record->name=name;record->bytes=bytes;}
    auto point=[&](const char* stage){if(validate)validate(stage);};
    point("before-write");Fd fd(anonymousFile(directoryFd));bool renamed=false;
    try {
        struct stat created{};require(!::fstat(fd.value,&created)&&S_ISREG(created.st_mode)&&created.st_nlink==0);
        if(record){record->device=created.st_dev;record->inode=created.st_ino;record->created=true;}
        point("after-temp-open");require(!::fchmod(fd.value,0600));
        std::size_t pos=0;
        while(pos<bytes.size()){
            const auto n=::write(fd.value,bytes.data()+pos,bytes.size()-pos);
            if(n<0&&errno==EINTR)continue;require(n>0);pos+=std::size_t(n);
        }
        require(!::fsync(fd.value));point("before-rename");
        require(!::fstat(fd.value,&created)&&created.st_nlink==0&&equalFileBytes(fd.value,bytes));
        if(linkFileAt(fd.value,directoryFd,name)){
            if(errno==EIO){renamed=true;if(record)record->renamed=true;throw DraftSaveUncertain();}
            require(false);
        }
        renamed=true;if(record)record->renamed=true;
        auto confirmed=[&]{require(sameFileAt(directoryFd,name,fd.value)&&equalFileBytes(fd.value,bytes));};
        point("after-rename");confirmed();point("before-dir-sync");confirmed();
        if(::fsync(directoryFd))throw DraftSaveUncertain();
        point("after-dir-sync");confirmed();
    }catch(...){if(renamed)throw DraftSaveUncertain();throw;}
    return result;
}
inline fs::path saveDraftAt(int directoryFd,const fs::path& folder,const Message& message,
                           const std::function<void(const char*)>& validate={},
                           DraftSaveRecord* record=nullptr) {
    return savePreparedDraftAt(directoryFd,folder,prepareDraft(message),validate,record);
}
inline fs::path saveDraft(const fs::path& folder,const Message& message) {
    const auto prepared=prepareDraft(message);
    draft_detail::Fd directory(draft_detail::directory(folder));
    return savePreparedDraftAt(directory.value,folder,prepared);
}

inline Message readDraft(const fs::path& file) {
    auto m = draft_detail::parse(draft_detail::readFile(file, 20 * draft_detail::MiB));
    m.file = file;
    return m;
}
} // namespace mail
