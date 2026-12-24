// Engine-owned PFS/real-directory virtual file system (no PhysicsFS).
//
// Read-only sources can be a plain directory, a PFS archive (pf2/pf6/pf8,
// standalone sibling-volume chains, raw byte-split volumes), or an archive
// overlaid by the loose files in its parent directory (sidecar dir).
// Read-write saves go straight to a real directory root.
//
// All physical file/directory access goes through the shared platform file layer (UTF-8
// paths) so non-ASCII paths work everywhere; this file only parses indexes
// and resolves virtual paths.

#include "core/fs/vfs.h"

#include <algorithm>
#include <array>
#include <ctime>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "core/util/sha1.h"
#include "platform/PlatformFile.h"
#include "platform/PlatformInfo.h"

namespace oa::fs {

namespace {

// ---------------------------------------------------------------------------
// Small shared helpers
// ---------------------------------------------------------------------------

constexpr size_t kPfsHeaderSize = 11; // 'pf' + version + index_size u32le + file_count u32le

uint32_t read_u32le(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) | (uint32_t(p[2]) << 16) |
           (uint32_t(p[3]) << 24);
}

std::string ascii_lower(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        if (c >= 'A' && c <= 'Z') c = char(c - 'A' + 'a');
    }
    return out;
}

std::optional<std::vector<uint8_t>> read_file_range(const std::string& path,
                                                    uint64_t offset, size_t len) {
    if (!nimbus::platform::is_file(path)) return std::nullopt;
    nimbus::platform::File f = nimbus::platform::File::open_read(path);
    if (!f) return std::nullopt;
    const int64_t length = f.size();
    if (length < 0) return std::nullopt;
    if (offset >= uint64_t(length)) { // at/past EOF: empty range, no error
        return std::vector<uint8_t>{};
    }
    const uint64_t avail = uint64_t(length) - offset;
    len = size_t(std::min<uint64_t>(len, avail));
    if (len > 0) {
        if (f.seek(int64_t(offset)) != int64_t(offset)) return std::nullopt;
    }
    std::vector<uint8_t> data(len);
    if (len > 0) {
        const size_t got = f.read(data.data(), len);
        data.resize(got); // EOF tail: return the bytes we actually got
    }
    return data;
}

// ---------------------------------------------------------------------------
// PFS index model + parsing
// ---------------------------------------------------------------------------

struct ParsedEntry {
    std::string path; // as stored
    uint32_t reserved = 0;
    uint32_t offset = 0;
    uint32_t size = 0;
    bool is_dir = false; // stored path ends with a separator (dir record)
};

struct ParsedArchive {
    char version = '6';
    uint32_t index_size = 0;
    std::vector<ParsedEntry> entries;
    std::vector<uint8_t> xor_key; // pf8 only (20 bytes)
};

template <typename Reader>
ParsedArchive parse_index(Reader& src) {
    uint8_t head[kPfsHeaderSize];
    src.read_at(0, head, kPfsHeaderSize);
    if (head[0] != 'p' || head[1] != 'f') {
        throw std::runtime_error("not a PFS archive (magic mismatch)");
    }
    ParsedArchive out;
    const char v = char(head[2]);
    if (v != '2' && v != '6' && v != '8') {
        throw std::runtime_error(std::string("unsupported PFS version byte: ") + v);
    }
    out.version = v;
    out.index_size = read_u32le(head + 3);
    const uint32_t file_count = read_u32le(head + 7);

    uint64_t pos = kPfsHeaderSize;
    out.entries.reserve(file_count);
    for (uint32_t i = 0; i < file_count; ++i) {
        uint8_t len_bytes[4];
        src.read_at(pos, len_bytes, 4);
        pos += 4;
        const uint32_t path_len = read_u32le(len_bytes);
        if (path_len > 16 * 1024 * 1024) {
            throw std::runtime_error("corrupt PFS index (path length " +
                                     std::to_string(path_len) + ")");
        }
        ParsedEntry e;
        e.path.assign(path_len, '\0');
        if (path_len > 0) {
            src.read_at(pos, e.path.data(), path_len);
            pos += path_len;
        }
        uint8_t rest[12];
        src.read_at(pos, rest, 12);
        pos += 12;
        e.reserved = read_u32le(rest);
        e.offset = read_u32le(rest + 4);
        e.size = read_u32le(rest + 8);
        if (!e.path.empty() && (e.path.back() == '\\' || e.path.back() == '/')) {
            e.is_dir = true;
        }
        out.entries.push_back(std::move(e));
    }
    if (out.version == '8') {
        // XOR key = SHA1(file bytes [7, 7 + index_size)).
        std::vector<uint8_t> index_data(out.index_size);
        src.read_at(kPfsHeaderSize - 4, index_data.data(), index_data.size());
        const oa::util::Sha1Digest d =
            oa::util::sha1_of(index_data.data(), index_data.size());
        out.xor_key.assign(d.begin(), d.end());
    }
    return out;
}

