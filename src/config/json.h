// Минимальный JSON: разбор и запись. Достаточен для файла проекта —
// без внешних зависимостей и без сюрпризов при сборке.
#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace js {

class Val {
public:
    enum Type : uint8_t { NUL, BOOL, NUM, STR, ARR, OBJ };

    Val() = default;
    Val(bool b) : t_(BOOL), b_(b) {}
    Val(double d) : t_(NUM), n_(d) {}
    Val(int i) : t_(NUM), n_(double(i)) {}
    Val(unsigned u) : t_(NUM), n_(double(u)) {}
    Val(long long i) : t_(NUM), n_(double(i)) {}
    Val(unsigned long long u) : t_(NUM), n_(double(u)) {}
    Val(const char* s) : t_(STR), s_(s ? s : "") {}
    Val(std::string s) : t_(STR), s_(std::move(s)) {}

    static Val arr() { Val v; v.t_ = ARR; return v; }
    static Val obj() { Val v; v.t_ = OBJ; return v; }

    Type type() const { return t_; }
    bool isNull() const { return t_ == NUL; }
    bool isObj()  const { return t_ == OBJ; }
    bool isArr()  const { return t_ == ARR; }

    // Чтение с значением по умолчанию — разбор конфигурации не должен падать.
    bool        asBool(bool def = false) const;
    double      asNum(double def = 0) const;
    long long   asInt(long long def = 0) const { return (long long)asNum(double(def)); }
    std::string asStr(const std::string& def = "") const { return t_ == STR ? s_ : def; }

    size_t size() const { return t_ == ARR ? a_.size() : (t_ == OBJ ? o_.size() : 0); }
    const Val& operator[](size_t i) const;
    const Val& operator[](const char* key) const;
    bool has(const char* key) const { return t_ == OBJ && o_.count(key) != 0; }

    void push(Val v) { t_ = ARR; a_.push_back(std::move(v)); }
    Val& set(const std::string& k, Val v) { t_ = OBJ; o_[k] = std::move(v); return o_[k]; }

    const std::vector<Val>& items() const { return a_; }
    const std::map<std::string, Val>& fields() const { return o_; }

    std::string dump(int indent = 2) const;
    static bool parse(const std::string& text, Val& out, std::string& err);

private:
    void dumpTo(std::string& s, int indent, int depth) const;

    Type t_ = NUL;
    bool b_ = false;
    double n_ = 0;
    std::string s_;
    std::vector<Val> a_;
    std::map<std::string, Val> o_;
};

}  // namespace js
