#pragma once

// Ghép chuỗi JSON bằng tay: chỉ cần chuỗi, số, true/false nên không dùng thư viện riêng

#include <cstdio>
#include <string>

namespace app {

// "abc" → "\"abc\"", thoát các ký tự đặc biệt của JSON
inline std::string jsonStr(const std::string& s) {
    std::string out = "\"";
    for (unsigned char c : s) {
        switch (c) {
            case '"':  out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n";  break;
            case '\r': out += "\\r";  break;
            case '\t': out += "\\t";  break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    return out + "\"";
}

inline std::string jsonNum(double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.1f", v);
    return buf;
}

inline const char* jsonBool(bool b) { return b ? "true" : "false"; }

}  // namespace app