// ---------------------------------------------------------------------------
// Multi-file container over real volume files (volume concatenation)
// ---------------------------------------------------------------------------

// 64 位文件句柄：走共享平台文件层的 64 位偏移（>2GB 的包可正常读）。
// 共享句柄带互斥锁：解码线程可能并发读同一层。
class VolumeHandle {
public:
    explicit VolumeHandle(const std::string& path)
        : path_(path), f_(nimbus::platform::File::open_read(path)) {
        if (!f_) throw std::runtime_error("cannot open PFS volume: " + path);
        const int64_t end = f_.size();
        if (end <= 0) throw std::runtime_error("empty PFS volume: " + path);
        size_ = uint64_t(end);
    }
    VolumeHandle(const VolumeHandle&) = delete;
    VolumeHandle& operator=(const VolumeHandle&) = delete;

    uint64_t size() const { return size_; }

    void read_at(uint64_t pos, void* buf, size_t len) const {
        std::lock_guard<std::mutex> lock(mu_);
        if (f_.seek(int64_t(pos)) != int64_t(pos))
            throw std::runtime_error("seek failed in PFS volume " + path_);
        if (!f_.read_exact(buf, len))
            throw std::runtime_error("short read from PFS volume " + path_);
    }

private:
    std::string path_;
    mutable nimbus::platform::File f_;
    uint64_t size_ = 0;
    mutable std::mutex mu_;
};

class FileSet {
public:
    explicit FileSet(const std::vector<std::string>& paths) {
        for (const auto& p : paths) {
            auto f = std::make_unique<VolumeHandle>(p);
            specs_.push_back(VolumeFile{p, f->size()});
            handles_.push_back(std::move(f));
        }
    }
    FileSet(const FileSet&) = delete;
    FileSet& operator=(const FileSet&) = delete;

    uint64_t total_size() const {
        uint64_t t = 0;
        for (const auto& v : specs_) t += v.size;
        return t;
    }

    void read_at(uint64_t pos, void* buf, size_t len) const {
        uint8_t* out = static_cast<uint8_t*>(buf);
        uint64_t global = pos;
        for (size_t i = 0; i < specs_.size(); ++i) {
            if (global >= specs_[i].size) {
                global -= specs_[i].size;
                continue;
            }
            const size_t avail = size_t(specs_[i].size - global);
            const size_t take = std::min(len, avail);
            handles_[i]->read_at(global, out, take);
            out += take;
            len -= take;
            global = 0;
            if (len == 0) return;
        }
        if (len != 0) throw std::runtime_error("read past end of PFS archive");
    }

private:
    struct VolumeFile {
        std::string path;
        uint64_t size = 0;
    };
    std::vector<VolumeFile> specs_;
    std::vector<std::unique_ptr<VolumeHandle>> handles_;
};

// ---------------------------------------------------------------------------
// PFS mount layer (index + precomputed virtual directory tree)
// ---------------------------------------------------------------------------

