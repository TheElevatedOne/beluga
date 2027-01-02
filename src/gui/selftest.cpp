// SPDX-License-Identifier: GPL-2.0-or-later
// Beluga: --selftest. Runs the file operation engine against a temporary
// folder and, with --screenshots DIR, renders the main window in each view mode to PNG.
// Everything runs in a throwaway profile (XDG dirs point into the temporary folder), so
// the user's settings, places and trash are never touched.
#include "customactions.hpp"
#include "app.hpp"
#include "archive.hpp"
#include "batchrename.hpp"
#include "diskusage.hpp"
#include "fileindex.hpp"
#include "filechooser.hpp"
#include "portal.hpp"
#include "diskusagewindow.hpp"
#include "fileops.hpp"
#include "mainwindow.hpp"
#include "mediainfo.hpp"
#include "places.hpp"
#include "placespanel.hpp"
#include "preferences.hpp"
#include "search.hpp"
#include "selftest_devices.hpp"
#include "settings.hpp"
#include "tabpage.hpp"
#include "vimmode.hpp"
#include "itemview.hpp"
#include "trash.hpp"
#include "undo.hpp"

#include <archive.h>
#include <archive_entry.h>
#include <glib/gstdio.h>

#include <algorithm>
#include <cstring>
#include <unistd.h>
#include <functional>
#include <iostream>

