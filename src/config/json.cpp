#include "json.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace js {

static const Val kNull;

bool Val::asBool(bool def) const {
    if (t_ == BOOL) return b_;
    if (t_ == NUM) return n_ != 0;
    return def;
}

double Val::asNum(double def) const {
    if (t_ == NUM) return n_;
    if (t_ == BOOL) return b_ ? 1 : 0;
    return def;
}

const Val& Val::operator[](size_t i) const {
    if (t_ != ARR || i >= a_.size()) return kNull;
    return a_[i];
}

const Val& Val::operator[](const char* key) const {
    if (t_ != OBJ) return kNull;
    auto it = o_.find(key);
    return (it == o_.end()) ? kNull : it->second;
}

// ------------------------------------------------------------------ Запись --
static void escape(std::string& out, const std::string& s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char b[8];
                    std::snprintf(b, sizeof(b), "\\u%04X", c);
                    out += b;
                } else {
                    out += char(c);   // UTF-8 пишем как есть
                }
        }
    }
    out += '"';
}

void Val::dumpTo(std::string& s, int indent, int depth) const {
    const std::string pad(indent > 0 ? size_t(indent * (depth + 1)) : 0, ' ');
    const std::string padEnd(indent > 0 ? size_t(indent * depth) : 0, ' ');
    const char* nl = indent > 0 ? "\n" : "";

    switch (t_) {
    case NUL:  s += "null"; break;
    case BOOL: s += b_ ? "true" : "false"; break;
    case NUM: {
        char b[40];
        if (n_ == std::floor(n_) && std::fabs(n_) < 1e15)
            std::snprintf(b, sizeof(b), "%lld", (long long)n_);
        else
            std::snprintf(b, sizeof(b), "%.17g", n_);
        s += b;
        break;
    }
    case STR: escape(s, s_); break;
    case ARR:
        if (a_.empty()) { s += "[]"; break; }
        s += '[';
        s += nl;
        for (size_t i = 0; i < a_.size(); ++i) {
            s += pad;
            a_[i].dumpTo(s, indent, depth + 1);
            if (i + 1 < a_.size()) s += ',';
            s += nl;
        }
        s += padEnd;
        s += ']';
        break;
    case OBJ:
        if (o_.empty()) { s += "{}"; break; }
        s += '{';
        s += nl;
        {
            size_t i = 0;
            for (const auto& kv : o_) {
                s += pad;
                escape(s, kv.first);
                s += indent > 0 ? ": " : ":";
                kv.second.dumpTo(s, indent, depth + 1);
                if (++i < o_.size()) s += ',';
                s += nl;
            }
        }
        s += padEnd;
        s += '}';
        break;
    }
}

std::string Val::dump(int indent) const {
    std::string s;
    s.reserve(4096);
    dumpTo(s, indent, 0);
    return s;
}

// ------------------------------------------------------------------ Разбор --
namespace {

struct Parser {
    const char* p;
    const char* end;
    std::string err;