struct PfsLayer {
    struct Child {
        std::string name; // normalized (ASCII lowercase) leaf name
        bool is_dir = false;
    };

    std::shared_ptr<FileSet> files;
    ParsedArchive data;
    std::map<std::string, size_t> by_index; // normalized path -> entry index
    std::set<std::string> dirs;             // normalized dirs (implicit + records)
    // normalized dir path ("" = root) -> normalized child name -> child
    std::map<std::string, std::map<std::string, Child>> children;
};

PfsLayer build_pfs_layer(const std::vector<std::string>& paths) {
    PfsLayer out;
    out.files = std::make_shared<FileSet>(paths);
    out.data = parse_index(*out.files);

    for (size_t i = 0; i < out.data.entries.size(); ++i) {
        const ParsedEntry& e = out.data.entries[i];
        if (e.path.empty()) continue;
        const std::string n = normalize_path(e.path);
        if (n.empty()) continue;
        out.by_index.emplace(n, i);
        // Every proper prefix of an entry path is an implicit directory.
        for (size_t pos = n.find('/'); pos != std::string::npos;
             pos = n.find('/', pos + 1)) {
            const std::string prefix = n.substr(0, pos);
            if (!prefix.empty()) out.dirs.insert(prefix);
        }
        if (e.is_dir) out.dirs.insert(n);
        const size_t slash = n.rfind('/');
        const std::string parent =
            slash == std::string::npos ? std::string() : n.substr(0, slash);
        const std::string leaf =
            slash == std::string::npos ? n : n.substr(slash + 1);
        if (!leaf.empty()) {
            out.children[parent].emplace(leaf, PfsLayer::Child{leaf, e.is_dir});
        }
    }
    // Register every directory (implicit or explicit) as a traversable child.
    for (const std::string& d : out.dirs) {
        const size_t slash = d.rfind('/');
        const std::string parent =
            slash == std::string::npos ? std::string() : d.substr(0, slash);
        const std::string leaf = slash == std::string::npos ? d : d.substr(slash + 1);
        if (!leaf.empty()) {
            out.children[parent].emplace(leaf, PfsLayer::Child{leaf, true});
        }
    }
    return out;
}

// ---------------------------------------------------------------------------
// Real-directory mount layer (cached, ASCII case-insensitive lookup)
// ---------------------------------------------------------------------------

struct DirLayer {
    struct Kid {
        std::string name; // original-case UTF-8 file name
        bool is_dir = false;
        std::string path; // full UTF-8 path
    };
    struct Listing {
        std::map<std::string, Kid> kids; // ASCII-lower name -> child
    };

    std::string root;
    mutable std::map<std::string, Listing> cache; // normalized dir path -> listing

    const Listing& listing(const std::string& norm, const std::string& actual) const {
        const auto it = cache.find(norm);
        if (it != cache.end()) return it->second;
        Listing l;
        nimbus::platform::list_directory(actual, [&](const nimbus::platform::DirEntry& e) {
            std::string low = ascii_lower(e.name);
            l.kids.emplace(std::move(low), Kid{e.name, e.is_dir, e.path});
        });
        return cache.emplace(norm, std::move(l)).first->second;
    }

    struct Located {
        std::string path;
        bool is_dir = false;
    };

    /// Resolve lowercase components under this layer's root.
    std::optional<Located> locate(const std::vector<std::string>& comps) const {
        std::string cur = root;
        std::string norm;
        bool is_dir = true;
        for (const std::string& comp : comps) {
            const Listing& lst = listing(norm, cur);
            const auto it = lst.kids.find(comp);
            if (it == lst.kids.end()) return std::nullopt;
            cur = it->second.path;
            is_dir = it->second.is_dir;
            norm = norm.empty() ? comp : norm + "/" + comp;
        }
        return Located{cur, is_dir};
    }
};

// ---------------------------------------------------------------------------
// Mount layer wrapper
// ---------------------------------------------------------------------------

