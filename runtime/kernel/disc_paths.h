#pragma once
// The path arithmetic of the guest's file layer (files.cpp), kept out of it
// so the host checks can run the same code: how a guest path splits into a
// device and the name under it, how a name is matched against the pattern of
// a directory query, and how the disc's table answers a name and a listing
// when the game runs straight from a disc image.
//
// The disc's namespace is flat -- the title reads only root files and keeps
// everything else inside the CPKs -- so a table lookup is the whole of the
// resolution there: a name is answered whole or not at all, and a name with
// a directory part in it misses, exactly as it would on the real disc.
#include "disc_table.h"

#include <algorithm>
#include <cctype>
#include <string>
#include <utility>
#include <vector>

namespace kernel
{
    inline std::string Lower(std::string s)
    {
        for (char& c : s) c = char(std::tolower(uint8_t(c)));
        return s;
    }

    // "game:\\zone\\common.ff"        -> device "game",   path "zone\\common.ff"
    // "\\Device\\Cdrom0\\zone\\x.ff" -> device "cdrom0", path "zone\\x.ff"
    inline void SplitDevice(const std::string& guestPath, std::string& device, std::string& relative)
    {
        std::string p = guestPath;
        if (auto colon = p.find(':'); colon != std::string::npos)
        {
            device = Lower(p.substr(0, colon));
            p = p.substr(colon + 1);
        }
        else if (p.rfind("\\Device\\", 0) == 0 || p.rfind("\\device\\", 0) == 0)
        {
            size_t slash = p.find('\\', 8);
            device = Lower(p.substr(8, slash == std::string::npos ? slash : slash - 8));
            p = (slash == std::string::npos) ? std::string() : p.substr(slash + 1);
        }
        while (!p.empty() && (p.front() == '\\' || p.front() == '/')) p.erase(p.begin());
        relative = p;
    }

    // The console's wildcard match: '*' and '?', case folded.
    inline bool MatchName(const std::string& name, const std::string& pattern)
    {
        if (pattern.empty() || pattern == "*") return true;
        size_t n = 0, p = 0, star = std::string::npos, mark = 0;
        while (n < name.size())
        {
            if (p < pattern.size() &&
                (pattern[p] == '?' ||
                 std::tolower(static_cast<unsigned char>(pattern[p])) ==
                     std::tolower(static_cast<unsigned char>(name[n]))))
            {
                n++;
                p++;
            }
            else if (p < pattern.size() && pattern[p] == '*')
            {
                star = p++;
                mark = n;
            }
            else if (star != std::string::npos)
            {
                p = star + 1;
                n = ++mark;
            }
            else return false;
        }
        while (p < pattern.size() && pattern[p] == '*') p++;
        return p == pattern.size();
    }

    // The entry a relative guest path names on the disc, or null. The root
    // itself (an empty name) is the caller's directory, never an entry, and
    // a name with a directory part in it cannot match: the root is all
    // there is.
    inline const DiscEntry* DiscResolve(const DiscTable& table, const std::string& relative)
    {
        if (relative.empty()) return nullptr;
        return table.Find(relative);
    }

    // The disc root's listing for a directory query: the entries whose name
    // matches `pattern`, in the sorted order listings are given in, each
    // with its size.
    inline std::vector<std::pair<std::string, uint64_t>> DiscListing(const DiscTable& table,
                                                                      const std::string& pattern)
    {
        std::vector<std::pair<std::string, uint64_t>> entries;
        for (const DiscEntry& entry : table.Entries())
            if (MatchName(entry.name, pattern)) entries.emplace_back(entry.name, entry.size);
        std::sort(entries.begin(), entries.end(),
                  [](const auto& a, const auto& b) { return a.first < b.first; });
        return entries;
    }
}
