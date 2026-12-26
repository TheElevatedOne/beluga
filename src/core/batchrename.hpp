// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

// Renaming several items at once: the new names from the old ones and a set of options, and the order of renames
// that also works when names are swapped. No file is touched here.

#include <gio/gio.h>

#include <string>
#include <vector>

namespace beluga {

struct BatchEntry {
    std::string name;
    std::string dir;    // its folder: names only clash within one folder (search results come from several)
    bool isDir = false;
    gint64 mtime = 0;   // seconds since the epoch, for [D]
};

enum class BatchCase { Keep, Lower, Upper, Title };
enum class BatchPart { Name, Extension, Both };

// The steps run in this order on the name without its extension; the extension is kept (only "Case" can change it).
struct BatchOptions {
    // 1. Template: [N] the old name, [E] the extension without its dot, [C] or a run of # the counter, [D] the date
    //    the item was modified. Without [N] and without a counter, the counter is appended ("New name" -> "New name 1").
    std::string nameTemplate = "[N]";
    // 2. Find and replace (every occurrence). A regular expression may use \1 … in the replacement.
    std::string find, replace;
    bool regex = false, ignoreCase = false;
    // 3. Remove `removeCount` characters starting at `removeAt` (0 = the first), counted from the end if asked.
    int removeCount = 0, removeAt = 0;
    bool removeFromEnd = false;
    // 4. Insert text at `insertAt` (0 = in front; from the end: 0 = behind the name).
    std::string insert;
    int insertAt = 0;
    bool insertFromEnd = false;
    // 5. Case.
    BatchCase letterCase = BatchCase::Keep;
    BatchPart casePart = BatchPart::Name;
    // The counter: its digits are at least `digits`, the length of the # run, and what the last number needs.
    int start = 1, step = 1, digits = 0;
    std::string dateFormat = "%Y-%m-%d";
};

enum class BatchProblem { None, Empty, Slash, Duplicate, Exists };

struct BatchResult {
    std::vector<std::string> names;       // one per entry
    std::vector<BatchProblem> problems;   // one per entry
    std::string error;                    // the regular expression is wrong: nothing can be renamed
    bool ok() const;                      // no error and no problem
    int changed(const std::vector<BatchEntry> &entries) const;   // how many names differ from the old ones
};

// `others`: (folder, name) of what else is in the folders (a new name must not be one of them).
BatchResult batch_names(const std::vector<BatchEntry> &entries, const BatchOptions &o,
                        const std::vector<std::pair<std::string, std::string>> &others = {});

// The renames to do, in order. Where a new name is still taken by another item of the batch (a swap, a chain),
// the item goes to a temporary name first.
struct BatchStep {
    size_t entry;
    std::string from, to;
};
std::vector<BatchStep> batch_plan(const std::vector<std::string> &oldNames, const std::vector<std::string> &newNames);

// Renames the files (entries[i] describes files[i]) to newNames. `done` gets every rename that happened, in order,
// as (from URI, to URI): one undo step. An item that can't get its new name keeps its old one. Returns the errors.
std::vector<std::string> batch_rename(const std::vector<GFile *> &files, const std::vector<BatchEntry> &entries,
                                      const std::vector<std::string> &newNames, std::vector<std::pair<std::string, std::string>> &done);

} // namespace beluga
