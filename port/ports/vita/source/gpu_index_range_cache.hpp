#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <stdexcept>

namespace outrun::vita {
// Identity is a logical buffer handle and its caller-owned generation, never a
// data address. Invalidate/increment BEFORE exposing a writable lock or changing
// contents, and invalidate on release/recreation. Generations must not wrap while
// entries survive. This is a single-owner cache, not a concurrent lock protocol.
class GpuIndexRangeCache {
public:
    struct Range { unsigned low,high; };
    static constexpr std::size_t Capacity=2048;

    Range get(unsigned handle,std::uint64_t generation,const void* data,
              std::size_t bytes,unsigned start,unsigned count){
        // Validate even on hits: a cached result cannot excuse an invalid live
        // pointer/range. Subtraction after the start check avoids sum overflow.
        if(!handle||!data||!count)throw std::invalid_argument("GPU index range identity/data/count");
        const auto available=bytes/sizeof(std::uint16_t);
        if(std::size_t(start)>available||std::size_t(count)>available-std::size_t(start))
            throw std::out_of_range("GPU index range bounds");
        const Key key{handle,generation,bytes,start,count};
        const std::size_t h=hash_key(key);
        std::size_t first_tomb=Slots;
        for(std::size_t i=h;;i=(i+1)&(Slots-1)){
            const auto st=states_[i];
            if(st==0){
                Range result{65535,0};
                const auto* input=static_cast<const unsigned char*>(data)+std::size_t(start)*sizeof(std::uint16_t);
                for(unsigned k=0;k<count;++k){
                    std::uint16_t value;
                    std::memcpy(&value,input+std::size_t(k)*sizeof(value),sizeof(value));
                    if(value<result.low)result.low=value;
                    if(value>result.high)result.high=value;
                }
                scanned_indices_+=count;
                if(count_>=Capacity){
                    clear_table();
                    insert_fresh(key,result);
                    return result;
                }
                if(count_+tombstones_>=RehashThreshold){
                    rehash();
                    insert_fresh(key,result);
                    return result;
                }
                const std::size_t dst=(first_tomb!=Slots)?first_tomb:i;
                if(states_[dst]==2)--tombstones_;
                states_[dst]=1;
                keys_[dst]=key;
                values_[dst]=result;
                ++count_;
                return result;
            }
            if(st==1){
                if(keys_[i]==key){++hits_;return values_[i];}
            }else if(first_tomb==Slots){
                first_tomb=i;
            }
        }
    }
    void invalidate(unsigned handle){
        if(!count_)return;
        for(std::size_t i=0;i<Slots;++i){
            if(states_[i]==1&&keys_[i].handle==handle){
                states_[i]=2;--count_;++tombstones_;
            }
        }
        if(!count_)clear_table();
    }
    std::size_t size()const{return count_;}
    std::uint64_t hits()const{return hits_;}
    std::uint64_t scanned_indices()const{return scanned_indices_;}
private:
    static constexpr std::size_t Slots=4096;
    static constexpr std::size_t RehashThreshold=3072;
    struct Key {
        unsigned handle;
        std::uint64_t generation;
        std::size_t bytes;
        unsigned start,count;
        bool operator==(const Key& o)const{
            return handle==o.handle&&start==o.start&&count==o.count&&generation==o.generation&&bytes==o.bytes;
        }
    };
    static std::size_t hash_key(const Key& k){
        std::uint64_t h=std::uint64_t(k.handle)*0x9e3779b97f4a7c15ull;
        h^=(std::uint64_t(k.start)<<32)|k.count;
        h*=0xbf58476d1ce4e5b9ull;
        h^=k.generation^(std::uint64_t(k.bytes)*0x94d049bb133111ebull);
        return std::size_t(h^(h>>27))&(Slots-1);
    }
    void clear_table(){states_.fill(0);count_=0;tombstones_=0;}
    void insert_fresh(const Key& key,const Range& val){
        for(std::size_t i=hash_key(key);;i=(i+1)&(Slots-1)){
            if(states_[i]==0){states_[i]=1;keys_[i]=key;values_[i]=val;++count_;return;}
        }
    }
    void rehash(){
        std::array<Key,Capacity> live_k{};
        std::array<Range,Capacity> live_v{};
        std::size_t n=0;
        for(std::size_t i=0;i<Slots;++i)if(states_[i]==1){live_k[n]=keys_[i];live_v[n]=values_[i];++n;}
        clear_table();
        for(std::size_t i=0;i<n;++i)insert_fresh(live_k[i],live_v[i]);
    }
    std::array<std::uint8_t,Slots> states_{};
    std::array<Key,Slots> keys_{};
    std::array<Range,Slots> values_{};
    std::size_t count_{},tombstones_{};
    std::uint64_t hits_{},scanned_indices_{};
};
}
