#pragma once
#include <cstdint>
#include <cstring>
#include <stdexcept>
#include <type_traits>
#include <vector>
namespace outrun::vita {
// Each instance belongs to one uniform of one linked program. Exact bits
// preserve signed zero and NaN payloads. Commit only after the send succeeds.
class GpuUniformSnapshot {
    static_assert(sizeof(float)==sizeof(std::uint32_t),"Uniform payloads require 32-bit float words");
public:
    template<class Send> bool write(const float* data,unsigned count,Send&& send){
        if(!count)return false;
        if(!data||count>256)throw std::invalid_argument("GPU uniform snapshot bounds");
        const auto words=std::size_t(count)*4;
        if(words_.size()==words&&std::memcmp(words_.data(),data,words*4)==0)return false;
        send();words_.resize(words);std::memcpy(words_.data(),data,words*4);return true;
    }
private:
    std::vector<std::uint32_t> words_;
};
template<class T> class GpuParameterSnapshot {
    static_assert(std::is_integral<T>::value,"Use bitwise snapshots for non-integral values");
public:
    template<class Send> bool write(T value,Send&& send){
        if(valid_&&value_==value)return false;
        send();value_=value;valid_=true;return true;
    }
private:
    bool valid_{};T value_{};
};
}
