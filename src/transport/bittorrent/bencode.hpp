#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <string_view>
#include <vector>

#include "common/result.hpp"

namespace cpdm::bencode {

struct Value {
    enum class Type { Integer, String, List, Dictionary };

    Type type = Type::Integer;
    int64_t integer = 0;
    std::string string;
    std::vector<Value> list;
    std::map<std::string, Value> dict;
    size_t begin = 0;
    size_t end = 0;

    bool is_integer() const { return type == Type::Integer; }
    bool is_string() const { return type == Type::String; }
    bool is_list() const { return type == Type::List; }
    bool is_dict() const { return type == Type::Dictionary; }

    const Value *find(std::string_view key) const;
    const std::string *string_value() const;
    std::string string_or(std::string_view fallback) const;
    int64_t int_or(int64_t fallback) const;
};

struct Document {
    std::string data;
    Value root;
};

Result<Document> parse(std::string_view input);
std::string encode(const Value &value);

} // namespace cpdm::bencode