struct Layer {
    bool is_dir = false;
    std::unique_ptr<DirLayer> dir;
    std::unique_ptr<PfsLayer> pfs;
};

// ---------------------------------------------------------------------------
// Source planning: classify a PFS path into mountable container(s)
// ---------------------------------------------------------------------------

/// Discover sibling parts <base>.NNN (three digits) present next to the archive. Presence-based: a missing middle number does NOT stop the scan.
std::vector<std::string> sibling_volumes(const std::string& base_path) {
    std::vector<std::string> out;
    const std::string stem = nimbus::platform::filename(base_path);
    std::string dir = nimbus::platform::parent_path(base_path);
    if (dir.empty()) dir = ".";
    std::vector<uint32_t> nums;
    nimbus::platform::list_directory(dir, [&](const nimbus::platform::DirEntry& e) {
        if (e.is_dir) return;
        const std::string& fn = e.name;
        if (fn.size() != stem.size() + 4) return;
        if (fn.compare(0, stem.size(), stem) != 0 || fn[stem.size()] != '.') return;
        const char* s = fn.c_str() + stem.size() + 1;
        if (s[0] < '0' || s[0] > '9' || s[1] < '0' || s[1] > '9' || s[2] < '0' ||
            s[2] > '9') return;
        nums.push_back(uint32_t((s[0] - '0') * 100 + (s[1] - '0') * 10 + (s[2] - '0')));
    });
    if (nums.empty()) return out;
    std::sort(nums.begin(), nums.end());
    for (const uint32_t n : nums) {
        const char suffix[5] = {'.', char('0' + n / 100), char('0' + (n / 10) % 10),
                                char('0' + n % 10), '\0'};
        out.push_back(nimbus::platform::join_path(dir, stem + suffix));
    }
    return out;
}

ParsedArchive parse_container(const std::vector<std::string>& paths) {
    FileSet files(paths);
    return parse_index(files);
}

bool is_standalone_pack(const std::string& p) {
    try {
        const ParsedArchive a = parse_container({p});
        FileSet f({p});
        const uint64_t total = f.total_size();
        for (const auto& e : a.entries) {
            if (uint64_t(e.offset) + e.size > total) return false;
        }
        return true;
    } catch (const std::exception&) {
        return false;
    }
}

/// Classify one PFS source: mount order is lowest priority first.
struct PlannedSource {
    std::vector<std::vector<std::string>> containers;
    ParsedArchive meta; // base (chain) or merged (raw split) index
};

PlannedSource plan_pfs_source(const std::string& path) {
    PlannedSource plan;
    const std::vector<std::string> siblings = sibling_volumes(path);
    if (siblings.empty()) {
        plan.containers.push_back({path});
        plan.meta = parse_container(plan.containers.back());
        return plan;
    }
    // Standalone chain? Every sibling must be a complete pack and the base
    // must hold its own whole index + payloads.
    bool chain = true;
    for (const auto& s : siblings) {
        if (!is_standalone_pack(s)) {
            chain = false;
            break;
        }
    }
    if (chain) {
        try {
            ParsedArchive base = parse_container({path});
            FileSet f({path});
            const uint64_t base_size = f.total_size();
            for (const auto& e : base.entries) {
                if (uint64_t(e.offset) + e.size > base_size) {
                    chain = false;
                    break;
                }
            }
            if (chain) {
                plan.containers.push_back({path});
                for (const auto& s : siblings) plan.containers.push_back({s});
                plan.meta = std::move(base);
                return plan;
            }
        } catch (const std::exception&) {
            chain = false;
        }
    }
    // Raw byte split: base + every sibling concatenated.
    std::vector<std::string> merged{path};
    merged.insert(merged.end(), siblings.begin(), siblings.end());
    plan.containers.push_back(std::move(merged));
    plan.meta = parse_container(plan.containers.back());
    return plan;
}

} // namespace

// ---------------------------------------------------------------------------
// oa::fs public metadata / extraction helpers
// ---------------------------------------------------------------------------

