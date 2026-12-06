// TornadoXP - minimal JSON reader (enough for IEM GeoJSON / outlook JSON). Header-only.
#pragma once
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

namespace tx {

struct JVal {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<JVal> a;
    std::vector<std::pair<std::string, JVal>> o;

    const JVal& operator[](const char* key) const {
        static const JVal kNull;
        if (type == Obj)
            for (const auto& kv : o)
                if (kv.first == key) return kv.second;
        return kNull;
    }
    const JVal& operator[](size_t i) const {
        static const JVal kNull;
        return type == Arr && i < a.size() ? a[i] : kNull;
    }
    size_t size() const { return type == Arr ? a.size() : type == Obj ? o.size() : 0; }
    double num(double def = 0) const { return type == Num ? n : def; }
    std::string str(const std::string& def = "") const { return type == Str ? s : def; }
    bool truthy() const { return type == Bool ? b : type == Num ? n != 0 : false; }
    bool isNull() const { return type == Null; }
};

class JParser {
public:
    explicit JParser(const std::string& text) : t_(text) {}
    bool Parse(JVal& out) {
        ok_ = true;
        p_ = 0;
        Value(out);
        Ws();
        return ok_ && p_ == t_.size();
    }

private:
    const std::string& t_;
    size_t p_ = 0;
    bool ok_ = true;

    void Ws() {
        while (p_ < t_.size() && (t_[p_] == ' ' || t_[p_] == '\n' || t_[p_] == '\r' || t_[p_] == '\t' ||
                                  (unsigned char)t_[p_] == 0xEF || (unsigned char)t_[p_] == 0xBB ||
                                  (unsigned char)t_[p_] == 0xBF))  // also skips a UTF-8 BOM
            ++p_;
    }
    bool Lit(const char* w) {
        size_t n = std::char_traits<char>::length(w);
        if (t_.compare(p_, n, w) != 0) return false;
        p_ += n;
        return true;
    }
    void String(std::string& out) {
        ++p_;  // opening quote
        while (p_ < t_.size() && t_[p_] != '"') {
            char c = t_[p_++];
            if (c != '\\') { out += c; continue; }
            if (p_ >= t_.size()) break;
            char e = t_[p_++];
            switch (e) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': {
                    unsigned cp = unsigned(std::strtoul(t_.substr(p_, 4).c_str(), nullptr, 16));
                    p_ += 4;
                    if (cp < 0x80) out += char(cp);
                    else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
                    else { out += char(0xE0 | (cp >> 12)); out += char(0x80 | ((cp >> 6) & 0x3F)); out += char(0x80 | (cp & 0x3F)); }
                    break;
                }
                default: out += e;
            }
        }
        if (p_ >= t_.size()) { ok_ = false; return; }
        ++p_;  // closing quote
    }
    void Value(JVal& v) {
        Ws();
        if (p_ >= t_.size()) { ok_ = false; return; }
        char c = t_[p_];
        if (c == '{') {
            v.type = JVal::Obj;
            ++p_;
            Ws();
            if (p_ < t_.size() && t_[p_] == '}') { ++p_; return; }
            while (ok_) {
                Ws();
                if (p_ >= t_.size() || t_[p_] != '"') { ok_ = false; return; }
                std::string key;
                String(key);
                Ws();
                if (p_ >= t_.size() || t_[p_] != ':') { ok_ = false; return; }
                ++p_;
                v.o.emplace_back(std::move(key), JVal{});
                Value(v.o.back().second);
                Ws();
                if (p_ < t_.size() && t_[p_] == ',') { ++p_; continue; }
                if (p_ < t_.size() && t_[p_] == '}') { ++p_; return; }
                ok_ = false;
            }
        } else if (c == '[') {
            v.type = JVal::Arr;
            ++p_;
            Ws();
            if (p_ < t_.size() && t_[p_] == ']') { ++p_; return; }
            while (ok_) {
                v.a.emplace_back();
                Value(v.a.back());
                Ws();
                if (p_ < t_.size() && t_[p_] == ',') { ++p_; continue; }
                if (p_ < t_.size() && t_[p_] == ']') { ++p_; return; }
                ok_ = false;
            }
        } else if (c == '"') {
            v.type = JVal::Str;
            String(v.s);
        } else if (Lit("true")) {
            v.type = JVal::Bool;
            v.b = true;
        } else if (Lit("false")) {
            v.type = JVal::Bool;
        } else if (Lit("null")) {
            v.type = JVal::Null;
        } else {
            char* end = nullptr;
            v.n = std::strtod(t_.c_str() + p_, &end);
            if (end == t_.c_str() + p_) { ok_ = false; return; }
            v.type = JVal::Num;
            p_ = size_t(end - t_.c_str());
        }
    }
};

}  // namespace tx
