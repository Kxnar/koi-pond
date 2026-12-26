#pragma once
#include <cctype>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace koi {
// --- Minimal JSON parser for Hyprland IPC (j/monitors;j/clients) ---
struct Json {
    enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
    bool b = false;
    double n = 0;
    std::string s;
    std::vector<Json> arr;
    std::vector<std::pair<std::string, Json>> obj;

    const Json *get(const char *k) const {
        if (type != Obj)
            return nullptr;
        for (const auto &kv : obj)
            if (kv.first == k)
                return &kv.second;
        return nullptr;
    }
    std::string str(const char *k, const std::string &def = "") const {
        const Json *v = get(k);
        return (v && v->type == Str) ? v->s : def;
    }
    int integer(const char *k, int def = 0) const {
        const Json *v = get(k);
        if (!v || v->type != Num || !std::isfinite(v->n))
            return def;
        double r = std::round(v->n);
        if (r < double(INT_MIN) || r > double(INT_MAX))
            return def;
        return int(r);
    }
    bool boolean(const char *k, bool def = false) const {
        const Json *v = get(k);
        return (v && v->type == Bool) ? v->b : def;
    }
};

struct JsonParser {
    const char *p;
    const char *end;
    void ws() {
        while (p < end && std::isspace(static_cast<unsigned char>(*p)))
            p++;
    }
    bool parse_str(std::string &out) {
        if (p >= end || *p != '"')
            return false;
        p++;
        out.clear();
        while (p < end) {
            char c = *p++;
            if (c == '"')
                return true;
            if (c == '\\' && p < end) {
                char e = *p++;
                if (e == 'n')
                    out += '\n';
                else if (e == 't')
                    out += '\t';
                else if (e == 'r')
                    out += '\r';
                else if (e == 'u' && p + 4 <= end) {
                    p += 4;
                    out += '?';
                } else
                    out += e;
            } else {
                out += c;
            }
        }
        return false;
    }
    static constexpr int kMaxDepth = 64;
    bool parse(Json &v, int depth = 0) {
        if (depth >= kMaxDepth)
            return false;
        ws();
        if (p >= end)
            return false;
        char c = *p;
        if (c == '"') {
            v.type = Json::Str;
            return parse_str(v.s);
        }
        if (c == '{') {
            v.type = Json::Obj;
            p++;
            ws();
            if (p < end && *p == '}') {
                p++;
                return true;
            }
            while (p < end) {
                ws();
                std::string k;
                if (!parse_str(k))
                    return false;
                ws();
                if (p >= end || *p != ':')
                    return false;
                p++;
                Json child;
                if (!parse(child, depth + 1))
                    return false;
                v.obj.emplace_back(std::move(k), std::move(child));
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == '}') {
                    p++;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == '[') {
            v.type = Json::Arr;
            p++;
            ws();
            if (p < end && *p == ']') {
                p++;
                return true;
            }
            while (p < end) {
                Json child;
                if (!parse(child, depth + 1))
                    return false;
                v.arr.push_back(std::move(child));
                ws();
                if (p < end && *p == ',') {
                    p++;
                    continue;
                }
                if (p < end && *p == ']') {
                    p++;
                    return true;
                }
                return false;
            }
            return false;
        }
        if (c == 't' && end - p >= 4 && std::memcmp(p, "true", 4) == 0) {
            v.type = Json::Bool;
            v.b = true;
            p += 4;
            return true;
        }
        if (c == 'f' && end - p >= 5 && std::memcmp(p, "false", 5) == 0) {
            v.type = Json::Bool;
            v.b = false;
            p += 5;
            return true;
        }
        if (c == 'n' && end - p >= 4 && std::memcmp(p, "null", 4) == 0) {
            v.type = Json::Null;
            p += 4;
            return true;
        }
        char *next = nullptr;
        v.n = std::strtod(p, &next);
        if (next == p)
            return false;
        v.type = Json::Num;
        p = next;
        return true;
    }
};

inline bool parse_json(const std::string &s, Json &out) {
    JsonParser jp{s.data(), s.data() + s.size()};
    return jp.parse(out);
}
} // namespace koi
