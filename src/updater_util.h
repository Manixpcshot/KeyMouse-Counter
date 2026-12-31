#pragma once
// Pure helpers for the auto-updater: JSON field extraction and version
// comparison. No Windows dependencies so they can be unit-tested anywhere.
#include <string>
#include <cstdlib>
#include <cctype>

// Append one Unicode code point as UTF-8.
inline void KmcAppendUtf8(std::string& out, unsigned cp) {
    if (cp < 0x80) {
        out += (char)cp;
    } else if (cp < 0x800) {
        out += (char)(0xC0 | (cp >> 6));
        out += (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += (char)(0xE0 | (cp >> 12));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    } else {
        out += (char)(0xF0 | (cp >> 18));
        out += (char)(0x80 | ((cp >> 12) & 0x3F));
        out += (char)(0x80 | ((cp >> 6) & 0x3F));
        out += (char)(0x80 | (cp & 0x3F));
    }
}

// Read the four hex digits of a \uXXXX escape starting at text[p].
inline bool KmcHex4(const std::string& text, size_t p, unsigned& v) {
    if (p + 4 > text.size()) return false;
    v = 0;
    for (size_t i = p; i < p + 4; i++) {
        char c = text[i];
        unsigned d;
        if (c >= '0' && c <= '9') d = (unsigned)(c - '0');
        else if (c >= 'a' && c <= 'f') d = (unsigned)(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') d = (unsigned)(c - 'A' + 10);
        else return false;
        v = v * 16 + d;
    }
    return true;
}

// Extract the string value of the first occurrence of "key" in a JSON text.
// Handles escapes (\" \\ \n \t \r \/ \b \f and \uXXXX incl. surrogate
// pairs, which are decoded to UTF-8).
inline bool KmcJsonGetString(const std::string& text, const char* key, std::string& out) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = text.find(pat);
    if (p == std::string::npos) return false;
    p = text.find(':', p + pat.size());
    if (p == std::string::npos) return false;
    p++;
    while (p < text.size() && (text[p] == ' ' || text[p] == '\t' || text[p] == '\n' || text[p] == '\r')) p++;
    if (p >= text.size() || text[p] != '"') return false;
    p++;
    out.clear();
    while (p < text.size() && text[p] != '"') {
        if (text[p] == '\\' && p + 1 < text.size()) {
            p++;
            char c = text[p++];
            switch (c) {
                case 'n': out += '\n'; break;
                case 't': out += '\t'; break;
                case 'r': out += '\r'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'u': { // p already sits just after the 'u'
                    unsigned cp = 0;
                    if (!KmcHex4(text, p, cp)) { out += 'u'; break; }
                    p += 4;
                    if (cp >= 0xD800 && cp <= 0xDBFF && p + 6 <= text.size() &&
                        text[p] == '\\' && text[p + 1] == 'u') {
                        unsigned lo = 0;
                        if (KmcHex4(text, p + 2, lo) && lo >= 0xDC00 && lo <= 0xDFFF) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                            p += 6;
                        }
                    }
                    KmcAppendUtf8(out, cp);
                    break;
                }
                default: out += c; break; // includes " \ / and dropped u
            }
        } else {
            out += text[p++];
        }
    }
    return true;
}

// Find "key": <number> at or after `from`; returns -1 when absent.
inline long long KmcJsonGetNumber(const std::string& text, const char* key, size_t from = 0) {
    std::string pat = std::string("\"") + key + "\"";
    size_t p = text.find(pat, from);
    if (p == std::string::npos) return -1;
    p = text.find(':', p + pat.size());
    if (p == std::string::npos) return -1;
    p++;
    while (p < text.size() && (text[p] == ' ' || text[p] == '\t' || text[p] == '\n' || text[p] == '\r')) p++;
    if (p >= text.size() || (text[p] != '-' && !isdigit((unsigned char)text[p]))) return -1;
    return strtoll(text.c_str() + p, nullptr, 10);
}

// Parse "v1.4", "V1.4.2", "1.4" -> [major, minor, patch]. False if unusable.
inline bool KmcParseVersion(const std::string& s, int v[3]) {
    v[0] = v[1] = v[2] = 0;
    size_t i = 0;
    if (!s.empty() && (s[0] == 'v' || s[0] == 'V')) i = 1;
    if (i >= s.size() || !isdigit((unsigned char)s[i])) return false;
    for (int k = 0; k < 3; k++) {
        if (i >= s.size() || !isdigit((unsigned char)s[i])) break;
        long long val = 0;
        while (i < s.size() && isdigit((unsigned char)s[i])) {
            val = val * 10 + (s[i] - '0');
            if (val > 1000000) val = 1000000;
            i++;
        }
        v[k] = (int)val;
        if (k < 2 && i < s.size() && s[i] == '.') i++;
    }
    return true;
}

// True when `remote` is a strictly newer version than `local`.
inline bool KmcIsNewer(const std::string& remote, const std::string& local) {
    int a[3], b[3];
    if (!KmcParseVersion(remote, a)) return false;
    if (!KmcParseVersion(local, b)) return false;
    for (int i = 0; i < 3; i++) {
        if (a[i] > b[i]) return true;
        if (a[i] < b[i]) return false;
    }
    return false;
}
