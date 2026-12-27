#pragma once
#include <cstddef>
#include <filesystem>
#include <string>
#include <vector>

namespace mail {
namespace fs = std::filesystem;
struct Message {
    fs::path file;
    std::string subject, from, to, date, body;
    std::vector<fs::path> attachments, html;
    std::vector<std::pair<std::string,std::string>> headers; // lower-case names, decoded values
    std::size_t bytes=0;
    bool bodyAvailable=true;
    bool outgoing=false;
    std::string digest;
    std::vector<std::string> unreadableHeaders;
    std::size_t missing = 0;
    bool lossy = false;
};
}
