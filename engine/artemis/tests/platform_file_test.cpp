// Platform file layer + Unicode path regression test.
// Every path below contains Chinese characters; filesystem I/O must go
// through oa::plat (SDL3 UTF-8 paths), including the Lua io library.
#include <cstdio>
#include <cstring>
#include <ctime>
#include <string>
#include <vector>

#include "core/fs/vfs.h"
#include "core/runtime/runtime_lua.h"
#include "platform/PlatformFile.h"
#include "platform/PlatformInfo.h"

namespace {

int failures = 0;
void check(bool cond, const char* what) {
    if (!cond) {
        std::fprintf(stderr, "FAIL: %s\n", what);
        ++failures;
    }
}

std::string temp_root() {
    std::string base = nimbus::platform::current_directory();
    if (base.empty()) base = ".";
    const std::string name =
        "oa_platfile_test_" + std::to_string(static_cast<long long>(std::time(nullptr)));
    return nimbus::platform::join_path(base, name);
}

void remove_tree(const std::string& path) {
    std::vector<nimbus::platform::DirEntry> kids;
    nimbus::platform::list_directory(path, [&](const nimbus::platform::DirEntry& e) { kids.push_back(e); });
    for (const auto& e : kids) {
        if (e.is_dir) remove_tree(e.path);
        else nimbus::platform::remove_path(e.path);
    }
    nimbus::platform::remove_path(path);
}

void put_le32(std::vector<uint8_t>& out, uint32_t v) {
    out.push_back(uint8_t(v));
    out.push_back(uint8_t(v >> 8));
    out.push_back(uint8_t(v >> 16));
    out.push_back(uint8_t(v >> 24));
}

std::vector<uint8_t> build_pf6(const std::string& name, const std::string& payload) {
    std::vector<uint8_t> out;
    out.push_back('p');
    out.push_back('f');
    out.push_back('6');
    put_le32(out, 0); // index_size placeholder
    put_le32(out, 1); // file_count
    put_le32(out, uint32_t(name.size()));
    out.insert(out.end(), name.begin(), name.end());
    put_le32(out, 0);
    const size_t off_pos = out.size();
    put_le32(out, 0); // offset placeholder
    put_le32(out, uint32_t(payload.size()));
    const size_t data_off = out.size();
    out.insert(out.end(), payload.begin(), payload.end());
    const uint32_t isz = uint32_t(out.size() - 7);
    out[3] = uint8_t(isz);
    out[4] = uint8_t(isz >> 8);
    out[5] = uint8_t(isz >> 16);
    out[6] = uint8_t(isz >> 24);
    out[off_pos] = uint8_t(data_off);
    out[off_pos + 1] = uint8_t(data_off >> 8);
    out[off_pos + 2] = uint8_t(data_off >> 16);
    out[off_pos + 3] = uint8_t(data_off >> 24);
    return out;
}

} // namespace

