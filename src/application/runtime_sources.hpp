#pragma once
#include <atomic>
#include <ctime>
#include <functional>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>

namespace mail::runtime {
struct Sources {
    std::function<std::string()> identifier;
    std::function<std::time_t()> clock;
};
// Installed by main before starting workers; shared by all legacy API paths.
// Callbacks must be thread safe. An immutable shared snapshot pins their lifetime.
// Only one Scope may be active; join all workers before destroying it.
inline std::atomic<std::shared_ptr<const Sources>> sources;
class Scope {
public:
    explicit Scope(std::shared_ptr<const Sources> next) {
        if(!next||!next->identifier||!next->clock)throw std::runtime_error("runtime source unavailable");
        std::shared_ptr<const Sources> empty;
        if(!sources.compare_exchange_strong(empty,std::move(next)))throw std::runtime_error("runtime source already installed");
    }
    ~Scope(){sources.store(nullptr);}
    Scope(const Scope&)=delete;
    Scope& operator=(const Scope&)=delete;
};
inline std::optional<std::string> injectedId(){
    const auto current=sources.load();if(!current)return {};
    auto id=current->identifier();
    bool valid=id.size()==36;
    for(std::size_t i=0;valid&&i<id.size();++i){
        const bool dash=i==8||i==13||i==18||i==23;
        valid=dash?id[i]=='-':(id[i]>='0'&&id[i]<='9')||(id[i]>='a'&&id[i]<='f');
    }
    if(!valid||id[14]!='4'||std::string("89ab").find(id[19])==std::string::npos)
        throw std::runtime_error("invalid runtime identifier");
    return id;
}
inline std::optional<std::time_t> injectedTime(){
    const auto current=sources.load();return current?std::optional(current->clock()):std::nullopt;
}
}
