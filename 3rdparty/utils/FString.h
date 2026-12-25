#ifndef RAPIDLINK_FSTRING_H
#define RAPIDLINK_FSTRING_H

#include <string>
#include <stdarg.h>
#include <cstdio>
#include <cstring>
#include <algorithm>
#include <cctype>
#include <climits>

#ifdef _WIN32
#  include <windows.h>
#else
#  include <codecvt>
#  include <locale>
#endif


class FString
{
public:
    FString() : buff() {}
    FString(const char* str)        : buff(str ? str : "") {}
    FString(const std::string& str) : buff(str) {}
    FString(std::string&& str)      : buff(std::move(str)) {}
    FString(const FString& other)   : buff(other.buff) {}
    FString(FString&& other)        : buff(std::move(other.buff)) {}
    ~FString() {}

    enum Encoding { Utf8 };

private:
    std::string buff;

public:

    /** 下标 */
    char&       operator[](size_t i)       { return buff.at(i); }
    const char& operator[](size_t i) const { return buff.at(i); }

    /** 赋值 */
    FString& operator=(const char* str)        { buff = str ? str : ""; return *this; }
    FString& operator=(const std::string& str) { buff = str;            return *this; }
    FString& operator=(std::string&& str)      { buff = std::move(str); return *this; }
    FString& operator=(const FString& other) { buff = other.buff; return *this; }
    FString& operator=(FString&& other) { buff = std::move(other.buff); return *this; }

    /** 追加运算符 */
    FString& operator+=(char byte)              { buff += byte;  return *this; }
    FString& operator+=(const char* str)        { if (str) buff += str; return *this; }
    FString& operator+=(const std::string& str) { buff += str;  return *this; }
    FString& operator+=(const FString& str)     { buff += str.buff; return *this; }

    /** 拼接运算符 */
    friend FString operator+(FString lhs, const FString& rhs)      { return lhs += rhs; }
    friend FString operator+(FString lhs, const char* rhs)          { return lhs += rhs; }
    friend FString operator+(FString lhs, const std::string& rhs)   { return lhs += rhs; }

    /** 比较运算符 */
    bool operator==(const char* s)         const { return buff == (s ? s : ""); }
    bool operator==(const std::string& s)  const { return buff == s; }
    bool operator==(const FString& s)      const { return buff == s.buff; }
    bool operator!=(const char* s)         const { return !(*this == s); }
    bool operator!=(const std::string& s)  const { return !(*this == s); }
    bool operator!=(const FString& s)      const { return !(*this == s); }
    bool operator< (const FString& s)      const { return buff < s.buff; } 

    /** 隐式转换 */
    operator const std::string&() const { return buff; }
    operator const char*()        const { return buff.c_str(); }

    /** 读写 */
    void               set(const std::string& str) { buff = str; }
    const std::string& get()        const { return buff; }
    const std::string& string()     const { return buff; }
    const char*        constPtr()   const { return buff.c_str(); }
    const char*        kwszPtr()    const { return buff.c_str(); }
    const char*        kTCharPtr()  const { return buff.c_str(); }
    const char*        kACharPtr()  const { return buff.c_str(); }

    /** 属性 */
    void        clear()             { buff.clear(); }
    size_t      length()    const   { return buff.size(); }
    size_t      tcharLength() const { return buff.size(); }
    bool        isEmpty()   const   { return buff.empty(); }
    size_t      capacity()  const   { return buff.capacity(); }
    const char& at(size_t i) const  { return buff.at(i); }

    /** 追加（成员函数版） */
    void append(char byte)              { buff += byte; }
    void append(const char* str)        { if (str) buff.append(str); }
    void append(const std::string& str) { buff.append(str); }
    void append(const FString& str)     { buff.append(str.buff); }

    /** 查找（未找到返回 -1，与原接口兼容） */
    int find(char ch, int from = 0)             const { return _pos(buff.find(ch, (size_t)from)); }
    int find(const char* s, int from = 0)       const { return s ? _pos(buff.find(s, (size_t)from)) : -1; }
    int find(const FString& s, int from = 0)    const { return _pos(buff.find(s.buff, (size_t)from)); }
    int find_last_of(char ch)                    const { return _pos(buff.find_last_of(ch)); }
    int find_last_of(const char* s)              const { return s ? _pos(buff.find_last_of(s)) : -1; }

    /** 大小写转换（ASCII） */
    FString toUpperCase() const {
        FString s(*this);
        std::transform(s.buff.begin(), s.buff.end(), s.buff.begin(), ::toupper);
        return s;
    }
    FString toLowerCase() const {
        FString s(*this);
        std::transform(s.buff.begin(), s.buff.end(), s.buff.begin(), ::tolower);
        return s;
    }

    /** 比较（可忽略大小写） */
    bool isEqual(const char* s, bool ignoreCase = false) const {
        if (!s) return false;
        if (!ignoreCase) return buff == s;
        return toLowerCase().buff == FString(s).toLowerCase().buff;
    }
    static bool isEqual(const std::string& a, const std::string& b, bool ignoreCase = false) {
        if (!ignoreCase) return a == b;
        std::string la(a), lb(b);
        std::transform(la.begin(), la.end(), la.begin(), ::tolower);
        std::transform(lb.begin(), lb.end(), lb.begin(), ::tolower);
        return la == lb;
    }