namespace beluga {

namespace {

int g_failures = 0;
bool g_devices = false;   // the stand-in devices are up
std::string g_root;
std::string g_shots;

void check(bool ok, const std::string &what)
{
    std::cout << (ok ? "PASS " : "FAIL ") << what << std::endl;
    if (!ok) g_failures++;
}

bool exists(const std::string &rel) { return g_file_test((g_root + "/files/" + rel).c_str(), G_FILE_TEST_EXISTS); }

void write(const std::string &rel, const std::string &content)
{
    std::string p = g_root + "/files/" + rel;
    g_mkdir_with_parents(dirname_of(p).c_str(), 0755);
    g_file_set_contents(p.c_str(), content.c_str(), -1, nullptr);
}

// A test archive: a folder, a folder only implied by its file, a file, a symbolic link and an entry that
// tries to escape with "..".
void make_archive(const std::string &path, const std::string &format)
{
    struct archive *a = archive_write_new();
    if (format == "zip") archive_write_set_format_zip(a);
    else if (format == "7z") archive_write_set_format_7zip(a);
    else if (format == "iso") archive_write_set_format_iso9660(a);
    else {
        archive_write_set_format_pax_restricted(a);
        archive_write_add_filter_gzip(a);
    }
    archive_write_open_filename(a, path.c_str());
    auto add = [&](const char *name, const std::string &data, unsigned type, const char *link = nullptr) {
        struct archive_entry *e = archive_entry_new();
        archive_entry_set_pathname(e, name);
        archive_entry_set_filetype(e, type);
        archive_entry_set_perm(e, type == AE_IFDIR ? 0755 : 0644);
        archive_entry_set_size(e, type == AE_IFREG ? (la_int64_t)data.size() : 0);
        archive_entry_set_mtime(e, 1700000000, 0);
        if (link) archive_entry_set_symlink(e, link);
        archive_write_header(a, e);
        if (type == AE_IFREG) archive_write_data(a, data.data(), data.size());
        archive_entry_free(e);
    };
    add("docs/", "", AE_IFDIR);
    add("docs/readme.txt", "hello archive", AE_IFREG);
    add("docs/sub/deep.txt", "deep", AE_IFREG);
    add("top.bin", std::string(1000, 'z'), AE_IFREG);
    if (format != "7z") add("link", "", AE_IFLNK, "docs/readme.txt");
    if (format != "iso") add("../evil.txt", "evil", AE_IFREG);
    archive_write_close(a);
    archive_write_free(a);
}

bool has_entry(const std::vector<archive::Entry> *v, const char *name)
{
    return v && std::any_of(v->begin(), v->end(), [&](const archive::Entry &e) { return e.name == name; });
}

Ref<GFile> F(const std::string &rel) { return Ref<GFile>(g_file_new_for_path((g_root + "/files/" + rel).c_str())); }

void run_job(FileJob::Ptr job)
{
    bool done = false;
    auto prev = job->onFinished;
    job->onFinished = [&done, prev](FileJob &j) {
        if (prev) prev(j);
        done = true;
    };
    job->start();
    gint64 deadline = g_get_monotonic_time() + 20 * G_USEC_PER_SEC;
    while (!done && g_get_monotonic_time() < deadline) g_main_context_iteration(nullptr, TRUE);
}

void wait_ms(int ms)
{
    gint64 end = g_get_monotonic_time() + ms * 1000;
    while (g_get_monotonic_time() < end) {
        while (g_main_context_iteration(nullptr, FALSE)) {}
        g_usleep(10000);
    }
}

void core_tests()
{
    // Audio details with FFmpeg (when built with it): one second of silence as a WAV file.
    if (mediainfo::available()) {
        std::string wav(44, '\0');
        auto put32 = [&](size_t at, guint32 v) { for (int i = 0; i < 4; ++i) wav[at + i] = char((v >> (8 * i)) & 0xff); };
        auto put16 = [&](size_t at, guint16 v) { wav[at] = char(v & 0xff); wav[at + 1] = char(v >> 8); };
        memcpy(&wav[0], "RIFF", 4); put32(4, 36 + 16000); memcpy(&wav[8], "WAVEfmt ", 8); put32(16, 16); put16(20, 1);
        put16(22, 1); put32(24, 8000); put32(28, 16000); put16(32, 2); put16(34, 16); memcpy(&wav[36], "data", 4); put32(40, 16000);
        wav.append(16000, '\0');
        std::string path = g_root + "/tone.wav";
        g_file_set_contents(path.c_str(), wav.data(), (gssize)wav.size(), nullptr);
        auto rows = mediainfo::probe(path);
        std::string audio, duration;
        for (auto &r : rows) {
            if (r.first == _("Audio:")) audio = r.second;
            if (r.first == _("Duration:")) duration = r.second;
        }
        check(duration == format_duration(1.0) && audio.find("8000 Hz") != std::string::npos && audio.find("16 bit") != std::string::npos,
              "audio details with FFmpeg (" + duration + "; " + audio + ")");
        g_unlink(path.c_str());
    }

    write("a.txt", "alpha");
    write("b.txt", "beta needle");
    write("file10.txt", "x");
    write("file2.txt", "x");
    write("Folder 1/c.txt", "gamma");
    write("Folder 2/deep/d.md", "delta");
    write(".hidden", "h");

    run_job(FileJob::copy({F("a.txt")}, F("Folder 1").get()));
    check(exists("Folder 1/a.txt") && exists("a.txt"), "copy a file into a folder");

    run_job(FileJob::copy({F("a.txt")}, F("Folder 1").get()));
    check(exists("Folder 1/a.txt") && !exists("Folder 1/a (1).txt"), "copy conflict without UI skips");

    run_job(FileJob::copy({F("a.txt")}, F("").get()));
    check(exists("a copy.txt"), "copy onto itself makes a copy");

    run_job(FileJob::move({F("b.txt")}, F("Folder 2").get()));
    check(exists("Folder 2/b.txt") && !exists("b.txt"), "move a file");

    UndoManager::instance().undo();
    wait_ms(500);
    check(exists("b.txt") && !exists("Folder 2/b.txt"), "undo move");
    UndoManager::instance().redo();
    wait_ms(500);
    check(exists("Folder 2/b.txt"), "redo move");

    run_job(FileJob::copy({F("Folder 2")}, F("Folder 1").get()));
    check(exists("Folder 1/Folder 2/deep/d.md"), "copy a folder tree");

    auto trashJob = FileJob::trash({F("Folder 1/c.txt")});
    run_job(trashJob);
    bool inTrash = false;
    for (auto &e : trash::list())
        if (ends_with(e.originalPath, "/Folder 1/c.txt")) inTrash = true;
    check(!exists("Folder 1/c.txt") && inTrash, "move to trash");
    check(!trash::is_empty(), "trash is not empty");
    run_job(FileJob::restore(trashJob->trashed()));
    check(exists("Folder 1/c.txt"), "restore from trash");

    run_job(FileJob::trash({F("file2.txt")}));
    UndoManager::instance().undo();
    wait_ms(500);
    check(exists("file2.txt"), "undo trash");

    Ref<GFile> renamed;
    rename_file(F("file10.txt").get(), "renamed.txt", renamed, nullptr);
    UndoCommand c;
    c.type = UndoCommand::Rename;
    c.pairs.emplace_back(file_uri(F("file10.txt").get()), file_uri(renamed.get()));
    UndoManager::instance().push(c);
    check(exists("renamed.txt"), "rename");
    UndoManager::instance().undo();
    check(exists("file10.txt") && !exists("renamed.txt"), "undo rename");

    // Renaming several items: the names every option gives, what can't be done, swaps and undo.
    {
        std::vector<BatchEntry> es = {{"IMG_0001.JPG", "d", false, 1700000000}, {"notes.tar.gz", "d", false, 0}, {"Folder.v2", "d", true, 0}};
        using V = std::vector<std::string>;
        auto names = [&](const BatchOptions &o) { return batch_names(es, o).names; };
        BatchOptions o;
        bool keep = names(o) == V{"IMG_0001.JPG", "notes.tar.gz", "Folder.v2"} && batch_names(es, o).changed(es) == 0;
        o.nameTemplate = "Photo #";
        bool hash = names(o) == V{"Photo 1.JPG", "Photo 2.tar.gz", "Photo 3"};
        o.nameTemplate = "New name";
        bool plain = names(o) == V{"New name 1.JPG", "New name 2.tar.gz", "New name 3"};
        o.nameTemplate = "[N]_[C]";
        o.start = 8, o.step = 2, o.digits = 3;
        bool counter = names(o) == V{"IMG_0001_008.JPG", "notes_010.tar.gz", "Folder.v2_012"};
        o = BatchOptions();
        o.nameTemplate = "###-[n] ([e])";   // typed in lower case too
        bool parts = names(o) == V{"001-IMG_0001 (JPG).JPG", "002-notes (tar.gz).tar.gz", "003-Folder.v2 ()"};
        o = BatchOptions();
        o.nameTemplate = "[D] [N]";
        GDateTime *dt = g_date_time_new_from_unix_local(1700000000);
        std::string day = take(g_date_time_format(dt, "%Y-%m-%d"));
        g_date_time_unref(dt);
        bool date = names(o)[0] == day + " IMG_0001.JPG";
        check(keep && hash && plain && counter && parts && date,
              printf_str("batch rename: template (kept %d, # %d, plain %d, counter %d, parts %d, date %d)", keep, hash, plain, counter, parts, date));
        o = BatchOptions();
        o.find = "img", o.replace = "pic", o.ignoreCase = true;
        bool find = names(o)[0] == "pic_0001.JPG";
        o.ignoreCase = false;
        bool findCase = names(o)[0] == "IMG_0001.JPG";
        o = BatchOptions();
        o.find = "(\\w+)_(\\d+)", o.replace = "\\2-\\1", o.regex = true;
        bool regex = names(o)[0] == "0001-IMG.JPG";
        o.find = "(";
        bool badRegex = !batch_names(es, o).error.empty() && !batch_names(es, o).ok();
        o = BatchOptions();
        o.removeCount = 4;
        bool remove = names(o) == V{"0001.JPG", "s.tar.gz", "er.v2"};
        o.removeFromEnd = true;
        o.removeAt = 1;
        bool removeEnd = names(o)[0] == "IMG1.JPG";
        o = BatchOptions();
        o.insert = "x-";
        bool insert = names(o)[0] == "x-IMG_0001.JPG";
        o.insert = "-x", o.insertFromEnd = true;
        bool insertEnd = names(o)[0] == "IMG_0001-x.JPG";
        o.insertFromEnd = false, o.insertAt = 3;
        bool insertAt = names(o)[0] == "IMG-x_0001.JPG";
        o = BatchOptions();
        o.letterCase = BatchCase::Lower, o.casePart = BatchPart::Both;
        bool lower = names(o)[0] == "img_0001.jpg";
        o.letterCase = BatchCase::Upper, o.casePart = BatchPart::Name;
        bool upper = names(o)[1] == "NOTES.tar.gz";
        o.letterCase = BatchCase::Title;
        es.push_back({"my summer trip.txt", "d", false, 0});
        bool title = names(o)[3] == "My Summer Trip.txt";
        es.pop_back();
        check(find && findCase && regex && badRegex && remove && removeEnd && insert && insertEnd && insertAt && lower && upper && title,
              printf_str("batch rename: find %d/%d, regex %d/%d, remove %d/%d, insert %d/%d/%d, case %d/%d/%d", find, findCase, regex, badRegex,
                         remove, removeEnd, insert, insertEnd, insertAt, lower, upper, title));

        std::vector<BatchEntry> two = {{"a.txt", "d", false, 0}, {"b.txt", "d", false, 0}};
        o = BatchOptions();
        o.find = "a", o.replace = "b";
        BatchResult dup = batch_names(two, o);
        bool duplicate = dup.problems[0] == BatchProblem::Duplicate && dup.problems[1] == BatchProblem::Duplicate && !dup.ok();
        o.replace = "c";
        bool taken = batch_names(two, o, {{"d", "c.txt"}}).problems[0] == BatchProblem::Exists
                     && batch_names(two, o, {{"elsewhere", "c.txt"}}).ok();
        o = BatchOptions();
        o.insert = "/";
        bool slash = batch_names(two, o).problems[0] == BatchProblem::Slash;
        std::vector<BatchEntry> bare = {{"abc", "d", false, 0}};
        o = BatchOptions();
        o.removeCount = 10;
        bool empty = batch_names(bare, o).problems[0] == BatchProblem::Empty;
        check(duplicate && taken && slash && empty, printf_str("batch rename: clashes are found (same %d, exists %d, slash %d, empty %d)", duplicate, taken, slash, empty));

        // a.txt <-> b.txt, and a chain c -> d -> e, on disk; then undone in one step.
        write("batch/one.txt", "one");
        write("batch/two.txt", "two");
        write("batch/c", "c");
        write("batch/d", "d");
        auto text = [](const std::string &rel) {
            char *t = nullptr;
            g_file_get_contents((g_root + "/files/" + rel).c_str(), &t, nullptr, nullptr);
            return t ? take(t) : std::string("?");
        };
        std::string dir = file_uri(F("batch").get());
        std::vector<BatchEntry> onDisk = {{"one.txt", dir, false, 0}, {"two.txt", dir, false, 0}, {"c", dir, false, 0}, {"d", dir, false, 0}};
        std::vector<Ref<GFile>> refs = {F("batch/one.txt"), F("batch/two.txt"), F("batch/c"), F("batch/d")};
        std::vector<GFile *> files;
        for (auto &r : refs) files.push_back(r.get());
        UndoCommand cmd;
        cmd.type = UndoCommand::Rename;
        auto errors = batch_rename(files, onDisk, {"two.txt", "one.txt", "d", "e"}, cmd.pairs);
        bool swapped = errors.empty() && text("batch/one.txt") == "two" && text("batch/two.txt") == "one" && text("batch/d") == "c"
                       && text("batch/e") == "d" && !exists("batch/c");
        UndoManager::instance().push(cmd);
        UndoManager::instance().undo();
        bool undone = text("batch/one.txt") == "one" && text("batch/two.txt") == "two" && text("batch/c") == "c" && text("batch/d") == "d"
                      && !exists("batch/e");
        GDir *left = g_dir_open((g_root + "/files/batch").c_str(), 0, nullptr);
        int count = 0;
        while (left && g_dir_read_name(left)) count++;
        if (left) g_dir_close(left);
        check(swapped && undone && count == 4, printf_str("batch rename: swaps and chains work and undo (done %d, undone %d, %d files)", swapped, undone, count));
        for (const char *n : {"one.txt", "two.txt", "c", "d"}) g_unlink((g_root + "/files/batch/" + n).c_str());
        g_rmdir((g_root + "/files/batch").c_str());   // the tests after this count what is in the folder
    }

    run_job(FileJob::remove({F("a copy.txt")}));
    check(!exists("a copy.txt"), "delete permanently");

    // Deleting an item in the Trash view removes its .trashinfo too.
    write("doomed.txt", "x");
    auto doomed = FileJob::trash({F("doomed.txt")});
    run_job(doomed);
    std::string doomedInfo = doomed->trashed().empty() ? std::string() : doomed->trashed()[0].infoPath;
    if (!doomed->trashed().empty())
        run_job(FileJob::remove({Ref<GFile>(g_file_new_for_path(doomed->trashed()[0].trashedPath.c_str()))}));
    check(!doomedInfo.empty() && !g_file_test(doomedInfo.c_str(), G_FILE_TEST_EXISTS), "delete from the trash removes its info file");

    run_job(FileJob::emptyTrash());
    check(trash::is_empty(), "empty trash");

    // Search: names and content.
    SearchQuery q;
    q.rootUri = file_uri(F("").get());
    q.text = "c.txt";
    int found = 0;
    bool searchDone = false;
    auto job = SearchJob::start(q, [&](std::vector<std::pair<Ref<GFile>, Ref<GFileInfo>>> &&r) { found += (int)r.size(); },
                                [&] { searchDone = true; });
    while (!searchDone) g_main_context_iteration(nullptr, TRUE);
    check(found == 1, "search by name");
    q.text = "needle";
    q.content = true;
    found = 0;
    searchDone = false;
    job = SearchJob::start(q, [&](std::vector<std::pair<Ref<GFile>, Ref<GFileInfo>>> &&r) { found += (int)r.size(); },
                           [&] { searchDone = true; });
    while (!searchDone) g_main_context_iteration(nullptr, TRUE);
    check(found == 2, printf_str("search by content (%d)", found));
    SearchQuery back;
    check(SearchQuery::fromUri(q.toUri(), back) && back.text == "needle" && back.content, "search URI round trip");

    // Disk usage: sizes add up, a hard link counts once, a folder lists its biggest files.
    write("du/a/big.bin", std::string(300000, 'x'));
    write("du/a/small.txt", "hello");
    write("du/b/mid.bin", std::string(100000, 'y'));
    link((g_root + "/files/du/a/big.bin").c_str(), (g_root + "/files/du/a/big-link.bin").c_str());
    {
        du::Scanner sc;
        du::Options o;
        o.apparentSize = true;
        o.filesPerFolder = 1;
        auto tree = sc.run(g_root + "/files/du", o);
        const du::Node *a = tree && !tree->children.empty() ? tree->children[0].get() : nullptr;
        check(tree && tree->files == 3 && tree->folders == 2 && tree->size == 400005,
              printf_str("disk usage adds up and counts a hard link once (%llu bytes)", tree ? (unsigned long long)tree->size : 0ull));
        check(a && a->name == "a" && a->children.size() == 2 && a->children[0]->size == 300000 && a->children[1]->rest()
                  && a->children[1]->files == 1,
              "disk usage lists the biggest files first and sums the rest");
        du::Totals t = du::totals(g_root + "/files/du", true, 1);
        check(tree && t.files == 3 && t.folders == 2 && t.size == tree->size, "folder totals match the tree");
    }
    trash::delete_recursive(F("du").get(), nullptr, nullptr);

    // Archives: listed like folders, extracted without writing outside the target.
    {
        std::string dir = g_root + "/arch";
        g_mkdir_with_parents(dir.c_str(), 0755);
        for (const char *fmt : {"zip", "tar.gz", "7z", "iso"}) {
            std::string path = dir + "/test." + fmt;
            make_archive(path, fmt);
            std::string err;
            auto index = archive::load(path, &err);
            const auto *top = index ? index->children("") : nullptr;
            bool ok = top && has_entry(top, "docs") && has_entry(top, "top.bin") && !has_entry(top, "evil.txt")
                   && has_entry(index->children("docs"), "readme.txt") && has_entry(index->children("docs/sub"), "deep.txt");
            check(ok, printf_str("archive lists like a folder (%s)%s", fmt, err.empty() ? "" : (": " + err).c_str()));
        }
        std::string zip = dir + "/test.zip", out = dir + "/out";
        g_mkdir_with_parents(out.c_str(), 0755);
        std::string err;
        bool ok = archive::extract(zip, {"docs"}, out, nullptr, &err);
        char *text = nullptr;
        g_file_get_contents((out + "/docs/readme.txt").c_str(), &text, nullptr, nullptr);
        check(ok && text && std::string(text) == "hello archive" && g_file_test((out + "/docs/sub/deep.txt").c_str(), G_FILE_TEST_EXISTS),
              "extract a folder from an archive" + (err.empty() ? std::string() : ": " + err));
        g_free(text);
        archive::extract(zip, {""}, out + "/all", nullptr, nullptr);
        check(!g_file_test((dir + "/evil.txt").c_str(), G_FILE_TEST_EXISTS) && !g_file_test((out + "/evil.txt").c_str(), G_FILE_TEST_EXISTS)
                  && g_file_test((out + "/all/top.bin").c_str(), G_FILE_TEST_EXISTS),
              "extracting never writes outside the target folder");
        check(archive::resolve_path(zip + "/docs/sub") == archive::make_uri(zip, "docs/sub") && archive::resolve_path(out).empty(),
              "a typed path into an archive resolves");
        std::string dest = dir + "/copied";
        g_mkdir_with_parents(dest.c_str(), 0755);
        Ref<GFile> destDir(g_file_new_for_path(dest.c_str()));
        run_job(FileJob::copy({Ref<GFile>(g_file_new_for_uri(archive::make_uri(zip, "docs/readme.txt").c_str())),
                               Ref<GFile>(g_file_new_for_uri(archive::make_uri(zip, "docs/sub").c_str()))},
                              destDir.get()));
        check(g_file_test((dest + "/readme.txt").c_str(), G_FILE_TEST_IS_REGULAR) && g_file_test((dest + "/sub/deep.txt").c_str(), G_FILE_TEST_IS_REGULAR),
              "copy files and folders out of an archive");
        GDir *d = g_dir_open(dest.c_str(), 0, nullptr);
        bool leftover = false;
        while (const char *n = d ? g_dir_read_name(d) : nullptr)
            if (starts_with(n, ".beluga-extract-")) leftover = true;
        if (d) g_dir_close(d);
        check(!leftover, "no temporary folder left after copying out");
    }

    // The name index: answers searches, picks up new files, never shows deleted ones.
    {
        SearchQuery sq;
        auto search = [&sq](const std::string &text) {
            sq.rootUri = file_uri(F("").get());
            sq.text = text;
            int n = 0;
            bool done = false;
            auto job = SearchJob::start(sq, [&](std::vector<std::pair<Ref<GFile>, Ref<GFileInfo>>> &&r) { n += (int)r.size(); }, [&] { done = true; });
            while (!done) g_main_context_iteration(nullptr, TRUE);
            return n;
        };
        fileindex::start(g_root + "/files");
        gint64 until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
        while (!fileindex::ready() && g_get_monotonic_time() < until) g_usleep(10000);
        write("Folder 1/.secret/x-hidden-entry.txt", "x");
        int hiddenOff = search("x-hidden-entry");
        sq.includeHidden = true;
        int hiddenOn = search("x-hidden-entry");
        sq.includeHidden = false;
        check(fileindex::ready() && fileindex::covers(g_root + "/files") && fileindex::covers(g_root + "/files/Folder 1/.secret")
                  && hiddenOff == 0 && hiddenOn == 1,
              printf_str("the name index covers hidden folders, and shows them only when asked (%d, %d)", hiddenOff, hiddenOn));
        write("Folder 2/indexed-new-file.txt", "new");
        int found = search("indexed-new");
        g_unlink((g_root + "/files/Folder 2/indexed-new-file.txt").c_str());
        auto stale = fileindex::query(g_root + "/files", [](const char *, const char *f, bool) { return strstr(f, "indexed-new") != nullptr; });
        int after = search("indexed-new");
        check(found == 1 && after == 0, printf_str("indexed search finds new files and drops deleted ones (%d, then %d; %zu in the index before refreshing)",
                                                   found, after, stale.size()));
        trash::delete_recursive(F("Folder 1/.secret").get(), nullptr, nullptr);
    }

    // Remembered disk usage: current until the folder changes; a scan answers for its subfolders.
    {
        std::string folder = g_root + "/files/Folder 1";
        struct stat st;
        lstat(folder.c_str(), &st);
        du::remember_total(folder, true, {12345, 3, 0, g_get_real_time() / G_USEC_PER_SEC, (gint64)st.st_mtim.tv_sec, (gint64)st.st_mtim.tv_nsec});
        du::CachedTotal c;
        bool fresh = du::cached_total(folder, true, c) && c.size == 12345 && du::is_fresh(folder, c);
        g_usleep(20000);
        write("Folder 1/touch.txt", "t");
        bool stale = !du::is_fresh(folder, c);
        g_unlink((folder + "/touch.txt").c_str());
        check(fresh && stale, "remembered folder sizes stay current until the folder changes");
        du::Scanner sc;
        du::Options o;
        std::shared_ptr<du::Node> tree = sc.run(g_root + "/files", o);
        if (tree) du::remember_tree(tree, o, g_get_real_time() / G_USEC_PER_SEC);
        du::CachedTree ct;
        bool sub = du::cached_tree(folder, o, ct) && ct.node && ct.node->name == "Folder 1";
        du::CachedTotal fromTree;
        check(sub && du::cached_total(folder, true, fromTree) && fromTree.size == ct.node->size,
              "a remembered scan answers for its subfolders");
    }

    check(collate_key("file2", 0) < collate_key("file10", 0), "natural sorting");
    check(filter_match("*.txt", "notes.TXT") && filter_match("ote", "Notes") && !filter_match("*.md", "a.txt"), "filter patterns");
    check(unique_name(F("").get(), "a.txt") == "a (1).txt", "unique names");
    check(format_permissions(040755, 0) == "drwxr-xr-x" && format_permissions(0100644, 1) == "0644", "permission formats");

    Places &pl = Places::instance();
    size_t n = pl.list().size();
    pl.add({"Test", file_uri(F("").get()), "folder", false});
    check(pl.list().size() == n + 1 && pl.bestMatch(file_uri(F("Folder 1").get())) == (int)n, "places add and match");
    pl.remove((int)n);
}

} // namespace

// Renders a widget (normally a window) to a PNG file. The paintable is empty until the
// widget has been drawn since its last change; offscreen backends draw rarely, so ask
// for frames until one arrives.
bool save_widget_png(GtkWidget *w, const std::string &path, int retries)
{
    int width = gtk_widget_get_width(w), height = gtk_widget_get_height(w);
    if (width <= 0 || height <= 0) return false;
    GskRenderNode *node = nullptr;
    for (int tries = 0; tries <= retries && !node; ++tries) {
        GdkPaintable *p = gtk_widget_paintable_new(w);
        GtkSnapshot *s = gtk_snapshot_new();
        gdk_paintable_snapshot(p, s, width, height);
        node = gtk_snapshot_free_to_node(s);
        g_object_unref(p);
        if (!node) {
            gtk_widget_queue_draw(w);
            wait_ms(100);
        }
    }
    if (!node) return false;
    // A private Cairo renderer works on every backend, including offscreen Broadway.
    GskRenderer *r = gsk_cairo_renderer_new();
    gsk_renderer_realize_for_display(r, gtk_widget_get_display(w), nullptr);
    graphene_rect_t bounds = GRAPHENE_RECT_INIT(0, 0, (float)width, (float)height);
    GdkTexture *t = gsk_renderer_render_texture(r, node, &bounds);
    gsk_renderer_unrealize(r);
    g_object_unref(r);
    gsk_render_node_unref(node);
    bool ok = gdk_texture_save_to_png(t, path.c_str());
    g_object_unref(t);
    return ok;
}

namespace {

bool shoot(GtkWidget *w, const std::string &name)
{
    if (g_shots.empty()) return true;
    std::string path = g_shots + "/" + name + ".png";
    bool ok = save_widget_png(w, path, 40);
    std::cout << (ok ? "SHOT " : "FAIL shot ") << path << std::endl;
    if (!ok) g_failures++;
    return ok;
}

void gui_tests(GtkApplication *app)
{
    App::instance().selftest = true;
    App::instance().init(app);
    // A picture for previews.
    GdkPixbuf *pb = gdk_pixbuf_new(GDK_COLORSPACE_RGB, FALSE, 8, 320, 200);
    gdk_pixbuf_fill(pb, 0x3c8fd0ff);
    gdk_pixbuf_save(pb, (g_root + "/files/picture.png").c_str(), "png", nullptr, nullptr);
    gdk_pixbuf_save(pb, (g_root + "/files/Folder 2/inside.png").c_str(), "png", nullptr, nullptr);
    g_object_unref(pb);
    for (int i = 0; i < 30; ++i) write(printf_str("many/item %02d.txt", i), "x");

    MainWindow *w = App::instance().newWindow({file_uri(F("").get())}, false);
    gtk_window_set_default_size(w->window(), 1100, 700);
    wait_ms(1500);
    View *v = w->activeView();
    check(v && v->location() == file_uri(F("").get()), "window shows the folder");
    int files = 0, folders = 0;
    guint64 size = 0;
    if (v) v->countItems(files, folders, size);
    check(folders == 3 && files >= 4, printf_str("view lists items (%d folders, %d files)", folders, files));
    check(v && !v->findItem(file_uri(F(".hidden").get())), "hidden files are hidden");
    v->setHiddenShown(true);
    wait_ms(200);
    check(v->findItem(file_uri(F(".hidden").get())) != nullptr, "show hidden files");
    v->setHiddenShown(false);

    {
        // Each view mode keeps its own zoom level, also in the folder's stored view.
        v->setViewMode(ModeIcons);
        v->setZoomLevel(10);
        v->setViewMode(ModeCompact);
        int compactDefault = v->zoomLevel();
        v->setZoomLevel(3);
        v->setViewMode(ModeIcons);
        int icons = v->zoomLevel();
        v->setViewMode(ModeCompact);
        int compact = v->zoomLevel();
        ViewProps stored = load_view_props(v->location());
        int storedIcons = stored.zoomOfMode(ModeIcons), storedCompact = stored.zoomOfMode(ModeCompact);
        v->resetZoom();
        v->setViewMode(ModeIcons);
        v->resetZoom();
        check(icons == 10 && compact == 3 && compactDefault != 10 && storedIcons == 10 && storedCompact == 3,
              printf_str("zoom level per view mode (icons %d, compact %d after default %d, stored %d/%d)", icons, compact,
                         compactDefault, storedIcons, storedCompact));
    }
    v->setViewMode(ModeIcons);
    wait_ms(1200);
    {
        // A folder with a picture inside shows it on its icon; one without keeps the plain icon.
        BelugaItem *with = v->findItem(file_uri(F("Folder 2").get())), *without = v->findItem(file_uri(F("Folder 1").get()));
        for (int i = 0; i < 30 && with && !item_data(with).thumb; ++i) wait_ms(100);
        check(with && without && item_data(with).thumb && !item_data(without).thumb,
              printf_str("folder icon shows previews of its files (with %d, without %d)", with && item_data(with).thumb ? 1 : 0,
                         without && item_data(without).thumb ? 1 : 0));
    }
    shoot(w->widget(), "1-icons");
    check(gtk_icon_theme_has_icon(gtk_icon_theme_get_for_display(gtk_widget_get_display(w->widget())), BELUGA_APP_ID),
          "the app icon is available without installing");
    v->setViewMode(ModeCompact);
    wait_ms(600);
    shoot(w->widget(), "2-compact");
    v->setViewMode(ModeDetails);
    wait_ms(600);
    int before = v->itemView()->allocCount;
    wait_ms(500);
    check(v->itemView()->allocCount - before < 5, printf_str("details view settles (%d allocations in 0.5 s)", v->itemView()->allocCount - before));
    shoot(w->widget(), "3-details");
    v->setGrouped(true);
    v->setSortRole("type");
    wait_ms(600);
    shoot(w->widget(), "4-details-grouped");
    v->setGrouped(false);
    v->setSortRole("text");
    v->setViewMode(ModeIcons);

    w->activeContainer()->navigate(file_uri(F("Folder 2").get()));
    w->activeView()->setViewMode(ModeColumns);
    w->activeContainer()->navigate(file_uri(F("Folder 2/deep").get()));
    wait_ms(1000);
    check(w->activeView()->location() == file_uri(F("Folder 2/deep").get()) && w->activeView()->listMode(), "columns view follows into subfolders");
    shoot(w->widget(), "8-columns");
    w->activeView()->setViewMode(ModeIcons);

    // A folder that remembers its own view keeps it; other folders keep using the default.
    {
        auto go = [w](const std::string &rel) {
            w->activeContainer()->navigate(file_uri(F(rel).get()));
            wait_ms(300);
            return w->activeView();
        };
        View *pv = go("Folder 1");
        pv->setOwnProps(true);
        pv->setViewMode(ModeDetails);
        int other = go("Folder 2")->props().viewMode;
        pv = go("Folder 1");
        check(pv->hasOwnProps() && pv->props().viewMode == ModeDetails && other == ModeIcons, "a folder remembers its own view mode");
        // It is kept in the folder's .directory file, so it goes with the folder when it is moved.
        std::string f1 = take(g_file_get_path(F("Folder 1").get())), moved = f1 + " moved";
        gchar *dirFile = nullptr;
        g_file_get_contents((f1 + "/.directory").c_str(), &dirFile, nullptr, nullptr);
        bool inFile = dirFile && strstr(dirFile, "[Beluga]");
        g_free(dirFile);
        go("Folder 2");
        bool movedKeeps = g_rename(f1.c_str(), moved.c_str()) == 0
            && load_view_props(file_uri(Ref<GFile>(g_file_new_for_path(moved.c_str())).get())).viewMode == ModeDetails;
        g_rename(moved.c_str(), f1.c_str());
        check(inFile && movedKeeps, "a folder's own view is saved in its .directory and moves with it");
        pv = go("Folder 1");
        pv->setOwnProps(false);
        check(!pv->hasOwnProps() && pv->props().viewMode == ModeIcons, "a folder goes back to the default view mode");
    }

    // The Disk Usage column: whole folders counted in the background, the biggest first when sorted by it.
    {
        settings().detailsDiskUsage = true;
        w->activeContainer()->navigate(file_uri(F("").get()));
        wait_ms(400);
        View *dv = w->activeView();
        dv->setViewMode(ModeDetails);
        dv->setSortRole("diskusage");
        dv->setSortDescending(true);
        BelugaItem *many = nullptr;
        gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
        while (g_get_monotonic_time() < until) {
            wait_ms(100);
            many = dv->findItem(file_uri(F("many").get()));
            if (many && item_usage(many) > 0) break;
        }
        wait_ms(500);   // the re-sort after the last folder
        auto shown = dv->shownRoles();
        check(std::find(shown.begin(), shown.end(), "diskusage") != shown.end() && many && item_usage(many) > 0
                  && dv->itemAt(0) == many,
              "disk usage column counts whole folders and sorts the biggest first");
        shoot(w->widget(), "11-details-disk-usage");
        dv->setSortDescending(false);
        dv->setSortRole("text");
        dv->setViewMode(ModeIcons);
        settings().detailsDiskUsage = false;
    }

    // Icons view: empty space between items and between rows, so a full folder still has background to right-click.
    {
        w->activeContainer()->navigate(file_uri(F("many").get()));
        wait_ms(700);
        ItemView *iv = w->activeView()->itemView();
        iv->scrollToTop();
        shoot(w->widget(), "03b-icons-spacing");   // also lays the view out
        wait_ms(100);
        GdkRectangle a{}, b{}, below{};
        // The folder loads and lays out asynchronously: retry for a few seconds instead of trusting one fixed wait.
        bool ok = false;
        for (int tries = 0; tries < 50; ++tries) {
            if (tries) {
                wait_ms(100);
                iv = w->activeView()->itemView();
            }
            int next = iv->step(0, 0, 1);   // the first item of the second row
            ok = iv->itemRect(0, a) && iv->itemRect(1, b) && next > 0 && iv->itemRect(next, below) && b.y == a.y;
            if (ok) break;
        }
        int gapX = ok ? b.x - (a.x + a.width) : -1, gapY = ok ? below.y - (a.y + a.height) : -1;
        bool between = ok && gapX >= 6 && gapY >= 4 && iv->itemAt(a.x + a.width + gapX / 2.0, a.y + a.height / 2.0) == -1
                       && iv->itemAt(a.x + a.width / 2.0, a.y + a.height + gapY / 2.0) == -1
                       && iv->itemAt(a.x + a.width / 2.0, a.y + a.height / 2.0) == 0;
        check(between, printf_str("icons view leaves background between items (%d px) and rows (%d px)", gapX, gapY));
    }

    w->activeContainer()->navigate(file_uri(F("").get()));
    wait_ms(600);
    v = w->activeView();

    v->setNameFilter("*.txt");
    wait_ms(200);
    v->countItems(files, folders, size);
    check(folders == 0 && files >= 2, "name filter");
    v->setNameFilter({});

    w->activeContainer()->navigate(file_uri(F("Folder 1").get()));
    wait_ms(600);
    w->activeContainer()->goUp();
    wait_ms(600);
    check(w->activeView()->location() == file_uri(F("").get()), "go up");
    w->activeContainer()->goBack();
    wait_ms(400);
    check(w->activeView()->location() == file_uri(F("Folder 1").get()), "go back");
    w->activeContainer()->goBack();
    wait_ms(400);

    settings().foldersPanel = true;
    settings().infoPanel = true;
    notify_settings_changed();
    w->activeTab()->setSplit(true, file_uri(F("many").get()));
    w->openTab(file_uri(F("Folder 2").get()), {}, false);
    wait_ms(1500);
    shoot(w->widget(), "5-split-panels-tabs");
    check(w->activeTab()->split() && w->tabCount() == 2, "split view and tabs");

    w->activeContainer()->setSearchBarVisible(true);
    SearchQuery q;
    q.rootUri = file_uri(F("").get());
    q.text = "item";
    w->activeContainer()->navigate(q.toUri());
    wait_ms(1000);
    shoot(w->widget(), "6-search");
    int sf = 0, sd = 0;
    w->activeView()->countItems(sf, sd, size);
    check(sf == 30, printf_str("search results in the view (%d)", sf));

    // Removing a place from its context menu rebuilds the list while the menu is still a child of it.
    {
        Places &pl = Places::instance();
        size_t n = pl.list().size();
        pl.add({"Menu Test", file_uri(F("Folder 1").get()), "folder", false});
        wait_ms(200);
        w->placesPanel()->runMenuAction((int)n, "remove");
        wait_ms(300);
        check(pl.list().size() == n, "remove a place from its context menu");
    }

    // Run the actions a user reaches from menus and shortcuts on a selected file, so that the
    // dialogs and panels they open are built at least once (catches crashes under ASan).
    w->activeContainer()->navigate(file_uri(F("").get()));
    wait_ms(600);
    w->activeView()->selectUris({file_uri(F("picture.png").get())});
    wait_ms(300);
    {
        GActionGroup *ag = G_ACTION_GROUP(w->window());
        const char *plain[] = {"properties", "folder-properties", "open-with", "view-properties", "remember-view", "remember-view", "selection-mode",
                               "selection-mode", "select-all", "invert-selection", "zoom-in", "zoom-out", "zoom-reset",
                               "copy", "copy-location", "show-menubar", "show-menubar", "focus-other-view",
                               "focus-other-view", "editable-location", "editable-location", "toggle-filter",
                               "toggle-filter", "reload", "duplicate", "split-to-tabs"};
        for (const char *a : plain) {
            g_action_group_activate_action(ag, a, nullptr);
            wait_ms(150);
        }
        for (const char *role : {"size", "modificationtime", "type", "text"}) {
            g_action_group_activate_action(ag, "sort-by", g_variant_new_string(role));
            wait_ms(80);
        }
        // Tabs: one fixed width; when they don't fit, all get narrower by the same amount.
        {
            while (w->tabCount() > 1) w->closeTab(w->tabCount() - 1, false);
            wait_ms(300);
            int single = 0;
            gtk_widget_measure(w->tab(0)->label(), GTK_ORIENTATION_HORIZONTAL, -1, nullptr, &single, nullptr, nullptr);
            std::string here = w->activeContainer()->uri();
            for (int i = 0; i < 4; ++i) w->openTab(here, {}, false);   // 5 tabs in a 1100 px window don't fit at 220 px
            wait_ms(600);
            // The widths the tabs ask for (an offscreen window isn't laid out again until it's drawn).
            int lo = 100000, hi = 0, sum = 0;
            for (int i = 0; i < w->tabCount(); ++i) {
                int nat = 0, tabNat = 0;
                gtk_widget_measure(w->tab(i)->label(), GTK_ORIENTATION_HORIZONTAL, -1, nullptr, &nat, nullptr, nullptr);
                gtk_widget_measure(gtk_widget_get_parent(w->tab(i)->label()), GTK_ORIENTATION_HORIZONTAL, -1, nullptr, &tabNat, nullptr, nullptr);
                lo = std::min(lo, nat);
                hi = std::max(hi, nat);
                sum += tabNat;   // with the tab's padding
            }
            int avail = w->tabsWidth_;
            wait_ms(500);
            shoot(w->widget(), "14-many-tabs");
            check(single == 220 && hi < 220 && hi - lo <= 1 && sum <= avail,
                  printf_str("tabs share the width equally (1 tab: %d px; 5 tabs: %d–%d px, %d of %d px)", single, lo, hi, sum, avail));
            while (w->tabCount() > 1) w->closeTab(w->tabCount() - 1, false);
            wait_ms(300);
        }
        // The tool bar: Dolphin's defaults plus Up and Sort; Configure Toolbars changes it.
        {
            auto has = [&](const char *action, bool menu) {
                for (GtkWidget *c = gtk_widget_get_first_child(w->toolbarWidget()); c; c = gtk_widget_get_next_sibling(c)) {
                    if (menu && GTK_IS_MENU_BUTTON(c)) {
                        const char *m = static_cast<const char *>(g_object_get_data(G_OBJECT(c), "beluga-menu"));
                        if (m && !strcmp(m, action)) return true;
                    } else if (!menu && GTK_IS_ACTIONABLE(c)) {
                        const char *a = gtk_actionable_get_action_name(GTK_ACTIONABLE(c));
                        if (a && !strcmp(a, action)) return true;
                    }
                }
                return false;
            };
            GtkWidget *loc = w->activeContainer()->locationBar()->widget();
            bool defaults = has("win.back", false) && has("win.up", false) && has("view", true) && has("sort", true) && has("main", true)
                            && has("win.split", false) && has("win.show-disk-usage", false)
                            && gtk_widget_is_ancestor(loc, w->toolbarWidget());
            settings().toolbarItems = {"back", "forward", "home", "search"};
            notify_settings_changed();
            wait_ms(200);
            bool changed = has("win.home", false) && !has("win.up", false) && !gtk_widget_is_ancestor(loc, w->toolbarWidget())
                           && gtk_widget_is_ancestor(loc, w->activeContainer()->widget()) && gtk_widget_get_visible(w->menubarWidget());
            settings().toolbarItems = Settings().toolbarItems;
            notify_settings_changed();
            wait_ms(200);
            bool back = has("win.up", false) && gtk_widget_is_ancestor(loc, w->toolbarWidget()) && !gtk_widget_get_visible(w->menubarWidget());
            check(defaults && changed && back,
                  "tool bar: Back, Forward, Up, view, location, Disk Usage, Split, Sort, Search, menu; configurable");
            g_action_group_activate_action(G_ACTION_GROUP(w->window()), "configure-toolbars", nullptr);
            wait_ms(200);
            GtkWindow *editor = nullptr;
            GList *tops = gtk_window_list_toplevels();
            for (GList *l = tops; l; l = l->next) {
                const char *t = gtk_window_get_title(GTK_WINDOW(l->data));
                if (t && !strcmp(t, _("Configure Toolbars"))) editor = GTK_WINDOW(l->data);
            }
            g_list_free(tops);
            if (editor) {
                shoot(GTK_WIDGET(editor), "15-configure-toolbars");
                gtk_window_destroy(editor);
            }
            check(editor != nullptr, "Configure Toolbars window");
        }
        // Switching tabs: the tool bar shows the location bar of the tab switched to, not of the one left. In a hidden
        // window of its own: moving the bars between tabs makes GTK's Broadway server abort now and then
        // (decode_nodes: assertion failed), and nothing here needs drawing.
        {
            MainWindow *tw = App::instance().newWindow({file_uri(F("Folder 1").get())}, false);
            gtk_widget_set_visible(GTK_WIDGET(tw->window()), FALSE);
            wait_ms(300);
            auto bar = [tw] { return tw->activeContainer()->locationBar()->widget(); };
            // New Tab shows the folder of the current tab only when that is asked for; else the start location.
            settings().newTabShowsCurrentFolder = true;
            check(tw->newTabUri() == file_uri(F("Folder 1").get()), "New Tab can show the current folder");
            settings().newTabShowsCurrentFolder = false;
            g_action_group_activate_action(G_ACTION_GROUP(tw->window()), "new-tab", nullptr);
            wait_ms(200);
            check(tw->activeContainer()->uri() == settings().homeUrl, "New Tab shows the start location (Home)");
            tw->activeContainer()->navigate(file_uri(F("Folder 2").get()));
            wait_ms(300);
            GtkWidget *second = bar();
            g_action_group_activate_action(G_ACTION_GROUP(tw->window()), "next-tab", nullptr);   // wraps to the first
            wait_ms(200);
            GtkWidget *first = bar();
            bool firstShown = first != second && gtk_widget_is_ancestor(first, tw->toolbarWidget())
                              && !gtk_widget_is_ancestor(second, tw->toolbarWidget());
            g_action_group_activate_action(G_ACTION_GROUP(tw->window()), "next-tab", nullptr);
            wait_ms(200);
            bool secondShown = gtk_widget_is_ancestor(second, tw->toolbarWidget()) && !gtk_widget_is_ancestor(first, tw->toolbarWidget())
                               && tw->activeContainer()->uri() == file_uri(F("Folder 2").get());
            gtk_window_close(tw->window());
            wait_ms(300);
            check(firstShown && secondShown, "switching tabs shows the location bar of the tab switched to");
        }
        // Add Network Location: a pasted address fills the fields; the fields make the address again.
        {
            NetLocation got;
            std::string gotName;
            add_network_location_dialog(w->widget(), [&](const NetLocation &n, const std::string &name) { got = n; gotName = name; });
            wait_ms(200);
            GtkWindow *dlg = nullptr;
            GList *tops = gtk_window_list_toplevels();
            for (GList *l = tops; l; l = l->next) {
                const char *t = gtk_window_get_title(GTK_WINDOW(l->data));
                if (t && !strcmp(t, _("Add Network Location"))) dlg = GTK_WINDOW(l->data);
            }
            g_list_free(tops);
            GtkWidget *address = nullptr, *host = nullptr, *ok = nullptr;
            std::vector<GtkWidget *> drops;
            std::function<void(GtkWidget *)> walk = [&](GtkWidget *x) {
                if (GTK_IS_ENTRY(x)) {
                    const char *ph = gtk_entry_get_placeholder_text(GTK_ENTRY(x));
                    if (ph && starts_with(ph, "sftp://")) address = x;
                    if (ph && !strcmp(ph, "example.com")) host = x;
                }
                if (GTK_IS_BUTTON(x) && gtk_widget_has_css_class(x, "suggested-action")) ok = x;
                if (GTK_IS_DROP_DOWN(x)) drops.push_back(x);
                for (GtkWidget *ch = gtk_widget_get_first_child(x); ch; ch = gtk_widget_get_next_sibling(ch)) walk(ch);
            };
            if (dlg) walk(GTK_WIDGET(dlg));
            const std::string want = "sftp://me@example.com:2222/srv/data";
            bool filled = false;
            if (dlg && address && host && ok) {
                gtk_editable_set_text(GTK_EDITABLE(address), want.c_str());
                wait_ms(100);
                filled = std::string(gtk_editable_get_text(GTK_EDITABLE(host))) == "example.com";
                shoot(GTK_WIDGET(dlg), "17-network-location");
                if (drops.size() == 2) {
                    // SFTP offers Normal, Ask for password, Key file.
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(drops[1]), 0);
                    wait_ms(100);
                    shoot(GTK_WIDGET(dlg), "17-network-location-password");
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(drops[1]), 2);
                    wait_ms(100);
                    shoot(GTK_WIDGET(dlg), "17-network-location-key");
                    gtk_drop_down_set_selected(GTK_DROP_DOWN(drops[1]), 1);
                    wait_ms(100);
                }
                g_signal_emit_by_name(ok, "clicked");
                wait_ms(200);
            } else if (dlg) {
                gtk_window_destroy(dlg);
            }
            check(filled && net_location_uri(got) == want && got.logon == Logon::Ask && gotName == "example.com",
                  "Add Network Location: an address fills the fields and comes back (" + net_location_uri(got) + ")");
            // Key files go into an ssh Host alias; adding it again replaces the block.
            std::string cfg = g_root + "/ssh_config";
            g_file_set_contents(cfg.c_str(), "Host other\n    User x\n", -1, nullptr);
            NetLocation k;
            k.host = "example.com";
            k.user = "me";
            k.port = 2222;
            k.keyFile = "/home/me/.ssh/id_test";
            k.logon = Logon::KeyFile;
            bool w1 = write_ssh_alias(cfg, k, nullptr), w2 = write_ssh_alias(cfg, k, nullptr);
            gchar *txt = nullptr;
            g_file_get_contents(cfg.c_str(), &txt, nullptr, nullptr);
            std::string t = txt ? txt : "";
            g_free(txt);
            size_t first = t.find("Host beluga-me-example.com");
            check(w1 && w2 && starts_with(t, "Host other\n") && first != std::string::npos
                      && t.find("Host beluga-me-example.com", first + 1) == std::string::npos
                      && t.find("    IdentityFile \"/home/me/.ssh/id_test\"\n") != std::string::npos
                      && t.find("    Port 2222\n") != std::string::npos
                      && net_location_alias_uri(k) == "sftp://beluga-me-example.com/",
                  "Key file logon: one Host alias in the ssh config, kept on a second add");
            // Remote addresses show as addresses, not as gvfs's FUSE folder.
            check(display_location("ftp://a@192.168.1.124:2121/pub") == "ftp://a@192.168.1.124:2121/pub",
                  "a remote location shows its address (" + display_location("ftp://a@192.168.1.124:2121/pub") + ")");
            // Network lists the servers in Places, read only.
            Place rp;
            rp.uri = "sftp://beluga-selftest.invalid/";
            rp.label = "Selftest server";
            rp.icon = "folder-remote";
            Places::instance().add(rp);
            View *nv = w->activeView();
            w->activeContainer()->navigate("network:///");
            wait_ms(800);
            bool listed = nv->findItem(rp.uri) != nullptr;
            if (listed) nv->selectUris({rp.uri});
            wait_ms(100);
            GAction *del = g_action_map_lookup_action(G_ACTION_MAP(w->window()), "delete");
            GAction *ren = g_action_map_lookup_action(G_ACTION_MAP(w->window()), "rename");
            bool locked = del && !g_action_get_enabled(del);
            // Rename opens the Places entry dialog; the new name shows in Network at once.
            bool renamed = false;
            if (ren && g_action_get_enabled(ren)) {
                g_action_activate(ren, nullptr);
                wait_ms(200);
                GtkWindow *ed = nullptr;
                GList *tl = gtk_window_list_toplevels();
                for (GList *l = tl; l; l = l->next) {
                    const char *t = gtk_window_get_title(GTK_WINDOW(l->data));
                    if (t && !strcmp(t, _("Edit Places Entry"))) ed = GTK_WINDOW(l->data);
                }
                g_list_free(tl);
                GtkWidget *first = nullptr, *save = nullptr;
                std::function<void(GtkWidget *)> find = [&](GtkWidget *x) {
                    if (GTK_IS_ENTRY(x) && !first) first = x;
                    if (GTK_IS_BUTTON(x) && gtk_widget_has_css_class(x, "suggested-action")) save = x;
                    for (GtkWidget *ch = gtk_widget_get_first_child(x); ch; ch = gtk_widget_get_next_sibling(ch)) find(ch);
                };
                if (ed) find(GTK_WIDGET(ed));
                if (first && save) {
                    gtk_editable_set_text(GTK_EDITABLE(first), "Renamed server");
                    g_signal_emit_by_name(save, "clicked");
                    wait_ms(800);
                    int i = Places::instance().indexOf(rp.uri);
                    BelugaItem *ni = nv->findItem(rp.uri);
                    renamed = i >= 0 && Places::instance().list()[i].label == "Renamed server" && ni && item_data(ni).name == "Renamed server";
                    if (ni) nv->selectUris({rp.uri});
                    wait_ms(100);
                } else if (ed) {
                    gtk_window_destroy(ed);
                }
            }
            GAction *rm = g_action_map_lookup_action(G_ACTION_MAP(w->window()), "remove-network-place");
            bool canRemove = rm && g_action_get_enabled(rm);
            if (canRemove) g_action_activate(rm, nullptr);
            wait_ms(800);
            bool removed = Places::instance().indexOf(rp.uri) < 0 && !nv->findItem(rp.uri);
            if (Places::instance().indexOf(rp.uri) >= 0) Places::instance().remove(Places::instance().indexOf(rp.uri));
            check(listed && locked && renamed && canRemove && removed,
                  "Network lists servers from Places: no Delete, Rename and Remove update it at once");
            w->activeContainer()->navigate(file_uri(F("").get()));
            wait_ms(300);
        }
        // Vim mode: motions, the three visual modes, counts, sequences with a timeout, the command line.
        {
            settings().vimMode = true;
            notify_settings_changed();
            VimMode *vim = w->vim();
            ViewContainer *vc = w->activeContainer();
            std::string before = vc->uri();
            vc->navigate(file_uri(F("many").get()));
            wait_ms(700);
            ItemView *iv = w->activeView()->itemView();
            auto selected = [&] { return (int)w->activeView()->selectedItems().size(); };
            vim->feed("gg");
            vim->feed("3l");
            bool count = iv->currentPosition() == 3;
            int perRow = iv->step(0, 0, 1);   // the first item of the second row
            vim->feed("gg<C-v>lj");
            bool block = selected() == 4 && !strcmp(vim->modeName(), "V-BLOCK");
            vim->feed("<Esc>ggVll");
            bool line = selected() == 3 && !strcmp(vim->modeName(), "V-LINE");
            vim->feed("<Esc>ggvlj");
            bool snake = selected() == 3 && !strcmp(vim->modeName(), "VISUAL");
            vim->feed("<Esc>");
            vim->feed("d");   // d alone (the wait ran out): cut
            bool cut = !App::instance().cutUris().empty();
            vim->feed("<Esc>");
            std::string err = vim->command("mkdir vim-made");
            wait_ms(300);
            bool made = err.empty() && g_file_test((g_root + "/files/many/vim-made").c_str(), G_FILE_TEST_IS_DIR);
            g_rmdir((g_root + "/files/many/vim-made").c_str());
            bool unknown = !vim->command("frobnicate").empty();
            vim->command("e " + g_root + "/files");
            wait_ms(500);
            bool cd = vc->uri() == file_uri(F("").get());
            App::instance().clearClipboardAfterMove();
            settings().vimMode = false;
            notify_settings_changed();
            vc->navigate(before);
            wait_ms(300);
            check(count && block && line && snake && cut && made && unknown && cd && perRow > 1,
                  printf_str("Vim mode (count %d, block %d, line %d, visual %d, cut %d, :mkdir %d, error %d, :e %d)", count, block,
                             line, snake, cut, made, unknown, cd));
        }
        // Context menus fit a 1080p screen (with a bar) without scrolling: the longest ones, for a file and a folder.
        bool scrolls = false;
        std::vector<std::string> menuTexts;   // the entries of the menu opened last
        auto menuHeight = [&](const char *name, const char *shot) {
            menuTexts.clear();
            w->activeView()->selectUris({file_uri(F(name).get())});
            wait_ms(200);
            w->showContextMenu(w->activeContainer(), 0, 40, 40);
            wait_ms(400);
            int nat = 0;
            for (GtkWidget *c = gtk_widget_get_first_child(w->activeView()->itemView()->widget()); c; c = gtk_widget_get_next_sibling(c))
                if (GTK_IS_POPOVER_MENU(c) && gtk_widget_get_visible(c)) {
                    gtk_widget_measure(c, GTK_ORIENTATION_VERTICAL, -1, nullptr, &nat, nullptr, nullptr);
                    // Rows that are cut off show as a scroll range larger than the visible page.
                    std::function<void(GtkWidget *)> walk = [&](GtkWidget *x) {
                        if (!strcmp(G_OBJECT_TYPE_NAME(x), "GtkModelButton")) {
                            char *text = nullptr;
                            g_object_get(x, "text", &text, nullptr);
                            if (text) menuTexts.push_back(text);
                            g_free(text);
                        }
                        if (GTK_IS_SCROLLED_WINDOW(x) && gtk_widget_get_mapped(x)) {
                            GtkAdjustment *a = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(x));
                            if (gtk_adjustment_get_upper(a) > gtk_adjustment_get_page_size(a) + 0.5) scrolls = true;
                        }
                        for (GtkWidget *k = gtk_widget_get_first_child(x); k; k = gtk_widget_get_next_sibling(k)) walk(k);
                    };
                    walk(c);
                    shoot(c, shot);
                    gtk_popover_popdown(GTK_POPOVER(c));
                }
            wait_ms(150);
            return nat;
        };
        int fileMenu = menuHeight("picture.png", "13-menu-file"), folderMenu = menuHeight("Folder 1", "13-menu-folder");
        check(fileMenu > 0 && folderMenu > 0 && fileMenu <= 600 && folderMenu <= 600 && !scrolls,
              printf_str("context menus fit without scrolling (file %d px, folder %d px)", fileMenu, folderMenu));
        {
            // Entries can be taken out of the menu (Configure Beluga › Context Menu), and come back.
            auto has = [&](const char *text) { return std::find(menuTexts.begin(), menuTexts.end(), text) != menuTexts.end(); };
            bool before = has(_("Cut")) && has(_("Properties"));
            settings().ctxHidden = {"cut", "properties"};
            menuHeight("picture.png", "13-menu-file-hidden");
            bool gone = !has(_("Cut")) && !has(_("Properties")) && has(_("Copy"));
            settings().ctxHidden.clear();
            check(before && gone, printf_str("context menu entries can be hidden (before %d, gone %d)", before, gone));
            // An own action for the empty area of a folder gets the folder in place of the files.
            CustomAction a;
            a.name = "Here";
            a.command = "script %F %u";
            bool none = !action_applies(a, {});
            a.forBackground = true;
            std::string cmd = expand_action_command(a, {}, "/tmp/some dir");
            check(none && action_applies(a, {}) && cmd == "script '/tmp/some dir' 'file:///tmp/some%20dir'",
                  printf_str("own action on the empty area gets the folder (%s)", cmd.c_str()));
        }
        w->activeView()->selectUris({file_uri(F("picture.png").get())});
        wait_ms(200);
        w->showContextMenu(w->activeContainer(), 0, 40, 40);
        wait_ms(400);
        w->showContextMenu(w->activeContainer(), -1, 400, 400);
        wait_ms(400);
    }
    int dialogs = 0;
    GList *tops = gtk_window_list_toplevels();
    for (GList *l = tops; l; l = l->next) {
        GtkWindow *t = GTK_WINDOW(l->data);
        if (t == w->window() || MainWindow::from(t) || !gtk_widget_get_visible(GTK_WIDGET(t))) continue;
        int minH = 0;
        gtk_widget_measure(GTK_WIDGET(t), GTK_ORIENTATION_VERTICAL, -1, &minH, nullptr, nullptr, nullptr);
        const char *title = gtk_window_get_title(t);
        std::cout << "  dialog \"" << (title ? title : "") << "\" min height " << minH << std::endl;
        check(minH <= 800, printf_str("dialog \"%s\" fits a small screen (%d px)", title ? title : "", minH));
        shoot(GTK_WIDGET(t), printf_str("9-dialog-%d", dialogs));
        dialogs++;
        gtk_window_destroy(t);
    }
    g_list_free(tops);
    wait_ms(300);
    check(dialogs >= 3, printf_str("menu actions and dialogs (%d dialogs)", dialogs));

    {
        GtkWidget *duw = show_disk_usage(w, g_root + "/files");
        gint64 until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
        while (disk_usage_busy(duw) && g_get_monotonic_time() < until) wait_ms(50);
        wait_ms(300);
        check(!disk_usage_busy(duw) && disk_usage_rows(duw) >= 4, printf_str("disk usage window (%u rows)", disk_usage_rows(duw)));
        shoot(duw, "10-disk-usage");
        gtk_window_destroy(GTK_WINDOW(duw));

        // The toolbar's Disk Usage opens it as a pane on the right, which follows the folder shown.
        g_action_group_activate_action(G_ACTION_GROUP(w->window()), "show-disk-usage", nullptr);
        GtkWidget *pane = w->diskUsagePane();
        until = g_get_monotonic_time() + 10 * G_USEC_PER_SEC;
        do wait_ms(100); while ((disk_usage_busy(pane) || disk_usage_rows(pane) == 0) && g_get_monotonic_time() < until);
        bool paneShown = w->diskUsagePaneOpen() && gtk_widget_get_mapped(pane) && disk_usage_rows(pane) >= 2;
        shoot(w->widget(), "12-disk-usage-pane");
        g_action_group_activate_action(G_ACTION_GROUP(w->window()), "show-disk-usage", nullptr);
        wait_ms(100);
        check(paneShown && !w->diskUsagePaneOpen() && !gtk_widget_get_mapped(pane),
              printf_str("disk usage pane opens and closes (%u rows)", disk_usage_rows(pane)));

        // View › Show Statusbar hides the status bar and brings back the mode it had.
        StatusBarMode before = settings().statusBar;
        g_action_group_activate_action(G_ACTION_GROUP(w->window()), "show-statusbar", nullptr);
        StatusBarMode hidden = settings().statusBar;
        g_action_group_activate_action(G_ACTION_GROUP(w->window()), "show-statusbar", nullptr);
        check(hidden == StatusBarMode::Hidden && settings().statusBar == before && before != StatusBarMode::Hidden,
              "Show Statusbar toggles the status bar");

        // Act as Administrator warns first; cancelling starts nothing.
        GList *beforeTops = gtk_window_list_toplevels();
        guint nBefore = g_list_length(beforeTops);
        g_list_free(beforeTops);
        g_action_group_activate_action(G_ACTION_GROUP(w->window()), "act-as-admin", nullptr);
        wait_ms(200);
        GList *tops = gtk_window_list_toplevels();
        GtkWindow *warning = nullptr;
        for (GList *l = tops; l; l = l->next)
            if (gtk_window_get_transient_for(GTK_WINDOW(l->data)) == GTK_WINDOW(w->window()) && gtk_widget_get_visible(GTK_WIDGET(l->data)))
                warning = GTK_WINDOW(l->data);
        guint nAfter = g_list_length(tops);
        g_list_free(tops);
        if (warning) gtk_window_destroy(warning);
        wait_ms(100);
        check(warning && nAfter == nBefore + 1, "Act as Administrator asks before it starts");
    }

    // Archives open like folders, and Up leads back out.
    {
        std::string archDir = file_uri(Ref<GFile>(g_file_new_for_path((g_root + "/arch").c_str())).get());
        std::string zip = g_root + "/arch/test.zip";
        ViewContainer *c = w->activeContainer();
        c->navigate(archDir);
        wait_ms(600);
        // Archives open in their program by default; Open in Beluga (the context menu) browses them.
        std::string zipUri = file_uri(Ref<GFile>(g_file_new_for_path(zip.c_str())).get());
        if (w->activeView()->findItem(zipUri)) {
            w->activeView()->selectUris({zipUri});
            g_action_group_activate_action(G_ACTION_GROUP(w->window()), "browse-archive", nullptr);
        }
        wait_ms(900);
        View *av = w->activeView();
        check(av->location() == archive::make_uri(zip, "") && av->findItem(archive::make_uri(zip, "docs"))
                  && av->findItem(archive::make_uri(zip, "top.bin")),
              "open an archive as a folder");
        shoot(w->widget(), "12-archive");
        c->navigate(archive::make_uri(zip, "docs"));
        wait_ms(700);
        bool inside = w->activeView()->findItem(archive::make_uri(zip, "docs/readme.txt")) != nullptr;
        c->goUp();
        wait_ms(600);
        bool atTop = w->activeView()->location() == archive::make_uri(zip, "");
        c->goUp();
        wait_ms(700);
        check(inside && atTop && w->activeView()->location() == archDir, "browse into an archive and back out");
    }

    // The file chooser for other programs: types, several files, saving, folders, and over D-Bus.
    {
        std::string filesUri = file_uri(F("").get());
        auto uri = [](const char *rel) { return file_uri(F(rel).get()); };
        ChooserResult got;
        bool done = false;
        auto run = [&](const ChooserRequest &r) {
            done = false;
            got = {};
            GtkWidget *ch = show_file_chooser(app, r, [&](const ChooserResult &res) {
                got = res;
                done = true;
            });
            wait_ms(700);
            return ch;
        };
        auto finishWait = [&] {
            gint64 until = g_get_monotonic_time() + 3 * G_USEC_PER_SEC;
            while (!done && g_get_monotonic_time() < until) wait_ms(50);
        };
        // Filters as programs really send them: GTK and Chromium write "*.[pP][nN][gG]", some send "*/*".
        {
            using Rules = std::vector<std::pair<guint32, std::string>>;
            bool ci = chooser_filter_matches(Rules{{0, "*.[gG][iI][fF]"}}, "cat.GIF", "image/gif")
                      && chooser_filter_matches(Rules{{0, "*.[gG][iI][fF]"}}, "cat.gif", "")
                      && !chooser_filter_matches(Rules{{0, "*.[gG][iI][fF]"}}, "cat.mp4", "video/mp4");
            bool any = chooser_filter_matches(Rules{{0, "*"}}, "x", "") && chooser_filter_matches(Rules{{1, "*/*"}}, "x.bin", "")
                       && chooser_filter_matches(Rules{}, "x", "") && chooser_filter_matches(Rules{{0, "*.*"}}, "a.b", "");
            bool types = chooser_filter_matches(Rules{{1, "image/*"}}, "p.png", "image/png")
                         && chooser_filter_matches(Rules{{1, "video/mp4"}}, "clip.MP4", "")   // type unknown: by name
                         && chooser_filter_matches(Rules{{1, "image/*"}}, "p.jpg", "application/octet-stream")
                         && !chooser_filter_matches(Rules{{1, "image/*"}}, "notes.txt", "text/plain")
                         && chooser_filter_matches(Rules{{1, "text/plain"}, {0, "*.md"}}, "README.md", "text/markdown");
            check(ci && any && types, printf_str("file chooser filters: [gG] globs %d, match-all %d, MIME types %d", ci, any, types));
        }
        ChooserRequest open;
        open.multiple = true;
        open.filters = {{"Text", {{0, "*.TXT"}}}, {"Images", {{1, "image/png"}}}};
        open.currentFilter = 0;
        open.currentFolder = g_root + "/files";
        GtkWidget *ch = run(open);
        View *cv = file_chooser_view(ch);
        bool textOnly = cv->findItem(uri("a.txt")) && !cv->findItem(uri("picture.png")) && cv->findItem(uri("Folder 1"));
        shoot(ch, "13-file-chooser");
        file_chooser_set_filter(ch, 1);
        wait_ms(200);
        bool images = cv->findItem(uri("picture.png")) && !cv->findItem(uri("a.txt"));
        file_chooser_set_filter(ch, 0);
        wait_ms(200);
        // Opening a folder by its item: the item is freed when the folder changes (the uri must be copied).
        bool intoFolder = false;
        if (BelugaItem *fi = cv->findItem(uri("Folder 1")); fi && cv->onActivate) {
            cv->onActivate({fi}, GdkModifierType(0));
            wait_ms(300);
            intoFolder = cv->location() == uri("Folder 1") && cv->findItem(uri("Folder 1/c.txt")) != nullptr;
            file_chooser_navigate(ch, uri(""));
            wait_ms(300);
        }
        check(intoFolder, "file chooser opens a folder by its item (" + cv->location() + ")");
        // Details tree: the arrow turns when a folder opens and back when it closes.
        {
            auto arrows = [](GtkWidget *root, const char *name) {
                int n = 0;
                std::function<void(GtkWidget *)> walk = [&](GtkWidget *x) {
                    if (GTK_IS_IMAGE(x) && gtk_widget_get_child_visible(x) && gtk_image_get_storage_type(GTK_IMAGE(x)) == GTK_IMAGE_ICON_NAME
                        && !g_strcmp0(gtk_image_get_icon_name(GTK_IMAGE(x)), name))
                        n++;
                    for (GtkWidget *ch = gtk_widget_get_first_child(x); ch; ch = gtk_widget_get_next_sibling(ch)) walk(ch);
                };
                walk(root);
                return n;
            };
            ViewProps dp = cv->props();
            dp.viewMode = ModeDetails;
            cv->applyProps(dp, false);
            wait_ms(400);
            int before = arrows(cv->widget(), "pan-down-symbolic");
            bool opened = cv->setExpanded(uri("Folder 1"), true);
            wait_ms(300);
            int open = arrows(cv->widget(), "pan-down-symbolic");
            cv->setExpanded(uri("Folder 1"), false);
            wait_ms(300);
            int closed = arrows(cv->widget(), "pan-down-symbolic");
            check(opened && open == before + 1 && closed == before,
                  printf_str("tree arrows turn when a folder opens and closes (%d, %d, %d)", before, open, closed));
        }
        cv->selectUris({uri("a.txt"), uri("file2.txt")});
        wait_ms(200);
        file_chooser_accept(ch);
        finishWait();
        check(textOnly && images && done && got.accepted && got.uris.size() == 2 && got.filter == 0,
              printf_str("file chooser: types and several files (%zu chosen)", got.uris.size()));

        ChooserRequest save;
        save.mode = ChooserRequest::Mode::Save;
        save.currentFolder = g_root + "/files";
        save.currentName = "saved.txt";
        ch = run(save);
        file_chooser_accept(ch);
        finishWait();
        check(done && got.accepted && got.uris.size() == 1 && got.uris[0] == uri("saved.txt"), "file chooser: save under a new name");

        ChooserRequest folder;
        folder.directory = true;
        folder.currentFolder = g_root + "/files";
        ch = run(folder);
        bool foldersOnly = file_chooser_view(ch)->findItem(uri("Folder 1")) && !file_chooser_view(ch)->findItem(uri("a.txt"));
        file_chooser_view(ch)->selectUris({uri("Folder 1")});
        wait_ms(200);
        file_chooser_accept(ch);
        finishWait();
        check(foldersOnly && done && got.accepted && got.uris.size() == 1 && got.uris[0] == uri("Folder 1"), "file chooser: choose a folder");

        // The portal interface, called over the session bus like xdg-desktop-portal does.
        GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SESSION, nullptr, nullptr);
        guint reg = bus ? portal_register(bus, app, nullptr) : 0;
        struct Reply {
            bool done = false;
            guint32 response = 99;
            std::vector<std::string> uris;
            std::string choice;
        } reply;
        if (reg) {
            GVariantBuilder opts;
            g_variant_builder_init(&opts, G_VARIANT_TYPE_VARDICT);
            g_variant_builder_add(&opts, "{sv}", "current_folder", g_variant_new_bytestring((g_root + "/files").c_str()));
            g_variant_builder_add_parsed(&opts, "{'choices', <[('ro', 'Read only', @a(ss) [], 'true')]>}");
            g_dbus_connection_call(bus, g_dbus_connection_get_unique_name(bus), "/org/freedesktop/portal/desktop",
                                   "org.freedesktop.impl.portal.FileChooser", "OpenFile",
                                   g_variant_new("(osssa{sv})", "/org/freedesktop/portal/desktop/request/selftest/t1", "selftest", "", "Pick", &opts),
                                   G_VARIANT_TYPE("(ua{sv})"), G_DBUS_CALL_FLAGS_NONE, 30000, nullptr,
                                   [](GObject *src, GAsyncResult *res, gpointer p) {
                                       auto *r = static_cast<Reply *>(p);
                                       GVariant *v = g_dbus_connection_call_finish(G_DBUS_CONNECTION(src), res, nullptr);
                                       r->done = true;
                                       if (!v) return;
                                       GVariant *results = nullptr;
                                       g_variant_get(v, "(u@a{sv})", &r->response, &results);
                                       const char **uris = nullptr;
                                       if (g_variant_lookup(results, "uris", "^a&s", &uris)) {
                                           for (int i = 0; uris[i]; ++i) r->uris.push_back(uris[i]);
                                           g_free(uris);
                                       }
                                       GVariantIter *choices = nullptr;
                                       if (g_variant_lookup(results, "choices", "a(ss)", &choices)) {
                                           const char *id, *val;
                                           while (g_variant_iter_next(choices, "(&s&s)", &id, &val)) r->choice = std::string(id) + "=" + val;
                                           g_variant_iter_free(choices);
                                       }
                                       g_variant_unref(results);
                                       g_variant_unref(v);
                                   },
                                   &reply);
            GtkWidget *dch = nullptr;
            gint64 until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
            while (!dch && g_get_monotonic_time() < until) {
                wait_ms(100);
                GList *tops = gtk_window_list_toplevels();
                for (GList *l = tops; l; l = l->next)
                    if (gtk_widget_has_css_class(GTK_WIDGET(l->data), "beluga-file-chooser") && file_chooser_view(GTK_WIDGET(l->data))) dch = GTK_WIDGET(l->data);
                g_list_free(tops);
            }
            if (dch) {
                wait_ms(600);
                shoot(dch, "16-file-chooser");
                file_chooser_view(dch)->selectUris({uri("a.txt")});
                wait_ms(200);
                file_chooser_accept(dch);
            }
            until = g_get_monotonic_time() + 5 * G_USEC_PER_SEC;
            while (!reply.done && g_get_monotonic_time() < until) wait_ms(50);
            g_dbus_connection_unregister_object(bus, reg);
        }
        check(reg && reply.done && reply.response == 0 && reply.uris.size() == 1 && reply.uris[0] == uri("a.txt") && reply.choice == "ro=true",
              printf_str("file chooser over the portal interface (response %u, %zu files, %s)", reply.response, reply.uris.size(), reply.choice.c_str()));
        if (bus) g_object_unref(bus);
    }

    w->activeContainer()->navigate("trash:///");
    wait_ms(600);
    check(w->activeView()->isTrash(), "trash location");

    show_preferences(w->widget());
    wait_ms(800);
    GtkWindow *prefs = nullptr;
    for (GList *l = gtk_application_get_windows(app); l; l = l->next)
        if (gtk_widget_has_css_class(GTK_WIDGET(l->data), "beluga-preferences")) prefs = GTK_WINDOW(l->data);
    // Finds a widget in the dialog by its text (a check button's label or a button's mnemonic label).
    std::function<GtkWidget *(GtkWidget *, const char *)> find = [&](GtkWidget *root, const char *text) -> GtkWidget * {
        for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
            const char *l = GTK_IS_CHECK_BUTTON(c) ? gtk_check_button_get_label(GTK_CHECK_BUTTON(c))
                          : GTK_IS_BUTTON(c) ? gtk_button_get_label(GTK_BUTTON(c)) : nullptr;
            if (l && !strcmp(l, text)) return c;
            if (GtkWidget *r = find(c, text)) return r;
        }
        return nullptr;
    };
    if (prefs) {
        shoot(GTK_WIDGET(prefs), "7-preferences");
        // Every page, and the View page's tabs.
        std::function<GtkWidget *(GtkWidget *)> firstList = [&](GtkWidget *root) -> GtkWidget * {
            for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
                if (GTK_IS_LIST_BOX(c)) return c;
                if (GtkWidget *r = firstList(c)) return r;
            }
            return nullptr;
        };
        if (GtkWidget *side = firstList(GTK_WIDGET(prefs))) {
            for (int i = 1; GtkListBoxRow *row = gtk_list_box_get_row_at_index(GTK_LIST_BOX(side), i); ++i) {
                gtk_list_box_select_row(GTK_LIST_BOX(side), row);
                wait_ms(150);
                shoot(GTK_WIDGET(prefs), printf_str("7-preferences-%d", i));
            }
            gtk_list_box_select_row(GTK_LIST_BOX(side), gtk_list_box_get_row_at_index(GTK_LIST_BOX(side), 0));
        }
        {
            // The search keeps the pages with a match and, inside them, only the settings that match.
            std::function<GtkWidget *(GtkWidget *)> firstSearch = [&](GtkWidget *root) -> GtkWidget * {
                for (GtkWidget *c = gtk_widget_get_first_child(root); c; c = gtk_widget_get_next_sibling(c)) {
                    if (GTK_IS_SEARCH_ENTRY(c)) return c;
                    if (GtkWidget *r = firstSearch(c)) return r;
                }
                return nullptr;
            };
            GtkWidget *entry = firstSearch(GTK_WIDGET(prefs));
            GtkWidget *hit = find(GTK_WIDGET(prefs), _("Show filter bar"));
            GtkWidget *miss = find(GTK_WIDGET(prefs), _("Show _previews in new folders"));
            bool hitShown = false, missHidden = false, back = false;
            if (entry && hit && miss) {
                gtk_editable_set_text(GTK_EDITABLE(entry), "filter bar");
                wait_ms(500);
                hitShown = gtk_widget_get_visible(hit);
                missHidden = !gtk_widget_get_visible(miss) || !gtk_widget_get_child_visible(miss);
                shoot(GTK_WIDGET(prefs), "7-preferences-search");
                gtk_editable_set_text(GTK_EDITABLE(entry), "");
                wait_ms(500);
                back = gtk_widget_get_visible(hit) && gtk_widget_get_visible(miss);
            }
            check(hitShown && missHidden && back,
                  printf_str("settings search hides what does not match (match shown %d, other hidden %d, all back %d)", hitShown,
                             missHidden, back));
        }
        // Dolphin's buttons: a change shows at once, Cancel takes it back, Apply keeps it.
        bool before = settings().filterBar;
        GtkWidget *filterCheck = find(GTK_WIDGET(prefs), _("Show filter bar"));
        if (filterCheck) gtk_check_button_set_active(GTK_CHECK_BUTTON(filterCheck), !before);
        wait_ms(450);
        bool changedLive = settings().filterBar != before;
        GtkWidget *apply = find(GTK_WIDGET(prefs), _("_Apply"));
        bool applyOn = apply && gtk_widget_get_sensitive(apply);
        if (GtkWidget *cancel = find(GTK_WIDGET(prefs), _("_Cancel"))) g_signal_emit_by_name(cancel, "clicked");
        wait_ms(200);
        check(filterCheck && changedLive && applyOn && settings().filterBar == before,
              "settings show at once and Cancel takes them back");
        show_preferences(w->widget());
        wait_ms(500);
        prefs = nullptr;
        for (GList *l = gtk_application_get_windows(app); l; l = l->next)
            if (gtk_widget_has_css_class(GTK_WIDGET(l->data), "beluga-preferences")) prefs = GTK_WINDOW(l->data);
        if (prefs) {
            filterCheck = find(GTK_WIDGET(prefs), _("Show filter bar"));
            if (filterCheck) gtk_check_button_set_active(GTK_CHECK_BUTTON(filterCheck), !before);
            wait_ms(100);
            if (GtkWidget *a = find(GTK_WIDGET(prefs), _("_Apply"))) g_signal_emit_by_name(a, "clicked");
            if (GtkWidget *c = find(GTK_WIDGET(prefs), _("_Cancel"))) g_signal_emit_by_name(c, "clicked");
            wait_ms(200);
            check(settings().filterBar != before, "Apply keeps settings that Cancel would otherwise take back");
            settings().filterBar = before;
            settings().save();
            notify_settings_changed();
        }
    }
    check(prefs != nullptr, "preferences window");

    // Text on the clipboard is pasted as a new file (Dolphin's Paste Clipboard Contents).
    {
        gdk_clipboard_set_text(gdk_display_get_clipboard(gdk_display_get_default()), "pasted words");
        wait_ms(300);
        check(App::instance().canPaste() && !App::instance().clipboardHasFiles(), "text on the clipboard can be pasted");
        w->pasteDataAs(F("pasted text.txt").get(), false);
        wait_ms(600);
        char *got = nullptr;
        g_file_get_contents((g_root + "/files/pasted text.txt").c_str(), &got, nullptr, nullptr);
        check(got && !strcmp(got, "pasted words"), "pasting text creates a file with it");
        g_free(got);
    }

    if (g_devices) selftest::devices_tests(w, check, wait_ms, [w](const std::string &name) { shoot(GTK_WIDGET(w->window()), name); });
    else std::cout << "SKIP devices (no dbus-daemon)" << std::endl;
}

} // namespace

