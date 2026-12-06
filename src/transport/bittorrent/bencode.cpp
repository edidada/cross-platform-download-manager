#include "transport/bittorrent/bencode.hpp"

#include <charconv>
#include <limits>

namespace cpdm::bencode {
namespace {

constexpr size_t kMaxDepth = 64;

class Parser {
public:
    explicit Parser(std::string_view data) : data_(data) {}

    Result<Value> parse_value(int depth) {
        if (depth > static_cast<int>(kMaxDepth)) {
            return make_error(ErrorCode::InvalidArgument, "bencode nesting too deep");
        }
        if (position_ >= data_.size()) {
            return make_error(ErrorCode::InvalidArgument, "unexpected end of bencode data");
        }
        char marker = data_[position_];
        if (marker == 'i') {
            return parse_integer();
        }
        if (marker >= '0' && marker <= '9') {
            return parse_string();
        }
        if (marker == 'l') {
            return parse_list(depth);
        }
        if (marker == 'd') {
            return parse_dict(depth);
        }
        return make_error(ErrorCode::InvalidArgument, "invalid bencode marker");
    }

    bool finished() const { return position_ == data_.size(); }

private:
    Result<Value> parse_integer() {
        size_t begin = position_;
        ++position_;
        auto end = data_.find('e', position_);
        if (end == std::string_view::npos) {
            return make_error(ErrorCode::InvalidArgument, "unterminated bencode integer");
        }
        std::string_view text = data_.substr(position_, end - position_);
        if (text.empty()) {
            return make_error(ErrorCode::InvalidArgument, "empty bencode integer");
        }
        int64_t value = 0;
        auto result = std::from_chars(text.data(), text.data() + text.size(), value);
        if (result.ec != std::errc() || result.ptr != text.data() + text.size()) {
            return make_error(ErrorCode::InvalidArgument, "invalid bencode integer");
        }
        position_ = end + 1;
        Value out;
        out.type = Value::Type::Integer;
        out.integer = value;
        out.begin = begin;
        out.end = position_;
        return out;
    }

    Result<Value> parse_string() {
        size_t begin = position_;
        auto colon = data_.find(':', position_);
        if (colon == std::string_view::npos) {
            return make_error(ErrorCode::InvalidArgument, "invalid bencode string");
        }
        std::string_view length_text = data_.substr(position_, colon - position_);
        uint64_t length = 0;
        auto result = std::from_chars(length_text.data(),
                                      length_text.data() + length_text.size(), length);
        if (result.ec != std::errc() || result.ptr != length_text.data() + length_text.size()) {
            return make_error(ErrorCode::InvalidArgument, "invalid bencode string length");
        }
        if (length > data_.size() - colon - 1) {
            return make_error(ErrorCode::InvalidArgument, "bencode string exceeds input");
        }
        size_t content = colon + 1;
        Value out;
        out.type = Value::Type::String;
        out.string.assign(data_.substr(content, static_cast<size_t>(length)));
        position_ = content + static_cast<size_t>(length);
        out.begin = begin;
        out.end = position_;
        return out;
    }

    Result<Value> parse_list(int depth) {
        size_t begin = position_;
        ++position_;
        Value out;
        out.type = Value::Type::List;
        while (true) {
            if (position_ >= data_.size()) {
                return make_error(ErrorCode::InvalidArgument, "unterminated bencode list");
            }
            if (data_[position_] == 'e') {
                ++position_;
                break;
            }
            auto item = parse_value(depth + 1);
            if (!item) {
                return item.error();
            }
            out.list.push_back(std::move(item.value()));
        }
        out.begin = begin;
        out.end = position_;
        return out;
    }

    Result<Value> parse_dict(int depth) {
        size_t begin = position_;
        ++position_;
        Value out;
        out.type = Value::Type::Dictionary;
        while (true) {
            if (position_ >= data_.size()) {
                return make_error(ErrorCode::InvalidArgument, "unterminated bencode dictionary");
            }
            if (data_[position_] == 'e') {
                ++position_;
                break;
            }
            auto key = parse_string();
            if (!key) {
                return key.error();
            }
            auto value = parse_value(depth + 1);
            if (!value) {
                return value.error();
            }
            out.dict.emplace(std::move(key.value().string), std::move(value.value()));
        }
        out.begin = begin;
        out.end = position_;
        return out;
    }

    std::string_view data_;
    size_t position_ = 0;
};

void encode_into(const Value &value, std::string &out) {
    switch (value.type) {
    case Value::Type::Integer:
        out.push_back('i');
        out += std::to_string(value.integer);
        out.push_back('e');
        break;
    case Value::Type::String:
        out += std::to_string(value.string.size());
        out.push_back(':');
        out += value.string;
        break;
    case Value::Type::List:
        out.push_back('l');
        for (const auto &item : value.list) {
            encode_into(item, out);
        }
        out.push_back('e');
        break;
    case Value::Type::Dictionary:
        out.push_back('d');
        for (const auto &[key, item] : value.dict) {
            out += std::to_string(key.size());
            out.push_back(':');
            out += key;
            encode_into(item, out);
        }
        out.push_back('e');
        break;
    }
}

} // namespace

const Value *Value::find(std::string_view key) const {
    auto it = dict.find(std::string(key));
    return it == dict.end() ? nullptr : &it->second;
}

const std::string *Value::string_value() const {
    return type == Type::String ? &string : nullptr;
}

std::string Value::string_or(std::string_view fallback) const {
    return type == Type::String ? string : std::string(fallback);
}

int64_t Value::int_or(int64_t fallback) const {
    return type == Type::Integer ? integer : fallback;
}

Result<Document> parse(std::string_view input) {
    Document document;
    document.data.assign(input);
    Parser parser(document.data);
    auto root = parser.parse_value(0);
    if (!root) {
        return root.error();
    }
    if (!parser.finished()) {
        return make_error(ErrorCode::InvalidArgument, "trailing bytes after bencode value");
    }
    document.root = std::move(root.value());
    return document;
}

std::string encode(const Value &value) {
    std::string out;
    encode_into(value, out);
    return out;
}

} // namespace cpdm::bencode