int main() {
    // --- shared platform identity / host utilities ---
    check(!nimbus::platform::os_name().empty(), "os_name non-empty");
    check(!nimbus::platform::package_version().empty(), "package_version non-empty");
    check(!nimbus::platform::platform_name().empty(), "platform_name non-empty");
    const uint64_t tick0 = nimbus::platform::rough_tick_count_ms();
    const uint64_t tick1 = nimbus::platform::rough_tick_count_ms();
    check(tick1 >= tick0, "rough_tick_count_ms monotonic");
    nimbus::platform::relinquish_cpu();
    (void)nimbus::platform::current_language();

    const std::string base = temp_root();
    remove_tree(base);
    try {
        check(nimbus::platform::create_directories(base), "create temp root");
        const std::string cn_dir = nimbus::platform::join_path(base, "中文目录");
        check(nimbus::platform::create_directories(cn_dir), "create Chinese directory");
        check(nimbus::platform::is_dir(cn_dir), "is_dir Chinese path");

        // --- platform file layer ---
        const std::string cn_file = nimbus::platform::join_path(cn_dir, "配置文件.txt");
        const std::string text = "中文内容\nsecond line\n";
        check(nimbus::platform::write_text(cn_file, text), "write Chinese path file");
        check(nimbus::platform::is_file(cn_file), "is_file Chinese path");
        check(nimbus::platform::exists(cn_file), "exists Chinese path");
        const auto info = nimbus::platform::path_info(cn_file);
        check(info && info->size == text.size(), "path_info size");
        check(info && info->modify_time_secs >= 0, "path_info mtime");
        const auto read = nimbus::platform::read_file(cn_file);
        check(read && std::string(read->begin(), read->end()) == text, "read_file Chinese path");

        check(nimbus::platform::append_text(cn_file, "tail\n"), "append_text Chinese path");
        const auto grown = nimbus::platform::read_file(cn_file);
        check(grown && std::string(grown->begin(), grown->end()) == text + "tail\n",
              "append content");

        bool saw_cn_name = false;
        nimbus::platform::list_directory(cn_dir, [&](const nimbus::platform::DirEntry& e) {
            if (e.name == "配置文件.txt" && !e.is_dir) saw_cn_name = true;
        });
        check(saw_cn_name, "list_directory returns UTF-8 Chinese name");

        const std::string cn_renamed = nimbus::platform::join_path(cn_dir, "新名字.txt");
        check(nimbus::platform::rename_path(cn_file, cn_renamed), "rename Chinese path");
        check(!nimbus::platform::exists(cn_file) && nimbus::platform::exists(cn_renamed), "rename result");
        check(nimbus::platform::remove_path(cn_renamed), "remove Chinese path");
        check(!nimbus::platform::remove_path(cn_renamed), "second remove false");
        check(!nimbus::platform::exists(cn_renamed), "removed file gone");

        // --- shared copy/remove tree + metadata helpers ---
        {
            const std::string src_dir = nimbus::platform::join_path(base, "目录树");
            const std::string nested = nimbus::platform::join_path(src_dir, "子目录");
            check(nimbus::platform::create_directories(nested), "create tree dirs");
            const std::string src_file = nimbus::platform::join_path(nested, "数据.bin");
            check(nimbus::platform::write_text(src_file, "abc"), "write tree file");
            check((nimbus::platform::file_attributes(src_dir) & 0x10) != 0,
                  "file_attributes directory bit");
            check(nimbus::platform::truncate_file(src_file, 2), "truncate file");
            const auto cut = nimbus::platform::read_file(src_file);
            check(cut && std::string(cut->begin(), cut->end()) == "ab", "truncate content");

            const std::string dst_dir = nimbus::platform::join_path(base, "目录树副本");
            check(nimbus::platform::copy_path(src_dir, dst_dir), "copy_path Chinese tree");
            const std::string dst_file = nimbus::platform::join_path(
                nimbus::platform::join_path(dst_dir, "子目录"), "数据.bin");
            const auto copied = nimbus::platform::read_file(dst_file);
            check(copied && std::string(copied->begin(), copied->end()) == "ab",
                  "copied tree content");
            check(nimbus::platform::remove_tree(dst_dir), "remove_tree Chinese tree");
            check(!nimbus::platform::exists(dst_dir), "removed tree gone");
        }

        // --- VFS directory source under a Chinese path ---
        const std::string script_file = nimbus::platform::join_path(cn_dir, "脚本.iet");
        check(nimbus::platform::write_text(script_file, "res"), "write script with Chinese name");
        {
            oa::fs::VfsFileSystem fs(cn_dir);
            check(std::string(fs.kind()) == "dir", "vfs dir kind");
            const auto data = fs.read("脚本.iet");
            check(data && std::string(data->begin(), data->end()) == "res",
                  "vfs read Chinese file name");
            const auto list = fs.list("");
            check(list && list->size() == 1 && (*list)[0] == "脚本.iet",
                  "vfs list Chinese file name");
        }

        // --- PFS archive stored in a Chinese directory with a Chinese filename ---
        const std::string pfs_path = nimbus::platform::join_path(cn_dir, "资源包.pfs");
        const std::string pfs_payload = "pfs Chinese payload";
        check(nimbus::platform::write_file(pfs_path, build_pf6("资源/文本.txt", pfs_payload)),
              "write PFS under Chinese path");
        {
            const auto meta = oa::fs::scan_pfs_file(pfs_path);
            check(meta.entries.size() == 1, "scan PFS Chinese path");
            oa::fs::VfsFileSystem fs(pfs_path, false);
            const auto data = fs.read("资源/文本.txt");
            check(data && std::string(data->begin(), data->end()) == pfs_payload,
                  "read PFS entry under Chinese path");
            const std::string out_dir = nimbus::platform::join_path(base, "解压目录");
            check(oa::fs::extract_pfs_archive(pfs_path, out_dir) == 1, "extract PFS to Chinese dir");
            const auto ex = nimbus::platform::read_file(nimbus::platform::join_path(out_dir, "资源/文本.txt"));
            check(ex && std::string(ex->begin(), ex->end()) == pfs_payload,
                  "extracted PFS payload");
        }

        // --- WritableMount under a Chinese root ---
        const std::string save_root = nimbus::platform::join_path(base, "存档 根");
        {
            oa::fs::WritableMount wm(save_root);
            check(wm.valid(), "writable mount valid");
            const std::vector<uint8_t> bytes{1, 2, 3, 4};
            check(wm.write("save/槽位.dat", bytes), "writable mount write Chinese path");
            const auto back = wm.read("save/槽位.dat");
            check(back && *back == bytes, "writable mount read back");
            check(wm.exists("save/槽位.dat"), "writable mount exists");
            check(wm.modification_time("save/槽位.dat").has_value(), "writable mount mtime");
            check(wm.remove("save/槽位.dat"), "writable mount remove");
            check(!wm.remove("save/槽位.dat"), "writable mount second remove false");
        }

        // --- Lua io library through the save-root redirect ---
        {
            oa::runtime::LuaHost host;
            host.save_root = [save_root] { return save_root; };
            oa::runtime::LuaBridge eng(std::move(host));
            eng.run_code(R"(
local f, err = io.open("子目录/存档.txt", "w")
assert(f ~= nil, tostring(err))
assert(f:write("你好\nworld\n") == true)
assert(f:close() == true)

local r = io.open("子目录/存档.txt", "r")
assert(r ~= nil, tostring(err))
assert(r:read("*l") == "你好")
assert(r:read("*l") == "world")
assert(r:read("*l") == nil)
assert(r:read("*a") == "")
r:close()

local w = io.open("nums.txt", "wb")
assert(w ~= nil)
assert(w:write(12.5, ",", "abc"))
w:close()

local q = io.open("nums.txt", "rb")
assert(q:read("*n") == 12.5)
assert(q:read("*l") == ",abc")
q:seek("set", 0)
assert(q:read("*a") == "12.5,abc")
q:close()
assert(io.type(q) == "closed file")

local cnt = 0
for line in io.lines("子目录/存档.txt") do cnt = cnt + 1 end
assert(cnt == 2)

local g = io.open("子目录/存档.txt", "a")
assert(g and g:write("tail\n"))
g:close()
assert(io.type(io.stdout) == "file")
)", "unicode_io");
            const auto saved =
                nimbus::platform::read_file(nimbus::platform::join_path(save_root, "子目录/存档.txt"));
            const std::string expect = "你好\nworld\ntail\n";
            check(saved &&
                      std::string(saved->begin(), saved->end()) == expect,
                  "Lua io wrote Chinese save file");
            const auto nums = nimbus::platform::read_file(nimbus::platform::join_path(save_root, "nums.txt"));
            check(nums && std::string(nums->begin(), nums->end()) == "12.5,abc",
                  "Lua io binary file content");
        }
    } catch (const std::exception& ex) {
        std::fprintf(stderr, "EXC: %s\n", ex.what());
        remove_tree(base);
        return 1;
    }
    remove_tree(base);
    if (failures) {
        std::fprintf(stderr, "platform_file_test: %d failure(s)\n", failures);
        return 1;
    }
    std::printf("platform_file_test: all ok\n");
    return 0;
}