    /** 截取 */
    FString substr(int start, int len = -1) const {
        int sz = (int)buff.size();
        if (start < 0) start = std::max(0, sz + start);
        if (start >= sz) return FString();
        if (len < 0) return FString(buff.substr((size_t)start));
        return FString(buff.substr((size_t)start, (size_t)len));
    }
    FString slice(int start, int end = INT_MAX) const {
        int sz = (int)buff.size();
        if (start < 0) start = std::max(0, sz + start);
        if (end   < 0) end   = std::max(0, sz + end);
        if (end == INT_MAX) end = sz;
        start = std::min(start, sz);
        end   = std::min(end,   sz);
        if (end <= start) return FString();
        return FString(buff.substr((size_t)start, (size_t)(end - start)));
    }

    /** 格式化 */
    static std::string _format(const char* fmt, va_list ap) {
        if (!fmt) return std::string();
#if defined(_MSC_VER) && _MSC_VER < 1900
        va_list ap2 = ap;
        int needed = _vscprintf(fmt, ap2);
#else
        va_list ap2;
        va_copy(ap2, ap);
        int needed = std::vsnprintf(nullptr, 0, fmt, ap2);
        va_end(ap2);
#endif
        if (needed <= 0) return std::string();
        std::string result(needed + 1, '\0');
#if defined(_MSC_VER) && _MSC_VER < 1900
        _vsnprintf_s(&result[0], result.size(), _TRUNCATE, fmt, ap);
#else
        std::vsnprintf(&result[0], result.size(), fmt, ap);
#endif
        result.resize((size_t)needed);
        return result;
    }
    static std::string _format(const char* fmt, ...) {
        va_list ap; va_start(ap, fmt);
        std::string s = _format(fmt, ap);
        va_end(ap);
        return s;
    }
    FString& format(const char* fmt, ...) {
        va_list ap; va_start(ap, fmt);
        buff = _format(fmt, ap);
        va_end(ap);
        return *this;
    }

    /** 数值转换 */
    static int                toInt32(const char* s)        { return std::stoi(s); }
    static int                toInt32(const std::string& s) { return std::stoi(s); }
    static unsigned int       toUint32(const char* s)        { return (unsigned int)std::stoul(s); }
    static unsigned int       toUint32(const std::string& s) { return (unsigned int)std::stoul(s); }
    static long long          toInt64(const char* s)         { return std::stoll(s); }
    static long long          toInt64(const std::string& s)  { return std::stoll(s); }
    static unsigned long long toUint64(const char* s)         { return std::stoull(s); }
    static unsigned long long toUint64(const std::string& s)  { return std::stoull(s); }
    static float              toFloat32(const char* s)        { return std::stof(s); }
    static float              toFloat32(const std::string& s) { return std::stof(s); }
    static double             toFloat64(const char* s)        { return std::stod(s); }
    static double             toFloat64(const std::string& s) { return std::stod(s); }

    /** 编码转换 */
#ifdef _WIN32
    static std::string utf16_to_utf8(const std::wstring& str) {
        if (str.empty()) return std::string();
        int n = WideCharToMultiByte(CP_UTF8, 0, str.c_str(), (int)str.size(), nullptr, 0, nullptr, nullptr);
        std::string result(n, '\0');
        WideCharToMultiByte(CP_UTF8, 0, str.c_str(), (int)str.size(), &result[0], n, nullptr, nullptr);
        return result;
    }
    static std::string utf16_to_utf8(const wchar_t* str) {
        return str ? utf16_to_utf8(std::wstring(str)) : std::string();
    }
    static std::wstring utf8_to_utf16(const std::string& str) {
        if (str.empty()) return std::wstring();
        int n = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), (int)str.size(), nullptr, 0);
        std::wstring result(n, L'\0');
        MultiByteToWideChar(CP_UTF8, 0, str.c_str(), (int)str.size(), &result[0], n);
        return result;
    }
    static std::wstring utf8_to_utf16(const char* str) {
        return str ? utf8_to_utf16(std::string(str)) : std::wstring();
    }
#else
    static std::string utf16_to_utf8(const std::wstring& str) {
        std::wstring_convert<std::codecvt_utf8<wchar_t>> c;
        return c.to_bytes(str);
    }
    static std::string utf16_to_utf8(const wchar_t* str) {
        return str ? utf16_to_utf8(std::wstring(str)) : std::string();
    }
    static std::wstring utf8_to_utf16(const std::string& str) {
        std::wstring_convert<std::codecvt_utf8<wchar_t>> c;
        return c.from_bytes(str);
    }
    static std::wstring utf8_to_utf16(const char* str) {
        return str ? utf8_to_utf16(std::string(str)) : std::wstring();
    }
#endif

private:
    static int _pos(size_t p) { return p == std::string::npos ? -1 : (int)p; }
};

#endif // RAPIDLINK_FSTRING_H