int run_selftest(int argc, char **argv)
{
    for (int i = 1; i < argc; ++i)
        if (!strcmp(argv[i], "--screenshots") && i + 1 < argc) g_shots = argv[++i];
    char *tmp = g_dir_make_tmp("beluga-selftest-XXXXXX", nullptr);
    if (!tmp) return 2;
    g_root = tmp;
    g_free(tmp);
    for (const char *d : {"config", "data", "state", "cache", "files"}) g_mkdir_with_parents((g_root + "/" + d).c_str(), 0700);
    // Without XDG_RUNTIME_DIR, GLib falls back to the cache folder, where the display server
    // (e.g. gtk4-broadwayd) put its socket. Keep pointing there after XDG_CACHE_HOME changes.
    if (!g_getenv("XDG_RUNTIME_DIR")) g_setenv("XDG_RUNTIME_DIR", g_get_user_runtime_dir(), TRUE);
    g_setenv("XDG_CONFIG_HOME", (g_root + "/config").c_str(), TRUE);
    g_setenv("BELUGA_DEVICE_DIR", (g_root + "/devices").c_str(), TRUE);   // not the real $XDG_RUNTIME_DIR/beluga
    g_setenv("XDG_DATA_HOME", (g_root + "/data").c_str(), TRUE);
    g_setenv("XDG_STATE_HOME", (g_root + "/state").c_str(), TRUE);
    g_setenv("XDG_CACHE_HOME", (g_root + "/cache").c_str(), TRUE);
    if (!g_shots.empty()) g_mkdir_with_parents(g_shots.c_str(), 0755);
    // BELUGA_SELFTEST_GTK_CONFIG=~/.config/gtk-4.0: screenshots in that GTK theme (a copy; nothing is written there).
    if (const char *theme = g_getenv("BELUGA_SELFTEST_GTK_CONFIG")) {
        std::string dst = g_root + "/config/gtk-4.0";
        g_mkdir_with_parents(dst.c_str(), 0700);
        if (GDir *d = g_dir_open(theme, 0, nullptr)) {
            while (const char *n = g_dir_read_name(d)) {
                char *data = nullptr;
                gsize len = 0;
                if (g_file_get_contents((std::string(theme) + "/" + n).c_str(), &data, &len, nullptr))
                    g_file_set_contents((dst + "/" + n).c_str(), data, (gssize)len, nullptr);
                g_free(data);
            }
            g_dir_close(d);
        }
    }
    // The same devices on every machine, and none of the real ones: a private bus with a stand-in for UDisks2.
    g_devices = selftest::devices_start(g_root);
    settings().load();
    settings().confirmClosingMultipleTabs = false;
    std::cout << "Self-test folder: " << g_root << std::endl;

    core_tests();

    GtkApplication *app = gtk_application_new(BELUGA_APP_ID ".SelfTest", G_APPLICATION_NON_UNIQUE);
    // The real app's resources (its icon), which GTK would otherwise look for under the test's own ID.
    g_application_set_resource_base_path(G_APPLICATION(app), "/org/beluga/Beluga");
    g_signal_connect(app, "activate", G_CALLBACK(+[](GtkApplication *a) {
        g_application_hold(G_APPLICATION(a));
        gui_tests(a);
        App::instance().quit();
        g_application_release(G_APPLICATION(a));
    }), nullptr);
    char *fakeArgv[] = {argv[0], nullptr};
    g_application_run(G_APPLICATION(app), 1, fakeArgv);
    g_object_unref(app);
    selftest::devices_stop();

    GFile *root = g_file_new_for_path(g_root.c_str());
    trash::delete_recursive(root, nullptr, nullptr);
    g_object_unref(root);
    std::cout << (g_failures ? "SELFTEST FAILED: " : "SELFTEST OK") << (g_failures ? std::to_string(g_failures) : "") << std::endl;
    return g_failures ? 1 : 0;
}

} // namespace beluga
