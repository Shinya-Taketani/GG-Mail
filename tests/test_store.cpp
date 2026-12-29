#include "legacy_fixture.hpp"
#include "../src/store.hpp"
#include <iostream>

int main() {
    using namespace mail;
    char pattern[] = "/tmp/mail-store-XXXXXX";
    auto temp = ::mkdtemp(pattern);
    if (!temp) return 1;
    fs::path base(temp);
    int rc = 0;
    try {
        auto root = base / "MailData";
        initialize(root);
        initialize(root);
        auto account = root / "Local";
        ensure(managed(root) && folders(root).size() == 5);
        Message msg;
        msg.subject = "新規草稿 / Test / 测试";
        msg.body = "1\n2";
        auto path = createDraft(root, account, msg);
        auto result = readFolder({account, account / "草稿"});
        ensure(result.messages.size() == 1 && result.messages[0].file == path
               && result.messages[0].subject == msg.subject && result.messages[0].body == msg.body);
        fs::create_directory_symlink(root, root / "Local" / "受信" / "loop");
        fs::create_directory_symlink(account, root / "link");
        ensure(folders(root).size() == 5);
        auto original = base / "Existing";
        fs::create_directories(original / "A" / "受信");
        initialize(original);
        ensure(!managed(original) && folders(original).size() == 1);
        bool blocked = false;
        try { createDraft(original, original / "A", msg); } catch (...) { blocked = true; }
        ensure(blocked && !fs::exists(original / "A" / "草稿"));
    } catch (...) { rc = 1; }
    fs::remove_all(base);
    return rc;
}