std::string normalize_path(std::string_view path) {
    std::string out = ascii_lower(path);
    for (char& c : out) {
        if (c == '\\') c = '/';
    }
    // Directory entries "dir\\" and queries "dir" are equal.
    if (out.size() > 1 && out.back() == '/') out.pop_back();
    return out;
}

PfsInfo scan_pfs_file(const std::string& path) {
    const PlannedSource plan = plan_pfs_source(path);
    PfsInfo out;
    out.version = plan.meta.version;
    out.index_size = plan.meta.index_size;
    // Standalone chain reports the base container; raw splits merge volumes.
    FileSet f(plan.containers[0]);
    out.total_size = f.total_size();
    out.entries.reserve(plan.meta.entries.size());
    for (const auto& e : plan.meta.entries) {
        PfsEntryInfo info;
        info.path = e.path;
        info.reserved = e.reserved;
        info.offset = e.offset;
        info.size = e.size;
        out.entries.push_back(std::move(info));
    }
    return out;
}

size_t extract_pfs_archive(const std::string& archive_path, const std::string& dir,
                           const std::function<bool(const PfsEntryInfo&)>& filter) {
    // `dir` and entry paths are UTF-8; the platform file layer converts them to native paths.
    if (!nimbus::platform::create_directories(dir)) {
        throw std::runtime_error("extract: cannot create output directory: " + dir + " (" +
                                 nimbus::platform::last_error() + ")");
    }
    const PfsInfo info = scan_pfs_file(archive_path);
    VfsFileSystem fs(archive_path, false);
    size_t written = 0;
    for (const auto& e : info.entries) {
        if (e.path.empty() || e.path.back() == '\\' || e.path.back() == '/') continue;
        if (filter && !filter(e)) continue;
        std::string rel;
        rel.reserve(e.path.size());
        for (const char c : e.path) rel.push_back(c == '\\' ? '/' : c);
        const std::optional<std::vector<uint8_t>> data = fs.read(rel);
        if (!data) throw std::runtime_error("extract: unreadable entry: " + rel);
        const std::string out_label = nimbus::platform::join_path(dir, rel);
        // Index paths are relative; strip any leading root / drive prefix so
        // an absolute-looking entry can never escape below `dir`.
        size_t start = 0;
        while (start < rel.size() && (rel[start] == '/' || rel[start] == '\\')) ++start;
        if (start + 1 < rel.size() &&
            ((rel[start] >= 'A' && rel[start] <= 'Z') ||
             (rel[start] >= 'a' && rel[start] <= 'z')) &&
            rel[start + 1] == ':') {
            start += 2;
            while (start < rel.size() && (rel[start] == '/' || rel[start] == '\\')) ++start;
        }
        const std::string safe_rel = rel.substr(start);
        const std::string out = nimbus::platform::join_path(dir, safe_rel);
        const std::string parent = nimbus::platform::parent_path(out);
        if (!parent.empty() && !nimbus::platform::create_directories(parent)) {
            throw std::runtime_error("extract: cannot create output dir: " + parent + " (" +
                                     nimbus::platform::last_error() + ")");
        }
        if (!nimbus::platform::write_file(out, *data)) {
            throw std::runtime_error("extract: cannot write output: " + out_label + " (" +
                                     nimbus::platform::last_error() + ")");
        }
        ++written;
    }
    return written;
}

// ---------------------------------------------------------------------------
// VfsFileSystem
// ---------------------------------------------------------------------------

struct VfsFileSystem::Impl {
    struct Resolved {
        bool is_dir = false;
        std::string norm;                 // normalized virtual path ("" root)
        std::vector<std::string> comps;   // normalized components
        bool from_dir = false;            // real directory file/dir
        std::string dir_path;             // valid when from_dir
        const PfsLayer* pfs = nullptr;    // valid when !from_dir && !is_dir
        size_t entry_index = 0;
    };

