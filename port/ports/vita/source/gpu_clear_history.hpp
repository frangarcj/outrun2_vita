#pragma once
#include <cstddef>
#include <cstdint>
#include <map>
#include <tuple>

namespace outrun::vita {
// Known contents of complete, owned storage planes. Keys identify actual
// storage/generation and subresources, not bindings: aliases MUST use the same
// key. The caller records only after a successful full clear and invalidates
// on EVERY draw, source write/update, release/recreation, or other possible
// mutation. A partial/scissored/masked clear cannot establish this history.
// Words compare bit-for-bit; the class makes no GL or floating-point inference.
class GpuClearHistory {
public:
    struct Key {
        unsigned kind,id,subresource;
        bool operator<(const Key& other)const{
            return std::tie(kind,id,subresource)<std::tie(other.kind,other.id,other.subresource);
        }
    };
    static constexpr std::size_t Capacity=2048;
    bool known(Key key,std::uint32_t word)const{
        const auto found=entries_.find(key);
        return found!=entries_.end()&&found->second==word;
    }
    void record(Key key,std::uint32_t word){
        auto found=entries_.find(key);
        if(found!=entries_.end()){found->second=word;return;}
        // Evicting knowledge is always conservative. Never retain unbounded
        // resource history when an application creates many subresources.
        if(entries_.size()>=Capacity)entries_.clear();
        entries_.emplace(key,word);
    }
    void invalidate(Key key){entries_.erase(key);}
    void invalidate_resource(unsigned kind,unsigned id){
        auto found=entries_.lower_bound(Key{kind,id,0});
        while(found!=entries_.end()&&found->first.kind==kind&&found->first.id==id)
            found=entries_.erase(found);
    }
    void clear(){entries_.clear();}
    std::size_t size()const{return entries_.size();}
private:
    std::map<Key,std::uint32_t> entries_;
};
}