    void skip() {
        while (p < end) {
            if (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') { ++p; continue; }
            // Комментарии // и /* */ допускаем — удобно для правки файла вручную.
            if (*p == '/' && p + 1 < end && p[1] == '/') {
                while (p < end && *p != '\n') ++p;
                continue;
            }
            if (*p == '/' && p + 1 < end && p[1] == '*') {
                p += 2;
                while (p + 1 < end && !(*p == '*' && p[1] == '/')) ++p;
                if (p + 1 < end) p += 2;
                continue;
            }
            break;
        }
    }

    bool fail(const char* m) {
        if (err.empty()) {
            char b[128];
            std::snprintf(b, sizeof(b), "%s (позиция %d)", m, int(p - (end - (end - p)) ));
            err = m;
        }
        return false;
    }

    bool utf8Encode(unsigned cp, std::string& out) {
        if (cp < 0x80) out += char(cp);
        else if (cp < 0x800) { out += char(0xC0 | (cp >> 6)); out += char(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) {
            out += char(0xE0 | (cp >> 12));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        } else {
            out += char(0xF0 | (cp >> 18));
            out += char(0x80 | ((cp >> 12) & 0x3F));
            out += char(0x80 | ((cp >> 6) & 0x3F));
            out += char(0x80 | (cp & 0x3F));
        }
        return true;
    }

    bool parseString(std::string& out) {
        if (p >= end || *p != '"') return fail("ожидалась строка");
        ++p;
        while (p < end && *p != '"') {
            if (*p == '\\') {
                ++p;
                if (p >= end) return fail("обрыв экранирующей последовательности");
                switch (*p) {
                    case '"':  out += '"';  break;
                    case '\\': out += '\\'; break;
                    case '/':  out += '/';  break;
                    case 'b':  out += '\b'; break;
                    case 'f':  out += '\f'; break;
                    case 'n':  out += '\n'; break;
                    case 'r':  out += '\r'; break;
                    case 't':  out += '\t'; break;
                    case 'u': {
                        if (p + 4 >= end) return fail("короткая \\u-последовательность");
                        char hex[5] = {p[1], p[2], p[3], p[4], 0};
                        unsigned cp = unsigned(std::strtoul(hex, nullptr, 16));
                        p += 4;
                        if (cp >= 0xD800 && cp < 0xDC00 && p + 6 < end &&
                            p[1] == '\\' && p[2] == 'u') {
                            char hex2[5] = {p[3], p[4], p[5], p[6], 0};
                            const unsigned lo = unsigned(std::strtoul(hex2, nullptr, 16));
                            if (lo >= 0xDC00 && lo < 0xE000) {
                                cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                                p += 6;
                            }
                        }
                        utf8Encode(cp, out);
                        break;
                    }
                    default: return fail("неизвестная экранирующая последовательность");
                }
                ++p;
            } else {
                out += *p++;
            }
        }
        if (p >= end) return fail("незакрытая строка");
        ++p;
        return true;
    }

    bool parseValue(Val& v) {
        skip();
        if (p >= end) return fail("неожиданный конец файла");
        switch (*p) {
        case '{': {
            ++p;
            v = Val::obj();
            skip();
            if (p < end && *p == '}') { ++p; return true; }
            for (;;) {
                skip();
                std::string key;
                if (!parseString(key)) return false;
                skip();
                if (p >= end || *p != ':') return fail("ожидалось двоеточие");
                ++p;
                Val child;
                if (!parseValue(child)) return false;
                v.set(key, std::move(child));
                skip();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; return true; }
                return fail("ожидались , или }");
            }
        }
        case '[': {
            ++p;
            v = Val::arr();
            skip();
            if (p < end && *p == ']') { ++p; return true; }
            for (;;) {
                Val child;
                if (!parseValue(child)) return false;
                v.push(std::move(child));
                skip();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; return true; }
                return fail("ожидались , или ]");
            }
        }
        case '"': {
            std::string s;
            if (!parseString(s)) return false;
            v = Val(std::move(s));
            return true;
        }
        case 't':
            if (end - p >= 4 && std::strncmp(p, "true", 4) == 0) { p += 4; v = Val(true); return true; }
            return fail("неизвестный литерал");
        case 'f':
            if (end - p >= 5 && std::strncmp(p, "false", 5) == 0) { p += 5; v = Val(false); return true; }
            return fail("неизвестный литерал");
        case 'n':
            if (end - p >= 4 && std::strncmp(p, "null", 4) == 0) { p += 4; v = Val(); return true; }
            return fail("неизвестный литерал");
        default: {
            char* e = nullptr;
            const double d = std::strtod(p, &e);
            if (e == p) return fail("ожидалось число");
            p = e;
            v = Val(d);
            return true;
        }
        }
    }
};

}  // namespace

bool Val::parse(const std::string& text, Val& out, std::string& err) {
    Parser ps{text.c_str(), text.c_str() + text.size(), ""};
    // Пропускаем BOM, если он есть.
    if (text.size() >= 3 && uint8_t(text[0]) == 0xEF && uint8_t(text[1]) == 0xBB &&
        uint8_t(text[2]) == 0xBF)
        ps.p += 3;
    if (!ps.parseValue(out)) {
        err = ps.err.empty() ? "ошибка разбора JSON" : ps.err;
        return false;
    }
    ps.skip();
    return true;
}

}  // namespace js
