// ai_tools_test_main.cpp - the assistant's read-only, compare, duplicate,
// archive and web-parse tools against a throwaway tree under %TEMP% (no
// window, no user files touched, no network).
#include "../app/ai_tools_cleanup.h"
#include "../app/ai_tools_extra.h"
#include "../app/ai_tools_read.h"
#include "../app/ai_web_search.h"
#include "../common/json_value.h"

#include <windows.h>

#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

namespace {

int failures = 0;
int passed = 0;

void Check(bool ok, const char* label) {
    printf("[%s] %s\n", ok ? "PASS" : "FAIL", label);
    if (ok) ++passed;
    else ++failures;
}

std::atomic<bool> g_cancelled{false};

luling::app::ai::ToolOutcome Run(const char* tool, luling::json::Value args) {
    return luling::app::ai::RunReadOnlyTool(tool, args, g_cancelled);
}

luling::json::Value Args() { return luling::json::Value::Object(); }

std::string Utf8(const std::filesystem::path& path) {
    const std::wstring wide = path.wstring();
    if (wide.empty()) return {};
    const int n = WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()),
                                      nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.c_str(), static_cast<int>(wide.size()), out.data(), n,
                        nullptr, nullptr);
    return out;
}

size_t Count(const luling::app::ai::ToolOutcome& out, const char* key) {
    if (!out.data.is_object()) return 0;
    if (const luling::json::Value* v = out.data.find(key)) return v->size();
    return 0;
}

luling::app::ai::ToolOutcome RunExtra(const char* tool, luling::json::Value args) {
    return luling::app::ai::RunExtraTool(tool, args, g_cancelled);
}

luling::app::ai::ToolOutcome RunCleanup(luling::json::Value args) {
    return luling::app::ai::RunFindCleanup(args, g_cancelled);
}

void Put16(std::string& s, uint32_t v) {
    s.push_back(static_cast<char>(v & 0xFF));
    s.push_back(static_cast<char>((v >> 8) & 0xFF));
}
void Put32(std::string& s, uint32_t v) {
    for (int i = 0; i < 4; ++i) s.push_back(static_cast<char>((v >> (8 * i)) & 0xFF));
}