    std::string kind; // "dir" | "pfs" | "pfs+dir"
    std::vector<Layer> layers; // highest search priority first
    mutable std::mutex mu;     // guards DirLayer caches / resolution

    static std::optional<std::vector<std::string>> split_components(std::string_view rel) {
        std::vector<std::string> comps;
        std::string cur;
        for (const char c : rel) {
            if (c == '/' || c == '\\') {
                if (!cur.empty()) {
                    comps.push_back(ascii_lower(cur));
                    cur.clear();
                }
            } else {
                cur.push_back(c);
            }
        }
        if (!cur.empty()) comps.push_back(ascii_lower(cur));
        for (const auto& c : comps) {
            if (c == "." || c == "..") return std::nullopt;
        }
        return comps;
    }

    std::optional<Resolved> resolve_locked(std::string_view path) const {
        const auto comps = split_components(path);
        if (!comps) return std::nullopt;

        std::string norm;
        std::vector<std::string> prefix;
        for (const std::string& comp : *comps) {
            bool found = false;
            for (const Layer& layer : layers) {
                if (layer.is_dir) {
                    std::vector<std::string> test = prefix;
                    test.push_back(comp);
                    if (layer.dir->locate(test)) {
                        found = true;
                        break;
                    }
                } else {
                    const auto it = layer.pfs->children.find(norm);
                    if (it != layer.pfs->children.end() &&
                        it->second.find(comp) != it->second.end()) {
                        found = true;
                        break;
                    }
                }
            }
            if (!found) return std::nullopt;
            prefix.push_back(comp);
            norm = norm.empty() ? comp : norm + "/" + comp;
        }

        // The highest-priority layer containing the full path decides its type.
        for (const Layer& layer : layers) {
            if (layer.is_dir) {
                if (const auto loc = layer.dir->locate(*comps)) {
                    Resolved r;
                    r.is_dir = loc->is_dir;
                    r.norm = norm;
                    r.comps = *comps;
                    r.from_dir = true;
                    r.dir_path = loc->path;
                    return r;
                }
            } else {
                const PfsLayer& p = *layer.pfs;
                if (norm.empty()) { // archive root
                    Resolved r;
                    r.is_dir = true;
                    r.norm = norm;
                    r.comps = *comps;
                    return r;
                }
                const auto it = p.by_index.find(norm);
                if (it != p.by_index.end()) {
                    const ParsedEntry& e = p.data.entries[it->second];
                    Resolved r;
                    r.is_dir = e.is_dir;
                    r.norm = norm;
                    r.comps = *comps;
                    r.from_dir = false;
                    r.pfs = &p;
                    r.entry_index = it->second;
                    return r;
                }
                if (p.dirs.find(norm) != p.dirs.end()) {
                    Resolved r;
                    r.is_dir = true;
                    r.norm = norm;
                    r.comps = *comps;
                    return r;
                }
            }
        }
        return std::nullopt;
    }
};

VfsFileSystem::VfsFileSystem(std::string source_path, bool sidecar_dir)
    : d_(new Impl()) {
    while (source_path.size() > 1 &&
           (source_path.back() == '/' || source_path.back() == '\\')) {
        source_path.pop_back();
    }
    auto add_dir_layer = [this](const std::string& root) {
        Layer l;
        l.is_dir = true;
        l.dir = std::make_unique<DirLayer>();
        l.dir->root = root;
        d_->layers.push_back(std::move(l));
    };
    try {
        if (nimbus::platform::is_dir(source_path)) {
            add_dir_layer(source_path);
            d_->kind = "dir";
            return;
        }
        const std::string parent = nimbus::platform::parent_path(source_path);
        const bool have_sidecar = sidecar_dir && !parent.empty() && nimbus::platform::is_dir(parent);
        const PlannedSource plan = plan_pfs_source(source_path);
        // Sidecar loose files outrank every container; later chain volumes
        // outrank earlier ones (search priority = highest first).
        if (have_sidecar) add_dir_layer(parent);
        for (size_t i = plan.containers.size(); i-- > 0;) {
            Layer l;
            l.is_dir = false;
            l.pfs = std::make_unique<PfsLayer>(build_pfs_layer(plan.containers[i]));
            d_->layers.push_back(std::move(l));
        }
        d_->kind = have_sidecar ? "pfs+dir" : "pfs";
    } catch (...) {
        d_.reset();
        throw;
    }
}

