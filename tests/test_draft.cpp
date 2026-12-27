#include "draft.hpp"
#include "atomic_draft_review.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>
#include <iterator>

namespace fs = std::filesystem;

namespace {
void check(bool condition) {
    if (!condition) throw std::runtime_error("draft test failed");
}
template<class F> void rejects(F operation) {
    try { operation(); }
    catch (const std::runtime_error& e) {
        check(std::string_view(e.what()) == "draft operation failed");
        return;
    }
    check(false);
}

struct Sandbox {
    fs::path root;
    Sandbox() {
        char dir[] = "/tmp/mail-draft-test-XXXXXX";
        check(::mkdtemp(dir) != nullptr);
        root = dir;
    }
    ~Sandbox() {
        std::error_code ignored;
        fs::remove_all(root, ignored);
    }
};

std::string readBytes(const fs::path& path) {
    std::ifstream stream(path, std::ios::binary);
    check(stream.good());
    return std::string(std::istreambuf_iterator<char>(stream), {});
}
void writeBytes(const fs::path& path, const std::string& bytes) {
    std::ofstream stream(path, std::ios::binary);
    stream.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
    stream.close();
    check(stream.good());
}

void test() {
    Sandbox tmp;
    const auto folder = tmp.root / "草稿";
    fs::create_directory(folder);
    mail::Message m;
    const auto empty = mail::saveDraft(folder, m);
    const auto blank = mail::readDraft(empty);
    check(blank.subject.empty() && blank.body.empty() && blank.date.size() == 31);
    check(blank.from.empty() && blank.to.empty() && blank.attachments.empty());
    const auto original = readBytes(empty);
    check(original.find("X-Unsent: 1\r\n") != std::string::npos);

    m.from = "sender+draft@example.invalid";
    m.to = "user@example.invalid";
    m.subject = "テスト 😃 / 中文 / English";
    for (int i = 0; i < 20; ++i) m.subject += "長い件名📝";
    m.body = "最初の行\nこんにちは\nHello\n\n";
    const auto first = mail::saveDraft(folder, m);
    const auto plain = mail::readDraft(first);
    check(plain.subject == m.subject && plain.body == m.body && plain.file == first);
    check(plain.from == m.from && plain.to == m.to && plain.attachments.empty());
    check(first != empty && readBytes(empty) == original);
    check(first.parent_path() == folder && first.filename().string().starts_with("draft-")
          && first.extension() == ".eml");
    struct stat st{};
    check(::lstat(first.c_str(), &st) == 0 && S_ISREG(st.st_mode) && (st.st_mode & 0777) == 0600);

    const auto attachment = tmp.root / "資料 100% 📝.bin";
    writeBytes(attachment, std::string("\0\x01\x02\xff", 4));
    m.attachments = {attachment};
    m.body = "A\r\nB\rC";
    const auto second = mail::saveDraft(folder, m);
    auto copy = mail::readDraft(second);
    check(copy.attachments.size() == 1 && copy.attachments.front() == attachment.filename());
    check(copy.subject == m.subject && copy.body == "A\nB\nC");
    const auto raw = readBytes(second);
    check(raw.find("filename*=UTF-8''%E8%B3%87") != std::string::npos);
    check(raw.find("\r\nAAEC/w==\r\n") != std::string::npos);
    check(raw.find(tmp.root.string()) == std::string::npos);
    std::size_t length = 0;
    for (unsigned char c : raw) {
        check(c < 128);
        if (c == '\n') length = 0;
        else check(++length <= 999);
    }
    auto broken = raw;
    broken.replace(broken.find("%E8"), 3, "%2F");
    writeBytes(tmp.root / "corrupt.eml", broken);
    rejects([&] { mail::readDraft(tmp.root / "corrupt.eml"); });
    writeBytes(tmp.root / "corrupt.eml", raw.substr(0, raw.size() - 10));
    rejects([&] { mail::readDraft(tmp.root / "corrupt.eml"); });

    const auto link = tmp.root / "link";
    fs::create_directory_symlink(folder, link);
    fs::create_symlink(first, tmp.root / "file-link");
    rejects([&] { mail::saveDraft(link, m); });
    rejects([&] { mail::saveDraft(link / ".", m); });
    rejects([&] { mail::readDraft(link / first.filename()); });
    rejects([&] { mail::readDraft(tmp.root / "file-link"); });
    rejects([&] { mail::saveDraft(attachment, m); });
    rejects([&] { mail::saveDraft("relative", m); });
    rejects([&] { mail::saveDraft(tmp.root / "missing", m); });
    for (const auto& invalid : {tmp.root / "file-link", folder, tmp.root / "missing"}) {
        m.attachments = {invalid};
        rejects([&] { mail::saveDraft(folder, m); });
    }
    const auto unsafe = tmp.root / "test\r\nInjected: bad";
    writeBytes(unsafe, "");
    m.attachments = {unsafe};
    rejects([&] { mail::saveDraft(folder, m); });
    m.attachments = {attachment, attachment};
    rejects([&] { mail::saveDraft(folder, m); });
    m.attachments.clear();
    m.subject = "bad\r\nBcc: a@example.invalid";
    rejects([&] { mail::saveDraft(folder, m); });
    m.subject = "\xC0\xAF";
    rejects([&] { mail::saveDraft(folder, m); });
    m.subject = "ok";
    m.to = "a@example.invalid\nBcc: b@example.invalid";
    rejects([&] { mail::saveDraft(folder, m); });
    m.to = "a@example.invalid,b@example.invalid";
    rejects([&] { mail::saveDraft(folder, m); });
    m.to.clear();
    m.from = "bad address";
    rejects([&] { mail::saveDraft(folder, m); });
    m.from.clear();
    constexpr auto MiB = 1024u * 1024u;
    m.body.assign(MiB + 1, '\n');
    rejects([&] { mail::saveDraft(folder, m); });
    m.body.resize(MiB);
    fs::resize_file(attachment, 10 * MiB + 1);
    m.attachments = {attachment};
    rejects([&] { mail::saveDraft(folder, m); });
    fs::resize_file(attachment, 10 * MiB);
    const auto big = mail::saveDraft(folder, m);
    check(mail::readDraft(big).body == m.body);
    check(readBytes(empty) == original);
    check(std::distance(fs::directory_iterator(folder), fs::directory_iterator{}) == 4);
}
} // namespace

int main() {
    try { test(); atomic_draft_review::run(); }
    catch (...) { std::cerr << "draft tests failed\n"; return 1; }
    std::cout << "draft tests passed\n";
}
