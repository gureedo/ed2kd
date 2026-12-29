#pragma once

#include <cstdint>
#include <string>

#include "ed2kd.hpp"

class Bytes {
  public:
    Bytes &u8(uint8_t v) { return num(v, 1); }
    Bytes &u16(uint16_t v) { return num(v, 2); }
    Bytes &u32(uint32_t v) { return num(v, 4); }
    Bytes &u64(uint64_t v) { return num(v, 8); }
    Bytes &raw(const std::string &s)
    {
        data_ += s;
        return *this;
    }
    Bytes &str(const std::string &s) { return u16(static_cast<uint16_t>(s.size())).raw(s); }

    Bytes &tag(uint8_t type, uint8_t name) { return u8(type).u16(1).u8(name); }
    Bytes &tag(uint8_t type, const std::string &name) { return u8(type).str(name); }

    const std::string &get() const { return data_; }

    std::string packet(uint8_t opcode, uint8_t proto = PROTO_EDONKEY) const
    {
        return Bytes().u8(proto).u32(static_cast<uint32_t>(data_.size() + 1)).u8(opcode).raw(data_).get();
    }

  private:
    Bytes &num(uint64_t v, int size)
    {
        for (; size > 0; --size, v >>= 8)
            data_.push_back(static_cast<char>(v & 0xff));
        return *this;
    }

    std::string data_;
};

inline std::string hash_of(char c) { return std::string(ED2K_HASH_SIZE, c); }
