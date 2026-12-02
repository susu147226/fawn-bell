// ai_tools_test_main.cpp - find_files, search_content and read_file against a
// throwaway tree under %TEMP% (no window, no user files touched).
#include "../app/ai_tools_read.h"
#include "../common/json_value.h"

#include <windows.h>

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
    }

    printf("fixture ready\n");
    // find_files: flat, recursive (skipping the recycle bin), contains, case.
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("pattern", "*.txt");
        args.set("recursive", false);
        const auto out = Run("find_files", args);
        Check(out.ok && Count(out, "items") == 2, "find_files flat *.txt finds a.txt and b.txt");
    }
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("pattern", "*.txt");
        const auto out = Run("find_files", args);
        Check(out.ok && Count(out, "items") == 3, "find_files recursive skips $Recycle.Bin");
    }
    {
        auto args = Args();
        args.set("folder", root_utf8);
        args.set("pattern", ".txt");
        const auto out = Run("find_files", args);
        Check(out.ok && Count(out, "items") == 3, "find_files without wildcards is a contains match");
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
        Check(out.ok && Count(out, "items") == 2, "search_content is case-insensitive");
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

    std::filesystem::remove_all(root, ec);

    printf("\n%d passed, %d failed\n", passed, failures);
    return failures == 0 ? 0 : 1;
}
