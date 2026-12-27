#include "../src/native.hpp"

#include <cstdlib>
#include <fstream>
#include <iostream>

namespace fs = std::filesystem;

namespace {
void check(bool ok) {
    if (!ok) throw std::runtime_error("native test failed");
}
struct Temp {
    fs::path root;
    Temp() {
        char pattern[] = "/tmp/kubuntu-native-test-XXXXXX";
        const char* tmp = ::mkdtemp(pattern);
        check(tmp != nullptr);
        root = tmp;
    }
    ~Temp() {
        std::error_code ec;
        fs::remove_all(root, ec);
    }
};
void writeMock(const fs::path& path, std::string_view data = {}) {
    fs::create_directories(path.parent_path());
    std::ofstream out(path, std::ios::binary);
    out << data;
    out.close();
    check(out.good());
}

void mockTest() {
    Temp temp;
    const auto account = temp.root/"sample";
    const auto file = account/"受信"/"box"/"test.txt";
    const auto first = account/"受信添付"/"mock"/"表 sample.txt";
    const auto second = account/"送信添付"/"mock"/"sample2.pdf";
    const auto page = account/"受信HTML"/"mock"/"index.htm";
    writeMock(first);
    writeMock(second);
    writeMock(page);
    writeMock(temp.root/"outside.txt");
    fs::create_symlink(temp.root/"outside.txt", first.parent_path()/"unsafe");
    fs::create_directory_symlink(temp.root, account/"受信添付"/"outside");

    // ひとつのファイル内に CP932、UTF-8、補助行、各種の外国語が混在する。
    writeMock(file,
        "\f! r:1 f:0 u:0 t:2000010100000000      \r\n"
        "Subject: \x93\xfa\x96\x7b\x8c\xea\r\n"
        "Content-Type: text/plain; charset=ISO-2022-JP\r\n"
        "X-Attach: \x8e\xf3\x90\x4d\x93\x59\x95\x74\\mock\\\x95\x5c sample.txt\r\n"
        "\r\n\x95\x5c\r\n"
        "\f! q:0 x:0 t:2000010100000000 \r\nSubject: skipped\r\n\r\n"
        "\f! w:1 t:2000010200000000 s:0abcdABC o:0 m:0 \r\n"
        "x-TuruKame-Charset: UTF-8\r\n"
        "SUBJECT: 件名\r\n 続き\r\nFrom: Alice\r\nTo: Bob\r\nDate: example\r\n"
        "X-Attach: 受信添付\\mock\\表 sample.txt\r\n"
        "X-Attach: 送信添付/mock/sample2.pdf\r\n"
        "X-Attach: 受信添付/mock/unsafe\r\n"
        "X-Attach: 受信添付/outside/outside.txt\r\n"
        "X-Attach: 受信添付/../../outside.txt\r\n"
        "X-Attach: /etc/passwd\r\n"
        "X-Attach: 受信添付/mock\r\n"
        "X-Attach: 受信添付/mock/missing\r\n"
        "X-Html: 受信HTML\\mock\\index.htm\r\n"
        "X-Html: 受信添付/mock/表 sample.txt\r\n"
        "\r\n本文の途中に\f! r:1\r\n"
        "\f! r:0\nX-Body-Content-Type: text/plain; charset=\"GB2312\"\n"
        "X-Html: \x8e\xf3\x90\x4dHTML\\mock\\index.htm\n\n\xd6\xd0\xce\xc4\n"
        "\f! r:0\nContent-Type: text/plain; charset=iso-8859-1\n\ncaf\xe9\n"
        "\f! r:0\nX-TuruKame-CharSet: utf-8\n\n\xff");
    const auto messages = mail::readNative(account, file);
    check(messages.size() == 5);
    check(messages[0].file == file && messages[0].subject == "日本語"
        && messages[0].body == "表\r\n" && !messages[0].lossy);
    check(messages[0].attachments == std::vector<fs::path>{first});
    const auto& msg = messages[1];
    check(msg.subject == "件名 続き" && msg.from == "Alice" && msg.to == "Bob" && msg.date == "example");
    check(msg.body == "本文の途中に\f! r:1\r\n" && !msg.lossy);
    check(msg.attachments == std::vector<fs::path>{first,second} && msg.html == std::vector<fs::path>{page});
    check(msg.missing == 7);
    check(messages[2].body == "中文\n" && messages[3].body == "café\n" && messages[4].lossy);
    check(messages[2].html == std::vector<fs::path>{page} && messages[2].missing == 0);

    const auto reject = [](const fs::path& owner, const fs::path& candidate) {
        try { (void)mail::readNative(owner, candidate); }
        catch (const std::runtime_error&) { return; }
        check(false);
    };
    fs::create_symlink(file, account/"受信"/"link.txt");
    fs::create_directory_symlink(file.parent_path(), account/"alias");
    fs::create_directory_symlink(account, temp.root/"other");
    reject(account, account/"受信"/"link.txt");
    reject(account, account/"alias"/"test.txt");
    reject(temp.root/"other", temp.root/"other"/file.lexically_relative(account));
    reject(account, account/"受信"/".."/"受信"/"box"/"test.txt");
    reject(account, account/"受信"/"none.txt");
    reject(temp.root/"unrelated", file);
    writeMock(file, "Subject: plain\r\n\r\n");
    reject(account, file);
    writeMock(file, "\f! r:1\nSubject: no-blank-line\n");
    reject(account, file);
    writeMock(file, "\f! q:1\nSubject: ignored\n\n");
    check(mail::readNative(account, file).empty());
    std::cout << "PASS native mock\n";
}

// 任意の読み取り試験。複製済みのデータに限り、フォルダ名やメール内容は表示しない。
int sampleTest(const fs::path& root) {
    check(root.is_absolute());
    fs::path prefix = "/";
    for (const auto& part : root.relative_path()) {
        check(mail::native_detail::safePart(part.native()));
        prefix /= part;
        check(fs::is_directory(fs::symlink_status(prefix)));
    }
    std::size_t files = 0, messages = 0, attachments = 0, html = 0, missing = 0, lossy = 0;
    for (const auto& account : fs::directory_iterator(root)) {
        if (!fs::is_directory(account.symlink_status())) continue;
        for (auto folder : {"受信", "送信済み", "ゴミ箱", "未送信", "草稿"}) {
            auto base = account.path()/folder;
            if (!fs::is_directory(fs::symlink_status(base))) continue;
            for (const auto& item : fs::recursive_directory_iterator(base)) {
                if (!fs::is_regular_file(item.symlink_status()) || item.path().extension() != ".txt") continue;
                ++files;
                for (const auto& msg : mail::readNative(account.path(), item.path())) {
                    ++messages;
                    attachments += msg.attachments.size();
                    html += msg.html.size();
                    missing += msg.missing;
                    lossy += msg.lossy;
                }
            }
        }
    }
    std::cout << "files=" << files << " messages=" << messages << " attachments=" << attachments
              << " html=" << html << " missing=" << missing << " lossy=" << lossy << '\n';
    return files && messages && !missing && !lossy ? 0 : 1;
}
} // namespace

int main(int argc, char** argv) {
    try {
        if (argc == 2) return sampleTest(argv[1]);
        if (argc != 1) return 2;
        mockTest();
        return 0;
    } catch (...) {
        std::cerr << "FAIL native mail check\n";
        return 1;
    }
}
