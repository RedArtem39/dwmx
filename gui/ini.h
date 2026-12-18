// SPDX-License-Identifier: GPL-2.0-or-later
// dwmx.ini as an editable document: comments, order and unknown keys survive, only the touched values change.
#pragma once
#include <windows.h>
#include <string>
#include <vector>

class Ini {
public:
    std::wstring path;
    DWORD error = 0;

    bool Load() {
        std::string t;
        if (!Read(&t)) return false;
        if (t.size() >= 2 && (BYTE)t[0] >= 0xFE && (BYTE)t[1] >= 0xFE) { error = ERROR_INVALID_DATA; return false; }   // UTF-16: leave alone
        Parse(t);
        return true;
    }
    std::string Text() const { std::string t; for (auto& l : lines) t += l; return t; }
    void Parse(const std::string& t) {
        lines.clear();
        for (size_t i = 0; i < t.size();) { size_t e = t.find('\n', i); e = e == std::string::npos ? t.size() : e + 1; lines.push_back(t.substr(i, e - i)); i = e; }
    }
    // Written in place: the file keeps its access rights (it may be the only thing in its folder we can write).
    bool Save() {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, FILE_SHARE_READ, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (f == INVALID_HANDLE_VALUE) { error = GetLastError(); return false; }
        std::string t = Text();
        DWORD w = 0;
        bool ok = WriteFile(f, t.data(), (DWORD)t.size(), &w, nullptr) && w == t.size() && SetEndOfFile(f);
        error = ok ? 0 : GetLastError();
        CloseHandle(f);
        return ok;
    }

    bool Has(const char* sect, const std::string& key) const { return Find(sect, key) >= 0; }
    std::string Get(const char* sect, const std::string& key, const char* def = "") const {
        int i = Find(sect, key);
        if (i < 0) return def;
        size_t a, b; ValueRange(lines[i], &a, &b);
        return b > a ? lines[i].substr(a, b - a) : def;
    }
    void Set(const char* sect, const std::string& key, const std::string& value) {
        int i = Find(sect, key);
        if (i >= 0) { size_t a, b; ValueRange(lines[i], &a, &b); lines[i].replace(a, b - a, value); return; }
        std::string line = key + " = " + value + "\r\n";
        int s = Section(sect);
        if (s < 0) {
            if (!lines.empty()) { if (lines.back().back() != '\n') lines.back() += "\r\n"; lines.push_back("\r\n"); }
            lines.push_back(std::string("[") + sect + "]\r\n");
            lines.push_back(line);
            return;
        }
        int at = s + 1;                                        // after the section's last non-empty line
        for (int k = s + 1; k < (int)lines.size() && !IsSection(lines[k]); k++) if (!Trim(lines[k]).empty()) at = k + 1;
        if (lines[at - 1].back() != '\n') lines[at - 1] += "\r\n";
        lines.insert(lines.begin() + at, line);
    }
    void Erase(const char* sect, const std::string& key) { int i = Find(sect, key); if (i >= 0) lines.erase(lines.begin() + i); }

private:
    std::vector<std::string> lines;

    bool Read(std::string* out) {
        HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
        if (f == INVALID_HANDLE_VALUE) { error = GetLastError(); return false; }
        DWORD n = GetFileSize(f, nullptr), r = 0;
        if (n > 1 << 20) { CloseHandle(f); error = ERROR_FILE_TOO_LARGE; return false; }
        out->resize(n);
        bool ok = ReadFile(f, out->data(), n, &r, nullptr) && r == n;
        error = ok ? 0 : GetLastError();
        CloseHandle(f);
        return ok;
    }
    static std::string Trim(const std::string& s) {
        size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
        return a == std::string::npos ? "" : s.substr(a, b - a + 1);
    }
    static bool IsSection(const std::string& l) { std::string t = Trim(l); return !t.empty() && t[0] == '['; }
    int Section(const char* sect) const {
        std::string want = std::string("[") + sect + "]";
        for (int i = 0; i < (int)lines.size(); i++) if (_stricmp(Trim(lines[i]).substr(0, want.size()).c_str(), want.c_str()) == 0) return i;
        return -1;
    }
    int Find(const char* sect, const std::string& key) const {
        int s = Section(sect);
        if (s < 0) return -1;
        for (int i = s + 1; i < (int)lines.size() && !IsSection(lines[i]); i++) {
            size_t e = lines[i].find('=');
            std::string t = Trim(lines[i]);
            if (e == std::string::npos || t[0] == ';') continue;
            if (_stricmp(Trim(lines[i].substr(0, e)).c_str(), key.c_str()) == 0) return i;
        }
        return -1;
    }
    static void ValueRange(const std::string& l, size_t* a, size_t* b) {
        size_t s = l.find('=') + 1, e = l.find(';', s);
        if (e == std::string::npos) e = l.size();
        while (s < e && (l[s] == ' ' || l[s] == '\t')) s++;
        while (e > s && strchr(" \t\r\n", l[e - 1])) e--;
        *a = s; *b = e;
    }
};