VfsFileSystem::~VfsFileSystem() = default;

std::optional<std::vector<uint8_t>> VfsFileSystem::read(std::string_view path) const {
    Impl::Resolved r;
    {
        std::lock_guard<std::mutex> lock(d_->mu);
        const auto opt = d_->resolve_locked(path);
        if (!opt) return std::nullopt;
        r = *opt;
    }
    if (r.is_dir) return std::nullopt;
    if (r.from_dir) {
        return nimbus::platform::read_file(r.dir_path);
    }
    const PfsLayer& p = *r.pfs;
    const ParsedEntry& e = p.data.entries[r.entry_index];
    if (e.offset == 0) return std::nullopt; // dir markers / unopenable entries
    std::vector<uint8_t> data(e.size);
    if (e.size > 0) {
        try {
            p.files->read_at(uint64_t(e.offset), data.data(), data.size());
        } catch (const std::exception&) {
            return std::nullopt;
        }
        const auto& key = p.data.xor_key;
        if (!key.empty()) {
            for (size_t i = 0; i < data.size(); ++i) {
                data[i] ^= key[i % key.size()];
            }
        }
    }
    return data;
}

std::optional<std::vector<uint8_t>> VfsFileSystem::read_range(std::string_view path,
                                                              uint64_t offset,
                                                              size_t len) const {
    Impl::Resolved r;
    {
        std::lock_guard<std::mutex> lock(d_->mu);
        const auto opt = d_->resolve_locked(path);
        if (!opt) return std::nullopt;
        r = *opt;
    }
    if (r.is_dir) return std::nullopt;
    if (r.from_dir) {
        return read_file_range(r.dir_path, offset, len);
    }
    const PfsLayer& p = *r.pfs;
    const ParsedEntry& e = p.data.entries[r.entry_index];
    if (e.offset == 0) return std::nullopt;
    const uint64_t length = e.size;
    if (offset >= length) { // at/past EOF: empty range, no error
        return std::vector<uint8_t>{};
    }
    const size_t take = size_t(std::min<uint64_t>(len, length - offset));
    std::vector<uint8_t> data(take);
    if (take > 0) {
        try {
            p.files->read_at(uint64_t(e.offset) + offset, data.data(), take);
        } catch (const std::exception&) {
            data.clear(); // EOF/error tail: return the bytes we actually got
            return data;
        }
        const auto& key = p.data.xor_key;
        if (!key.empty()) {
            // pf8 XOR: the key phase runs over the payload offset.
            const size_t phase = size_t(offset % key.size());
            for (size_t i = 0; i < take; ++i) {
                data[i] ^= key[(phase + i) % key.size()];
            }
        }
    }
    return data;
}

bool VfsFileSystem::exists(std::string_view path) const {
    std::lock_guard<std::mutex> lock(d_->mu);
    return d_->resolve_locked(path).has_value();
}

std::optional<std::vector<std::string>> VfsFileSystem::list(std::string_view dir) const {
    std::lock_guard<std::mutex> lock(d_->mu);
    const auto r = d_->resolve_locked(dir);
    if (!r) return std::nullopt;
    if (!r->is_dir) return std::vector<std::string>{};

    std::map<std::string, PfsLayer::Child> merged; // lower name -> winning child
    for (const Layer& layer : d_->layers) {
        if (layer.is_dir) {
            const auto loc = layer.dir->locate(r->comps);
            if (!loc || !loc->is_dir) continue;
            const auto& lst = layer.dir->listing(r->norm, loc->path);
            for (const auto& [low, kid] : lst.kids) {
                merged.emplace(low, PfsLayer::Child{kid.name, kid.is_dir});
            }
        } else {
            const PfsLayer& p = *layer.pfs;
            if (!r->norm.empty() && p.dirs.find(r->norm) == p.dirs.end()) continue;
            const auto it = p.children.find(r->norm);
            if (it == p.children.end()) continue;
            for (const auto& [low, child] : it->second) merged.emplace(low, child);
        }
    }
    // Contract: direct FILE children only (directories are not listed).
    std::set<std::string> names;
    for (const auto& [low, child] : merged) {
        if (!child.is_dir) names.insert(child.name);
    }
    return std::vector<std::string>(names.begin(), names.end());
}

