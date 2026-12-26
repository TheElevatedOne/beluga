// SPDX-License-Identifier: GPL-2.0-or-later
#include "batchrename.hpp"

#include "fileops.hpp"
#include "util.hpp"

#include <algorithm>
#include <map>
#include <set>

namespace beluga {

namespace {

std::string utf8_sub(const std::string &s, glong from, glong to)
{
    glong len = g_utf8_strlen(s.c_str(), -1);
    from = std::clamp(from, (glong)0, len);
    to = std::clamp(to, from, len);
    const char *a = g_utf8_offset_to_pointer(s.c_str(), from), *b = g_utf8_offset_to_pointer(s.c_str(), to);
    return std::string(a, b);
}

std::string replace_all(const std::string &s, const std::string &find, const std::string &with, bool ignoreCase)
{
    if (find.empty()) return s;
    if (!ignoreCase) {
        std::string out;
        size_t pos = 0, hit;
        while ((hit = s.find(find, pos)) != std::string::npos) {
            out.append(s, pos, hit - pos);
            out += with;
            pos = hit + find.size();
        }
        out.append(s, pos, std::string::npos);
        return out;
    }
    // Without regard to case: as a regular expression of the escaped text.
    char *escaped = g_regex_escape_string(find.c_str(), -1);
    GRegex *re = g_regex_new(escaped, G_REGEX_CASELESS, GRegexMatchFlags(0), nullptr);
    g_free(escaped);
    if (!re) return s;
    char *r = g_regex_replace_literal(re, s.c_str(), -1, 0, with.c_str(), GRegexMatchFlags(0), nullptr);
    g_regex_unref(re);
    return r ? take(r) : s;
}

std::string title_case(const std::string &s)
{
    std::string out;
    bool start = true;
    for (const char *p = s.c_str(); *p; p = g_utf8_next_char(p)) {
        gunichar c = g_utf8_get_char(p);
        gunichar t = g_unichar_isalnum(c) ? (start ? g_unichar_totitle(c) : g_unichar_tolower(c)) : c;
        start = !g_unichar_isalnum(c) && c != '\'';
        char buf[8];
        out.append(buf, g_unichar_to_utf8(t, buf));
    }
    return out;
}

std::string apply_case(const std::string &s, BatchCase c)
{
    switch (c) {
    case BatchCase::Lower: return take(g_utf8_strdown(s.c_str(), -1));
    case BatchCase::Upper: return take(g_utf8_strup(s.c_str(), -1));
    case BatchCase::Title: return title_case(s);
    case BatchCase::Keep: break;
    }
    return s;
}

std::string date_text(gint64 mtime, const std::string &format)
{
    GDateTime *dt = g_date_time_new_from_unix_local(mtime);
    if (!dt) return {};
    char *t = g_date_time_format(dt, format.c_str());
    g_date_time_unref(dt);
    return t ? take(t) : std::string();
}

} // namespace

bool BatchResult::ok() const
{
    return error.empty() && std::all_of(problems.begin(), problems.end(), [](BatchProblem p) { return p == BatchProblem::None; });
}

int BatchResult::changed(const std::vector<BatchEntry> &entries) const
{
    int n = 0;
    for (size_t i = 0; i < entries.size() && i < names.size(); ++i) n += names[i] != entries[i].name;
    return n;
}

BatchResult batch_names(const std::vector<BatchEntry> &entries, const BatchOptions &o,
                        const std::vector<std::pair<std::string, std::string>> &others)
{
    BatchResult r;
    r.names.resize(entries.size());
    r.problems.assign(entries.size(), BatchProblem::None);
    GRegex *re = nullptr;
    if (o.regex && !o.find.empty()) {
        GError *err = nullptr;
        re = g_regex_new(o.find.c_str(), o.ignoreCase ? G_REGEX_CASELESS : GRegexCompileFlags(0), GRegexMatchFlags(0), &err);
        if (!re) {
            r.error = err->message;
            g_error_free(err);
        }
    }
    const std::string &t = o.nameTemplate;
    // [N] or [n]: typed either way.
    auto tag = [&t](size_t p, char letter) {
        return p + 2 < t.size() && t[p] == '[' && g_ascii_toupper(t[p + 1]) == letter && t[p + 2] == ']';
    };
    bool hasName = false, hasCounter = t.find('#') != std::string::npos;
    for (size_t p = 0; p < t.size(); ++p) {
        hasName = hasName || tag(p, 'N');
        hasCounter = hasCounter || tag(p, 'C');
    }
    gint64 last = (gint64)o.start + (gint64)o.step * (gint64)(entries.empty() ? 0 : entries.size() - 1);
    int need = (int)std::to_string(std::max<gint64>(std::llabs((long long)last), std::llabs((long long)o.start))).size();
    for (size_t i = 0; i < entries.size(); ++i) {
        const BatchEntry &e = entries[i];
        auto [stem, ext] = split_extension(e.name, e.isDir);
        gint64 n = (gint64)o.start + (gint64)o.step * (gint64)i;
        auto counter = [&](int minDigits) {
            int digits = std::max({1, minDigits, o.digits, need});
            return printf_str("%s%0*lld", n < 0 ? "-" : "", digits, (long long)std::llabs((long long)n));
        };
        // 1. template
        std::string s;
        for (size_t p = 0; p < t.size();) {
            if (tag(p, 'N')) {
                s += stem;
                p += 3;
            } else if (tag(p, 'E')) {
                s += ext.empty() ? std::string() : ext.substr(1);
                p += 3;
            } else if (tag(p, 'C')) {
                s += counter(0);
                p += 3;
            } else if (tag(p, 'D')) {
                s += date_text(e.mtime, o.dateFormat);
                p += 3;
            } else if (t[p] == '#') {
                int run = 0;
                while (p < t.size() && t[p] == '#') ++run, ++p;
                s += counter(run);
            } else {
                s += t[p++];
            }
        }
        if (!hasName && !hasCounter) s += " " + counter(0);
        // 2. find and replace
        if (re) {
            if (char *out = g_regex_replace(re, s.c_str(), -1, 0, o.replace.c_str(), GRegexMatchFlags(0), nullptr)) s = take(out);
        } else if (!o.regex) {
            s = replace_all(s, o.find, o.replace, o.ignoreCase);
        }
        // 3. remove
        if (o.removeCount > 0) {
            glong len = g_utf8_strlen(s.c_str(), -1);
            glong from = o.removeFromEnd ? len - o.removeAt - o.removeCount : o.removeAt;
            glong to = from + o.removeCount;
            from = std::clamp(from, (glong)0, len);
            to = std::clamp(to, from, len);
            s = utf8_sub(s, 0, from) + utf8_sub(s, to, len);
        }
        // 4. insert
        if (!o.insert.empty()) {
            glong len = g_utf8_strlen(s.c_str(), -1);
            glong at = std::clamp<glong>(o.insertFromEnd ? len - o.insertAt : o.insertAt, 0, len);
            s = utf8_sub(s, 0, at) + o.insert + utf8_sub(s, at, len);
        }
        // 5. case
        std::string x = ext;
        if (o.casePart != BatchPart::Extension) s = apply_case(s, o.letterCase);
        if (o.casePart != BatchPart::Name) x = apply_case(x, o.letterCase);
        r.names[i] = s + x;
    }
    if (re) g_regex_unref(re);
    // What can't be done.
    std::map<std::pair<std::string, std::string>, int> count;
    for (size_t i = 0; i < entries.size(); ++i) count[{entries[i].dir, r.names[i]}]++;
    std::set<std::pair<std::string, std::string>> taken(others.begin(), others.end());
    for (size_t i = 0; i < entries.size(); ++i) {
        const std::string &n = r.names[i];
        if (trim(n).empty() || n == "." || n == "..") r.problems[i] = BatchProblem::Empty;
        else if (n.find('/') != std::string::npos) r.problems[i] = BatchProblem::Slash;
        else if (count[{entries[i].dir, n}] > 1) r.problems[i] = BatchProblem::Duplicate;
        else if (n != entries[i].name && taken.count({entries[i].dir, n})) r.problems[i] = BatchProblem::Exists;
    }
    return r;
}

std::vector<BatchStep> batch_plan(const std::vector<std::string> &oldNames, const std::vector<std::string> &newNames)
{
    std::vector<BatchStep> plan;
    std::set<std::string> moving;   // old names that go away
    for (size_t i = 0; i < oldNames.size() && i < newNames.size(); ++i)
        if (oldNames[i] != newNames[i]) moving.insert(oldNames[i]);
    std::vector<std::pair<size_t, std::string>> parked;   // entry, temporary name
    guint32 tag = g_random_int();
    // Items whose new name another item of the batch still has step aside first.
    for (size_t i = 0; i < oldNames.size() && i < newNames.size(); ++i) {
        if (oldNames[i] == newNames[i] || !moving.count(newNames[i])) continue;
        std::string tmp = printf_str(".beluga-rename-%08x-%zu", tag, i);
        plan.push_back({i, oldNames[i], tmp});
        parked.push_back({i, tmp});
    }
    for (size_t i = 0; i < oldNames.size() && i < newNames.size(); ++i)
        if (oldNames[i] != newNames[i] && !moving.count(newNames[i])) plan.push_back({i, oldNames[i], newNames[i]});
    for (auto &[i, tmp] : parked) plan.push_back({i, tmp, newNames[i]});
    return plan;
}

std::vector<std::string> batch_rename(const std::vector<GFile *> &files, const std::vector<BatchEntry> &entries,
                                      const std::vector<std::string> &newNames, std::vector<std::pair<std::string, std::string>> &done)
{
    std::vector<std::string> errors;
    std::vector<Ref<GFile>> cur;
    for (GFile *f : files) cur.push_back(Ref<GFile>::share(f));
    std::vector<bool> failed(cur.size(), false);
    // Per folder: names only get in each other's way there.
    std::map<std::string, std::vector<size_t>> byDir;
    for (size_t i = 0; i < entries.size() && i < cur.size() && i < newNames.size(); ++i) byDir[entries[i].dir].push_back(i);
    for (auto &[dir, idx] : byDir) {
        std::vector<std::string> from, to;
        for (size_t i : idx) {
            from.push_back(entries[i].name);
            to.push_back(newNames[i]);
        }
        for (const BatchStep &step : batch_plan(from, to)) {
            size_t i = idx[step.entry];
            if (failed[i]) continue;
            Ref<GFile> renamed;
            GError *err = nullptr;
            if (rename_file(cur[i].get(), step.to, renamed, &err)) {
                done.emplace_back(file_uri(cur[i].get()), file_uri(renamed.get()));
                cur[i] = renamed;
                continue;
            }
            errors.push_back(entries[i].name + ": " + err->message);
            g_error_free(err);
            failed[i] = true;
            // Stuck under its temporary name: back to the old one.
            if (step.from != entries[i].name && rename_file(cur[i].get(), entries[i].name, renamed, nullptr)) {
                done.emplace_back(file_uri(cur[i].get()), file_uri(renamed.get()));
                cur[i] = renamed;
            }
        }
    }
    return errors;
}

} // namespace beluga