// A minimal store-method zip with one file, "x.txt" holding "hi".
void WriteStoreZip(const std::filesystem::path& path) {
    const std::string name = "x.txt";
    const std::string data = "hi";
    std::string zip;
    Put32(zip, 0x04034b50);
    Put16(zip, 20);
    Put16(zip, 0x0800);
    Put16(zip, 0);
    Put16(zip, 0);
    Put16(zip, 0);
    Put32(zip, 0);
    Put32(zip, static_cast<uint32_t>(data.size()));
    Put32(zip, static_cast<uint32_t>(data.size()));
    Put16(zip, static_cast<uint32_t>(name.size()));
    Put16(zip, 0);
    zip += name;
    zip += data;
    std::string cd;
    Put32(cd, 0x02014b50);
    Put16(cd, 20);
    Put16(cd, 20);
    Put16(cd, 0x0800);
    Put16(cd, 0);
    Put16(cd, 0);
    Put16(cd, 0);
    Put32(cd, 0);
    Put32(cd, static_cast<uint32_t>(data.size()));
    Put32(cd, static_cast<uint32_t>(data.size()));
    Put16(cd, static_cast<uint32_t>(name.size()));
    Put16(cd, 0);
    Put16(cd, 0);
    Put16(cd, 0);
    Put16(cd, 0);
    Put32(cd, 0);
    Put32(cd, 0);
    cd += name;
    const uint32_t cd_size = static_cast<uint32_t>(cd.size());
    const uint32_t cd_offset = static_cast<uint32_t>(zip.size());
    zip += cd;
    Put32(zip, 0x06054b50);
    Put16(zip, 0);
    Put16(zip, 0);
    Put16(zip, 1);
    Put16(zip, 1);
    Put32(zip, cd_size);
    Put32(zip, cd_offset);
    Put16(zip, 0);
    std::ofstream(path, std::ios::binary) << zip;
}

}  // namespace

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    printf("start\n");
    wchar_t temp[MAX_PATH]{};
    if (!GetTempPathW(MAX_PATH, temp)) return 1;
    const std::filesystem::path root =
        std::filesystem::path(temp) / (L"luling-ai-tools-test-" + std::to_wstring(GetCurrentProcessId()));
    const std::string root_utf8 = Utf8(root);
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / L"sub", ec);
    std::filesystem::create_directories(root / L"$Recycle.Bin", ec);
    {
        std::ofstream(root / L"a.txt", std::ios::binary) << "Hello World\nsecond line\n" << std::string(1200, 'x');
        std::ofstream(root / L"b.txt", std::ios::binary) << "hello again\n";
        std::ofstream(root / L"c.bin", std::ios::binary) << std::string("\x00\x01\x02", 3);
        std::ofstream(root / L"sub" / L"d.txt", std::ios::binary) << "first line\nthe needle line\n";
        std::ofstream(root / L"$Recycle.Bin" / L"hidden.txt", std::ios::binary) << "needle here\n";
        std::ofstream(root / L"copy.txt", std::ios::binary) << "Hello World\nsecond line\n" << std::string(1200, 'x');
        std::filesystem::create_directories(root / L"right", ec);
        std::ofstream(root / L"right" / L"a.txt", std::ios::binary) << "Hello World\nsecond line\n" << std::string(1200, 'x');
        std::ofstream(root / L"right" / L"only_right.txt", std::ios::binary) << "only right\n";
    }
    WriteStoreZip(root / L"test.zip");

    // find_cleanup's fixture, apart from the tree the other cases count.
    const std::filesystem::path cleanup_root =
        std::filesystem::path(temp) / (L"luling-ai-cleanup-test-" + std::to_wstring(GetCurrentProcessId()));
    std::filesystem::remove_all(cleanup_root, ec);
    std::filesystem::create_directories(cleanup_root / L"empty", ec);
    std::filesystem::create_directories(cleanup_root / L"pack", ec);
    {
        std::ofstream(cleanup_root / L"zero.dat", std::ios::binary);
        std::ofstream(cleanup_root / L"junk.tmp", std::ios::binary) << "temp";
        std::ofstream(cleanup_root / L"report.txt", std::ios::binary) << "report";
        std::ofstream(cleanup_root / L"report (1).txt", std::ios::binary) << "copy";
        std::ofstream(cleanup_root / L"pack.zip", std::ios::binary) << "PK";
        std::ofstream(cleanup_root / L"pack" / L"inside.txt", std::ios::binary) << "inside";
    }
    // Past the in-use guards: recent files are not suggested.
    {
        const auto old = std::filesystem::file_time_type::clock::now() - std::chrono::hours(24);
        std::filesystem::last_write_time(cleanup_root / L"zero.dat", old, ec);
        std::filesystem::last_write_time(cleanup_root / L"junk.tmp", old, ec);
    }

    printf("fixture ready\n");
    // find_files: flat, recursive (skipping the recycle bin), contains, case.
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("pattern", "*.txt");
        args.set("recursive", false);
        const auto out = Run("find_files", args);
        Check(out.ok && Count(out, "items") == 3, "find_files flat *.txt finds a.txt, b.txt and copy.txt");
    }
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("pattern", "*.txt");
        const auto out = Run("find_files", args);
        Check(out.ok && Count(out, "items") == 6, "find_files recursive skips $Recycle.Bin");
    }
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("pattern", ".txt");
        const auto out = Run("find_files", args);
        Check(out.ok && Count(out, "items") == 6, "find_files without wildcards is a contains match");
    }
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("pattern", "D.TXT");
        const auto out = Run("find_files", args);
        Check(out.ok && Count(out, "items") == 1, "find_files wildcards are case-insensitive");
    }
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("pattern", "");
        const auto out = Run("find_files", args);
        Check(!out.ok && out.code == "no_pattern", "find_files needs a pattern");
    }
    {
        auto args = Args();
        args.set("folder", "not a path");
        args.set("pattern", "*");
        const auto out = Run("find_files", args);
        Check(!out.ok && out.code == "bad_folder", "find_files rejects a bad folder");
    }

    printf("find done\n");
    // search_content: line hits, case-insensitive, the skipped folder ignored.
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("query", "needle");
        const auto out = Run("search_content", args);
        bool only_d = false;
        if (out.ok) {
            const luling::json::Value* items = out.data.find("items");
            only_d = items && items->size() == 1 &&
                     items->at(0).get_string("path").find("d.txt") != std::string::npos &&
                     items->at(0).get_string("text") == "the needle line";
        }
        Check(out.ok && Count(out, "items") == 1 && only_d, "search_content finds the line in sub\\d.txt only");
    }
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("query", "HELLO");
        const auto out = Run("search_content", args);
        Check(out.ok && Count(out, "items") == 4, "search_content is case-insensitive");
    }
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("query", "zzz-not-there");
        const auto out = Run("search_content", args);
        Check(out.ok && Count(out, "items") == 0, "search_content reports no matches");
    }

    printf("search done\n");
    // read_file: text, truncation, binary refusal, folders, missing files.
    {
        auto args = Args();
        args.set("path", Utf8(root / L"a.txt"));
        args.set("max_chars", 500);
        const auto out = Run("read_file", args);
        const std::string text = out.ok ? out.data.get_string("text") : std::string();
        Check(out.ok && text.size() == 500 && out.data.get_bool("truncated") &&
                  text.rfind("Hello World", 0) == 0,
              "read_file truncates to max_chars");
    }
    {
        auto args = Args();
        args.set("path", Utf8(root / L"a.txt"));
        const auto out = Run("read_file", args);
        Check(out.ok && !out.data.get_bool("truncated") &&
                  out.data.get_bool("untrusted_file_content"),
              "read_file marks the text as untrusted and not truncated");
    }
    {
        auto args = Args();
        args.set("path", Utf8(root / L"c.bin"));
        const auto out = Run("read_file", args);
        Check(!out.ok && out.code == "not_text", "read_file refuses a binary file");
    }
    {
        auto args = Args();
        args.set("path", Utf8(root / L"sub"));
        const auto out = Run("read_file", args);
        Check(!out.ok && out.code == "is_folder", "read_file refuses a folder");
    }
    {
        auto args = Args();
        args.set("path", Utf8(root / L"missing.txt"));
        const auto out = Run("read_file", args);
        Check(!out.ok && out.code == "not_found", "read_file reports a missing file");
    }

    // get_properties: size and folder counts.
    {
        auto args = Args();
        luling::json::Value paths = luling::json::Value::Array();
        paths.push(Utf8(root / L"a.txt"));
        paths.push(Utf8(root / L"sub"));
        args.set("paths", std::move(paths));
        const auto out = RunExtra("get_properties", args);
        bool a_ok = false, sub_ok = false;
        if (out.ok && Count(out, "items") == 2) {
            const auto* items = out.data.find("items");
            const auto& first = items->at(0);
            const auto& second = items->at(1);
            a_ok = first.find("size") &&
                   static_cast<int64_t>(first.find("size")->as_number()) == 1224 &&
                   first.get_string("type") == "file";
            sub_ok = second.get_string("type") == "folder" && second.find("files") &&
                     static_cast<int64_t>(second.find("files")->as_number()) == 1;
        }
        Check(out.ok && a_ok && sub_ok, "get_properties reports size and folder counts");
    }

    // compare_folders: one right-only file, one identical.
    {
        auto args = Args();
        args.set("left", root_utf8);
        args.set("right", Utf8(root / L"right"));
        const auto out = RunExtra("compare_folders", args);
        bool only_right_ok = false, identical_ok = false;
        if (out.ok) {
            const auto* only_right = out.data.find("only_right");
            only_right_ok = only_right && only_right->size() == 1 &&
                            only_right->at(0).as_string() == "only_right.txt";
            const auto* identical = out.data.find("identical");
            identical_ok = identical && static_cast<int64_t>(identical->as_number()) == 1;
        }
        Check(out.ok && only_right_ok && identical_ok,
              "compare_folders lists the right-only file and one identical");
    }

    // find_duplicates: a.txt and copy.txt are one group.
    {
        auto args = Args();
        luling::json::Value folders = luling::json::Value::Array();
        folders.push(root_utf8);
        args.set("folders", std::move(folders));
        const auto out = RunExtra("find_duplicates", args);
        bool ok = false;
        if (out.ok) {
            const auto* extra = out.data.find("extra_copies");
            const auto* groups = out.data.find("groups");
            ok = extra && static_cast<int64_t>(extra->as_number()) == 2 && groups && groups->size() == 1 &&
                 groups->at(0).find("files")->size() == 3;
        }
        Check(out.ok && ok, "find_duplicates groups the three identical copies");
    }

    // inspect_archive: the written zip lists x.txt with its size.
    {
        auto args = Args();
        args.set("path", Utf8(root / L"test.zip"));
        const auto out = RunExtra("inspect_archive", args);
        bool ok = false;
        if (out.ok && Count(out, "items") == 1) {
            const auto& item = out.data.find("items")->at(0);
            ok = item.get_string("path") == "x.txt" &&
                 static_cast<int64_t>(item.find("size")->as_number()) == 2;
        }
        Check(out.ok && ok, "inspect_archive lists the zip entry");
    }

    // disk_usage: a real drive reports its capacity.
    {
        auto args = Args();
        args.set("drive", "C");
        const auto out = RunExtra("disk_usage", args);
        const auto* total = out.data.find("total_bytes");
        Check(out.ok && total && total->as_number() > 0, "disk_usage reports the drive size");
    }

    // find_cleanup: Pulse's categories, the kinds filter and the refusal.
    {
        auto args = Args();
        luling::json::Value folders = luling::json::Value::Array();
        folders.push(Utf8(cleanup_root));
        args.set("folders", std::move(folders));
        const auto out = RunCleanup(args);
        auto group = [&](const char* kind) -> const luling::json::Value* {
            const auto* groups = out.data.find("groups");
            if (!groups) return nullptr;
            for (const auto& g : groups->items())
                if (g.get_string("kind") == kind) return &g;
            return nullptr;
        };
        const auto* empty_folders = group("empty_folders");
        const auto* empty_files = group("empty_files");
        const auto* temp_files = group("temp");
        const auto* copies = group("copies");
        const auto* extracted = group("extracted");
        bool empty_folder_ok = false;
        if (empty_folders && empty_folders->find("items") && empty_folders->find("items")->size() == 1) {
            const std::string path = empty_folders->find("items")->at(0).get_string("path");
            empty_folder_ok = path.size() >= 6 && path.compare(path.size() - 6, 6, "\\empty") == 0;
        }
        auto count_is = [](const luling::json::Value* g, int64_t want) {
            return g && g->find("files") &&
                   static_cast<int64_t>(g->find("files")->as_number()) == want;
        };
        const auto* reclaim = out.data.find("reclaimable_bytes");
        const bool cleanup_ok =
            out.ok && empty_folder_ok && count_is(empty_files, 1) && count_is(temp_files, 1) &&
            temp_files->find("bytes") && static_cast<int64_t>(temp_files->find("bytes")->as_number()) == 4 &&
            count_is(copies, 1) && count_is(extracted, 1) &&
            copies->find("items")->at(0).get_string("original") == "report.txt" &&
            extracted->find("items")->at(0).get_string("folder") == "pack" &&
            reclaim && static_cast<int64_t>(reclaim->as_number()) > 0 && !group("old_videos");
        if (!cleanup_ok) printf("cleanup out: %s\n", luling::json::Serialize(out.data).c_str());
        Check(cleanup_ok,
              "find_cleanup reports copies, extracted archives, temp, empty folders and files");
    }
    {
        auto args = Args();
        luling::json::Value folders = luling::json::Value::Array();
        folders.push(Utf8(cleanup_root));
        args.set("folders", std::move(folders));
        luling::json::Value kinds = luling::json::Value::Array();
        kinds.push("empty_folders");
        args.set("kinds", std::move(kinds));
        const auto out = RunCleanup(args);
        const auto* groups = out.data.find("groups");
        Check(out.ok && groups && groups->size() == 1 &&
                  groups->at(0).get_string("kind") == "empty_folders",
              "find_cleanup honors the kinds filter");
    }
    {
        auto args = Args();
        luling::json::Value folders = luling::json::Value::Array();
        folders.push("C:\\");
        args.set("folders", std::move(folders));
        const auto out = RunCleanup(args);
        Check(!out.ok && out.code == "too_broad", "find_cleanup refuses a whole drive");
    }

    // Web helpers: SSRF guard and DuckDuckGo HTML parsing (no network).
    {
        const bool private_ip = !luling::app::ai::ValidatePublicHttpUrl("http://127.0.0.1/x");
        const bool localhost = !luling::app::ai::ValidatePublicHttpUrl("http://localhost/x");
        const bool not_http = !luling::app::ai::ValidatePublicHttpUrl("ftp://example.com");
        const bool public_ok = luling::app::ai::ValidatePublicHttpUrl("https://example.com/page");
        Check(private_ip && localhost && not_http && public_ok,
              "web URLs: private and non-http blocked, public https allowed");
    }
    {
        const char html[] =
            "<a class=\"result__a\" href=\"https://example.com/page\">Example &amp; Page</a>"
            "<a class=\"result__snippet\" href=\"https://example.com/page\">A <b>snippet</b>.</a>";
        const auto results = luling::app::ai::ParseDuckDuckGoHtml(html, 5);
        Check(results.size() == 1 && results[0].title == "Example & Page" &&
                  results[0].url == "https://example.com/page",
              "DDG HTML parsing extracts the title and URL");
    }

    printf("extra done\n");
    std::filesystem::remove_all(root, ec);
    std::filesystem::remove_all(cleanup_root, ec);

    printf("\n%d passed, %d failed\n", passed, failures);
    return failures == 0 ? 0 : 1;
}