const char* VfsFileSystem::kind() const { return d_->kind.c_str(); }

// ---------------------------------------------------------------------------
// WritableMount (read-write category: saves / file API)
// ---------------------------------------------------------------------------

struct WritableMount::Impl {
    std::string root;
};

WritableMount::WritableMount(std::string real_root) : root_(std::move(real_root)) {
    if (root_.empty()) return; // inert store
    if (!nimbus::platform::create_directories(root_) || !nimbus::platform::is_dir(root_)) {
        root_.clear();
        return;
    }
    d_ = std::make_unique<Impl>();
    d_->root = root_;
}

WritableMount::~WritableMount() = default;

bool WritableMount::valid() const { return d_ != nullptr && !root_.empty(); }

namespace {

bool rel_clean(std::string_view rel) {
    if (rel.empty() || rel.front() == '/' || rel.front() == '\\') return false;
    size_t start = 0;
    while (start <= rel.size()) {
        const size_t sep = rel.find_first_of("/\\", start);
        const std::string_view seg =
            rel.substr(start, sep == std::string_view::npos ? std::string_view::npos
                                                            : sep - start);
        if (seg == "..") return false;
        if (sep == std::string_view::npos) break;
        start = sep + 1;
    }
    return true;
}

std::optional<std::array<int64_t, 6>> calendar_of(int64_t secs) {
    if (secs < 0) return std::nullopt;
    const nimbus::platform::LocalTime tm = nimbus::platform::local_time(secs);
    std::array<int64_t, 6> out;
    out[0] = tm.year;
    out[1] = tm.month;
    out[2] = tm.day;
    out[3] = tm.hour;
    out[4] = tm.minute;
    out[5] = tm.second;
    return out;
}

} // namespace

bool WritableMount::write(const std::string& rel_path,
                          const std::vector<uint8_t>& data) {
    if (!valid() || !rel_clean(rel_path)) return false;
    const std::string full = nimbus::platform::join_path(d_->root, rel_path);
    const std::string parent = nimbus::platform::parent_path(full);
    if (!parent.empty() && !nimbus::platform::create_directories(parent)) return false;
    return nimbus::platform::write_file(full, data);
}

std::optional<std::vector<uint8_t>> WritableMount::read(
    const std::string& rel_path) const {
    if (!valid() || !rel_clean(rel_path)) return std::nullopt;
    return nimbus::platform::read_file(nimbus::platform::join_path(d_->root, rel_path));
}

bool WritableMount::remove(const std::string& rel_path) {
    if (!valid() || !rel_clean(rel_path)) return false;
    return nimbus::platform::remove_path(nimbus::platform::join_path(d_->root, rel_path));
}

bool WritableMount::exists(const std::string& rel_path) const {
    if (!valid() || !rel_clean(rel_path)) return false;
    return nimbus::platform::exists(nimbus::platform::join_path(d_->root, rel_path));
}

std::optional<std::array<int64_t, 6>> WritableMount::modification_time(
    const std::string& rel_path) const {
    if (!valid() || !rel_clean(rel_path)) return std::nullopt;
    const auto info = nimbus::platform::path_info(nimbus::platform::join_path(d_->root, rel_path));
    if (!info) return std::nullopt;
    return calendar_of(info->modify_time_secs);
}

} // namespace oa::fs
