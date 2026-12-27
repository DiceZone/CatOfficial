#pragma once

// NapCat 流式文件传输（6 个动作）与本地临时文件管理：
//   1. upload_file_stream         分块上传（<=10MB 内存 / >10MB 磁盘、100MB 内存上限、SHA-256 校验、保留期清理）
//   2. download_file_stream       分块下载（file_info -> N*file_chunk -> file_complete）
//   3. download_file_image_stream 图片分块下载（附 PNG/JPEG/GIF/WebP/BMP 宽高解析）
//   4. download_file_record_stream 语音分块下载（校验 out_format 并附在 file_info）
//   5. test_download_stream       测试下载流（10 个 data_chunk，可选触发测试错误）
//   6. clean_stream_temp_file     清理当前机器人临时目录（普通动作，返回 void）

#include "http.h"
#include "imagecache.h"
#include "paths.h"
#include "store.h"

#include <nlohmann/json.hpp>
#include <openssl/evp.h>
#include <openssl/rand.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace catofficial::app::stream {
using json = nlohmann::json;

inline constexpr int64_t kStreamTimeoutMs = 10 * 60 * 1000;
inline constexpr std::size_t kMemoryThresholdBytes = 10u * 1024u * 1024u;
inline constexpr std::size_t kMemoryLimitBytes = 100u * 1024u * 1024u;
inline constexpr std::size_t kDefaultChunkSize = 64u * 1024u;
inline constexpr std::size_t kMaxDownloadBytes = 100u * 1024u * 1024u;
inline constexpr std::size_t kMaxChunkSize = 8u * 1024u * 1024u;
inline constexpr int64_t kMaxUploadChunks = 100000;

inline bool isValidAudioOutFormat(const std::string& fmt) {
    static const std::set<std::string> kAllowed{"mp3", "amr", "wma", "m4a", "spx", "ogg", "wav", "flac"};
    return kAllowed.count(fmt) > 0;
}

inline std::string randomHex(std::size_t bytes = 12) {
    std::vector<unsigned char> buf(bytes, 0);
    if (RAND_bytes(buf.data(), static_cast<int>(bytes)) != 1) {
        const auto now = std::chrono::steady_clock::now().time_since_epoch().count();
        for (std::size_t i = 0; i < bytes; ++i) buf[i] = static_cast<unsigned char>((now >> ((i % 8) * 8)) ^ (i * 31));
    }
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(bytes * 2);
    for (unsigned char c : buf) { out += kHex[c >> 4]; out += kHex[c & 15]; }
    return out;
}

inline std::string digestHex(const std::string& data, const EVP_MD* md) {
    EVP_MD_CTX* ctx = EVP_MD_CTX_new();
    if (!ctx) return {};
    unsigned char buf[EVP_MAX_MD_SIZE];
    unsigned int len = 0;
    const bool ok = EVP_DigestInit_ex(ctx, md, nullptr) == 1
        && EVP_DigestUpdate(ctx, data.data(), data.size()) == 1
        && EVP_DigestFinal_ex(ctx, buf, &len) == 1;
    EVP_MD_CTX_free(ctx);
    if (!ok) return {};
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (unsigned int i = 0; i < len; ++i) { out += kHex[buf[i] >> 4]; out += kHex[buf[i] & 15]; }
    return out;
}

inline std::string sha256Hex(const std::string& data) { return digestHex(data, EVP_sha256()); }
inline std::string md5Hex(const std::string& data) { return digestHex(data, EVP_md5()); }

inline std::string base64Encode(const unsigned char* data, std::size_t len) {
    static constexpr char kTable[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((len + 2) / 3) * 4);
    for (std::size_t i = 0; i < len; i += 3) {
        const uint32_t b0 = data[i];
        const uint32_t b1 = i + 1 < len ? data[i + 1] : 0;
        const uint32_t b2 = i + 2 < len ? data[i + 2] : 0;
        const uint32_t triple = (b0 << 16) | (b1 << 8) | b2;
        out += kTable[(triple >> 18) & 0x3F];
        out += kTable[(triple >> 12) & 0x3F];
        out += (i + 1 < len) ? kTable[(triple >> 6) & 0x3F] : '=';
        out += (i + 2 < len) ? kTable[triple & 0x3F] : '=';
    }
    return out;
}

inline std::string base64Encode(std::string_view data) {
    return base64Encode(reinterpret_cast<const unsigned char*>(data.data()), data.size());
}

inline std::string base64Decode(std::string_view input) {
    static const auto kDec = [] {
        std::array<int8_t, 256> t;
        t.fill(-1);
        for (int i = 0; i < 26; ++i) t[static_cast<unsigned char>('A' + i)] = static_cast<int8_t>(i);
        for (int i = 0; i < 26; ++i) t[static_cast<unsigned char>('a' + i)] = static_cast<int8_t>(26 + i);
        for (int i = 0; i < 10; ++i) t[static_cast<unsigned char>('0' + i)] = static_cast<int8_t>(52 + i);
        t[static_cast<unsigned char>('+')] = 62;
        t[static_cast<unsigned char>('/')] = 63;
        t[static_cast<unsigned char>('-')] = 62; // URL-safe 兼容
        t[static_cast<unsigned char>('_')] = 63;
        return t;
    }();
    std::string out;
    out.reserve((input.size() * 3) / 4);
    uint32_t val = 0;
    int valb = -8;
    for (unsigned char c : input) {
        if (c == '=') break;
        const int8_t d = kDec[c];
        if (d < 0) continue; // 跳过空白
        val = (val << 6) | static_cast<uint32_t>(d);
        valb += 6;
        if (valb >= 0) {
            out.push_back(static_cast<char>((val >> valb) & 0xFF));
            valb -= 8;
        }
    }
    return out;
}

/// 清理为安全的单段文件名（拒绝路径穿越与控制字符）。
inline std::string sanitizeFilename(std::string_view raw, const std::string& fallbackPrefix = "upload_") {
    std::string name;
    // 只取最后一段路径名
    const auto slash = raw.find_last_of("/\\");
    const std::string_view leaf = slash == std::string_view::npos ? raw : raw.substr(slash + 1);
    name.reserve(leaf.size());
    for (unsigned char c : leaf) {
        if (c < 0x20 || c == 0x7F || c == ':' || c == '*' || c == '?' || c == '"' || c == '<' || c == '>' || c == '|')
            name += '_';
        else
            name += static_cast<char>(c);
    }
    while (!name.empty() && (name.front() == '.' || name.front() == ' ')) name.erase(name.begin());
    while (!name.empty() && name.back() == ' ') name.pop_back();
    if (name.empty() || name == "." || name == ".." || name.find("..") != std::string::npos)
        return fallbackPrefix + randomHex(8);
    if (name.size() > 180) {
        std::size_t end = 180;
        while (end > 0 && (static_cast<unsigned char>(name[end]) & 0xC0) == 0x80) --end;   // 不切断多字节字符
        name.resize(end);
    }
    return name;
}

inline std::string sanitizeToken(std::string_view raw) {
    std::string out;
    for (unsigned char c : raw) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' || c == '_')
            out += static_cast<char>(c);
        else
            out += '_';
    }
    if (out.empty()) out = "default";
    if (out.size() > 64) out.resize(64);
    return out;
}

/// 解析常见图片头（PNG / JPEG / GIF / WebP / BMP）的宽高，失败返回 {0, 0}。
inline std::pair<int, int> parseImageDimensions(const std::filesystem::path& path) {
    std::ifstream in(path, std::ios::binary);
    if (!in) return {0, 0};
    std::vector<unsigned char> buf(65536);
    in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(buf.size()));
    const auto n = static_cast<std::size_t>(in.gcount());
    buf.resize(n);
    if (n < 10) return {0, 0};

    auto u16be = [&](std::size_t i) -> int { return (static_cast<int>(buf[i]) << 8) | static_cast<int>(buf[i + 1]); };
    auto u16le = [&](std::size_t i) -> int { return static_cast<int>(buf[i]) | (static_cast<int>(buf[i + 1]) << 8); };
    auto u32be = [&](std::size_t i) -> int {
        return static_cast<int>((static_cast<uint32_t>(buf[i]) << 24) | (static_cast<uint32_t>(buf[i + 1]) << 16)
                                | (static_cast<uint32_t>(buf[i + 2]) << 8) | static_cast<uint32_t>(buf[i + 3]));
    };
    auto i32le = [&](std::size_t i) -> int {
        const uint32_t u = static_cast<uint32_t>(buf[i]) | (static_cast<uint32_t>(buf[i + 1]) << 8)
            | (static_cast<uint32_t>(buf[i + 2]) << 16) | (static_cast<uint32_t>(buf[i + 3]) << 24);
        return static_cast<int>(static_cast<int32_t>(u));
    };

    // PNG: 89 50 4E 47 0D 0A 1A 0A, IHDR width@16 height@20
    if (n >= 24 && buf[0] == 0x89 && buf[1] == 'P' && buf[2] == 'N' && buf[3] == 'G'
        && buf[4] == 0x0D && buf[5] == 0x0A && buf[6] == 0x1A && buf[7] == 0x0A) {
        return {u32be(16), u32be(20)};
    }
    // GIF: GIF87a / GIF89a, width@6 height@8 (LE)
    if (n >= 10 && buf[0] == 'G' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == '8'
        && (buf[4] == '7' || buf[4] == '9') && buf[5] == 'a') {
        return {u16le(6), u16le(8)};
    }
    // BMP: BM
    if (n >= 26 && buf[0] == 'B' && buf[1] == 'M') {
        const int dibSize = i32le(14);
        if (dibSize >= 40) return {std::abs(i32le(18)), std::abs(i32le(22))};
        if (dibSize == 12 && n >= 22) return {u16le(18), u16le(20)};
    }
    // WebP: RIFF....WEBP
    if (n >= 30 && buf[0] == 'R' && buf[1] == 'I' && buf[2] == 'F' && buf[3] == 'F'
        && buf[8] == 'W' && buf[9] == 'E' && buf[10] == 'B' && buf[11] == 'P') {
        if (buf[12] == 'V' && buf[13] == 'P' && buf[14] == '8' && buf[15] == ' ' && n >= 30) {
            return {u16le(26) & 0x3FFF, u16le(28) & 0x3FFF};
        }
        if (buf[12] == 'V' && buf[13] == 'P' && buf[14] == '8' && buf[15] == 'L' && n >= 25 && buf[20] == 0x2F) {
            const uint32_t bits = static_cast<uint32_t>(buf[21]) | (static_cast<uint32_t>(buf[22]) << 8)
                | (static_cast<uint32_t>(buf[23]) << 16) | (static_cast<uint32_t>(buf[24]) << 24);
            return {static_cast<int>((bits & 0x3FFF) + 1), static_cast<int>(((bits >> 14) & 0x3FFF) + 1)};
        }
        if (buf[12] == 'V' && buf[13] == 'P' && buf[14] == '8' && buf[15] == 'X' && n >= 30) {
            const int w = 1 + (static_cast<int>(buf[24]) | (static_cast<int>(buf[25]) << 8) | (static_cast<int>(buf[26]) << 16));
            const int h = 1 + (static_cast<int>(buf[27]) | (static_cast<int>(buf[28]) << 8) | (static_cast<int>(buf[29]) << 16));
            return {w, h};
        }
    }
    // JPEG: FF D8
    if (n >= 4 && buf[0] == 0xFF && buf[1] == 0xD8) {
        std::size_t pos = 2;
        while (pos + 4 <= n) {
            while (pos < n && buf[pos] != 0xFF) ++pos;
            while (pos < n && buf[pos] == 0xFF) ++pos;
            if (pos >= n) break;
            const unsigned char marker = buf[pos++];
            if (marker == 0xD9 || marker == 0xDA) break; // EOI / SOS
            if (marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) continue;
            if (pos + 2 > n) break;
            const std::size_t segLen = static_cast<std::size_t>(u16be(pos));
            if (segLen < 2 || pos + segLen > n) break;
            const bool isSof = (marker >= 0xC0 && marker <= 0xC3) || (marker >= 0xC5 && marker <= 0xC7)
                || (marker >= 0xC9 && marker <= 0xCB) || (marker >= 0xCD && marker <= 0xCF);
            if (isSof && segLen >= 7) {
                return {u16be(pos + 5), u16be(pos + 3)};
            }
            pos += segLen;
        }
    }
    return {0, 0};
}

struct ResolvedFile {
    std::filesystem::path localPath;
    std::string url;
    std::string fileName;
    int64_t fileSize = 0;
};

struct StreamActionResult {
    bool ok = false;
    int retcode = 0; // 0 ok, 1400 validation, 1200 runtime
    json data = nullptr;
    std::string error;
};

class StreamManager {
public:
    using StreamSink = std::function<void(const json& packet)>;

    explicit StreamManager(std::string botId, std::shared_ptr<Store> store)
        : botId_(std::move(botId)), store_(std::move(store)) {
        tempDir_ = std::filesystem::temp_directory_path() / "catofficial-stream" / sanitizeToken(botId_);
    }

    ~StreamManager() {
        std::lock_guard lock(mu_);
        for (auto& [id, st] : streams_) {
            if (!st.tempDir.empty()) {
                std::error_code ec;
                std::filesystem::remove_all(st.tempDir, ec);
            }
        }
        streams_.clear();
        memoryUsage_ = 0;
    }

    std::filesystem::path tempDir() const {
        std::error_code ec;
        std::filesystem::create_directories(tempDir_, ec);
        return tempDir_;
    }

    /// 清理本机器人流式临时目录中的所有文件与活动流状态。
    void cleanTemp() {
        std::lock_guard lock(mu_);
        for (auto& [id, st] : streams_) {
            if (st.useMemory && st.fileSize > 0)
                memoryUsage_ = memoryUsage_ > st.fileSize ? memoryUsage_ - st.fileSize : 0;
        }
        streams_.clear();
        retained_.clear();
        std::error_code ec;
        if (std::filesystem::exists(tempDir_, ec)) {
            for (const auto& entry : std::filesystem::directory_iterator(tempDir_, ec)) {
                std::error_code e2;
                std::filesystem::remove_all(entry.path(), e2);
            }
        }
    }

    /// 把 base64 或 URL 保存到本机器人临时目录（download_file 动作使用）。
    std::optional<std::filesystem::path> downloadToTemp(
        const std::optional<std::string>& base64Data,
        const std::optional<std::string>& url,
        const std::optional<std::string>& nameOpt,
        const std::map<std::string, std::string>& headers,
        std::string& error) {
        const auto dir = tempDir();
        std::string bytes;
        if (base64Data && !base64Data->empty()) {
            std::string_view sv = *base64Data;
            if (sv.rfind("base64://", 0) == 0) sv.remove_prefix(9);
            else if (const auto pos = sv.find(";base64,"); sv.rfind("data:", 0) == 0 && pos != std::string_view::npos)
                sv.remove_prefix(pos + 8);
            bytes = base64Decode(sv);
        } else if (url && !url->empty()) {
            if (url->rfind("http://", 0) != 0 && url->rfind("https://", 0) != 0) {
                error = "仅支持 http:// 或 https:// 下载地址";
                return std::nullopt;
            }
            const auto resp = http::get(*url, kMaxDownloadBytes, 60, headers);
            if (!resp.ok()) {
                error = resp.error.empty() ? "HTTP " + std::to_string(resp.status) : resp.error;
                return std::nullopt;
            }
            bytes = resp.body;
        } else {
            error = "不存在任何文件, 无法下载";
            return std::nullopt;
        }
        const bool isRandomName = !nameOpt || nameOpt->empty();
        const std::string finalName = isRandomName ? md5Hex(bytes) : sanitizeFilename(*nameOpt, "dl_");
        if (finalName.empty()) { error = "无法生成文件名"; return std::nullopt; }
        const auto finalPath = dir / fromUtf8(finalName);
        std::ofstream out(finalPath, std::ios::binary);
        if (!out) { error = "文件写入失败, 检查权限"; return std::nullopt; }
        if (!bytes.empty()) out.write(bytes.data(), static_cast<std::streamsize>(bytes.size()));
        out.close();
        if (!out) { error = "文件写入失败, 检查权限"; return std::nullopt; }
        return finalPath;
    }

    /// 查找本地或已缓存文件（供 download_file*_stream / get_file / get_image / get_record 使用）。
    /// 按路径只能读取本机器人的临时目录与图片缓存，其他本机文件不对接口开放。
    std::optional<ResolvedFile> resolveFile(const std::string& target, std::string& error) {
        { std::lock_guard lock(mu_); sweepExpiredLocked(); }
        if (target.empty()) { error = "file not found"; return std::nullopt; }
        std::error_code ec;
        const auto dir = tempDir();

        auto makeResolved = [](const std::filesystem::path& p, const std::string& url = {}, const std::string& name = {}) {
            std::error_code e2;
            ResolvedFile r;
            r.localPath = p;
            r.fileName = name.empty() ? utf8(p.filename()) : name;
            r.url = url.empty() ? utf8(p) : url;
            r.fileSize = std::filesystem::is_regular_file(p, e2) ? static_cast<int64_t>(std::filesystem::file_size(p, e2)) : 0;
            return r;
        };

        // 1. file:// URI 或路径，限于自己写出的文件
        std::string candidatePath = target;
        if (candidatePath.rfind("file:///", 0) == 0) {
            candidatePath = candidatePath.substr(8);
            if (!(candidatePath.size() > 1 && candidatePath[1] == ':')) candidatePath = "/" + candidatePath;
        } else if (candidatePath.rfind("file://", 0) == 0) {
            candidatePath = candidatePath.substr(7);
        }
        if (const auto p = fromUtf8(candidatePath); std::filesystem::is_regular_file(p, ec) && (inside(p, dir) || inside(p, ImageCache::get().dir()))) {
            return makeResolved(p);
        }

        // 2. 本机器人流式临时目录中的单段文件名
        if (target.find_first_of("/\\") == std::string::npos && target.find("..") == std::string::npos) {
            const auto inTemp = dir / fromUtf8(target);
            if (std::filesystem::is_regular_file(inTemp, ec)) return makeResolved(inTemp);
        }

        // 3. ImageCache（按缓存文件名或按原 URL）
        if (const auto cachedPath = ImageCache::get().pathOf(target); !cachedPath.empty()) {
            return makeResolved(cachedPath);
        }
        if (const auto cachedName = ImageCache::get().cached(target); !cachedName.empty()) {
            if (const auto cachedPath = ImageCache::get().pathOf(cachedName); !cachedPath.empty())
                return makeResolved(cachedPath, target);
        }

        // 4. Store 中当前机器人的消息附件记录
        if (store_) {
            if (auto att = store_->findAttachmentByFile(botId_, target)) {
                const auto attUrl = att->value("url", std::string());
                const auto attFile = att->value("file", std::string());
                const auto attName = att->value("name", attFile);
                if (!attUrl.empty()) {
                    if (const auto cachedName = ImageCache::get().cached(attUrl); !cachedName.empty()) {
                        if (const auto p = ImageCache::get().pathOf(cachedName); !p.empty())
                            return makeResolved(p, attUrl, attName);
                    }
                    if (attUrl.rfind("http://", 0) == 0 || attUrl.rfind("https://", 0) == 0) {
                        std::string dlErr;
                        if (auto dl = downloadToTemp(std::nullopt, attUrl, attName.empty() ? std::nullopt : std::optional<std::string>(attName), {}, dlErr))
                            return makeResolved(*dl, attUrl, attName);
                    }
                }
            }
        }

        // 5. 直接 HTTP(S) URL：下载到本机器人临时目录
        if (target.rfind("http://", 0) == 0 || target.rfind("https://", 0) == 0) {
            std::string dlErr;
            std::string urlLeaf;
            const auto qPos = target.find('?');
            const auto cleanUrl = qPos == std::string::npos ? target : target.substr(0, qPos);
            const auto slash = cleanUrl.rfind('/');
            if (slash != std::string::npos && slash + 1 < cleanUrl.size()) urlLeaf = cleanUrl.substr(slash + 1);
            if (auto dl = downloadToTemp(std::nullopt, target, urlLeaf.empty() ? std::nullopt : std::optional<std::string>(urlLeaf), {}, dlErr))
                return makeResolved(*dl, target, urlLeaf);
            error = dlErr.empty() ? "file not found" : dlErr;
            return std::nullopt;
        }

        error = "file not found";
        return std::nullopt;
    }

    // ── 1. upload_file_stream ────────────────────────────────

    StreamActionResult uploadFileStream(const json& params) {
        if (!params.contains("stream_id") || !params["stream_id"].is_string() || params["stream_id"].get_ref<const std::string&>().empty())
            return {false, 1400, nullptr, "Key: stream_id, Message: Expected string"};

        const std::string streamId = params["stream_id"].get<std::string>();
        const bool reset = readBool(params, "reset", false);
        const bool verifyOnly = readBool(params, "verify_only", false);
        const bool isComplete = readBool(params, "is_complete", false);

        std::lock_guard lock(mu_);
        sweepExpiredLocked();

        if (reset) {
            cleanupStreamLocked(streamId, true);
            return {false, 1200, nullptr, "Stream reset completed"};
        }
        if (verifyOnly) {
            auto it = streams_.find(streamId);
            if (it == streams_.end()) return {false, 1200, nullptr, "Stream not found"};
            return {true, 0, streamStatusJson(it->second), {}};
        }

        auto it = streams_.find(streamId);
        if (it == streams_.end()) {
            const auto totalChunksOpt = readInt(params, "total_chunks");
            if (!totalChunksOpt || *totalChunksOpt <= 0)
                return {false, 1200, nullptr, "total_chunks required for new stream"};
            if (*totalChunksOpt > kMaxUploadChunks)
                return {false, 1200, nullptr, "total_chunks must not exceed " + std::to_string(kMaxUploadChunks)};

            const auto fileSizeOpt = readInt(params, "file_size");
            const bool hasFileSize = fileSizeOpt.has_value() && *fileSizeOpt >= 0;
            const std::size_t fileSize = hasFileSize ? static_cast<std::size_t>(*fileSizeOpt) : 0;
            const bool useMemory = hasFileSize && fileSize <= kMemoryThresholdBytes;
            if (useMemory && fileSize > 0 && memoryUsage_ + fileSize > kMemoryLimitBytes)
                return {false, 1200, nullptr, "Memory limit exceeded"};

            UploadState st;
            st.id = streamId;
            const std::string rawName = params.contains("filename") && params["filename"].is_string()
                ? params["filename"].get<std::string>() : std::string();
            st.filename = rawName.empty() ? ("upload_" + randomHex(8)) : sanitizeFilename(rawName, "upload_");
            st.totalChunks = static_cast<int>(*totalChunksOpt);
            for (int i = 0; i < st.totalChunks; ++i) st.missingChunks.insert(i);
            st.hasFileSize = hasFileSize;
            st.fileSize = fileSize;
            if (params.contains("expected_sha256") && params["expected_sha256"].is_string())
                st.expectedSha256 = params["expected_sha256"].get<std::string>();
            st.useMemory = useMemory;
            st.fileRetentionMs = readInt(params, "file_retention").value_or(5 * 60 * 1000);
            st.lastActive = nowMs();

            const auto baseDir = tempDir();
            st.finalPath = baseDir / fromUtf8(st.filename);
            if (useMemory) {
                memoryUsage_ += fileSize;
            } else {
                st.tempDir = baseDir / ("upload_" + sanitizeToken(streamId));
                std::error_code ec;
                std::filesystem::create_directories(st.tempDir, ec);
                if (ec) return {false, 1200, nullptr, "Failed to create temp directory: " + ec.message()};
            }
            it = streams_.emplace(streamId, std::move(st)).first;
        }

        UploadState& st = it->second;
        const bool hasChunkData = params.contains("chunk_data") && params["chunk_data"].is_string()
            && !params["chunk_data"].get_ref<const std::string&>().empty();
        const auto chunkIndexOpt = readInt(params, "chunk_index");
        if (hasChunkData && chunkIndexOpt.has_value()) {
            const int chunkIndex = static_cast<int>(*chunkIndexOpt);
            if (chunkIndex < 0 || chunkIndex >= st.totalChunks)
                return {false, 1200, nullptr, "Invalid chunk index: " + std::to_string(chunkIndex)};
            if (!st.missingChunks.count(chunkIndex)) {
                return {true, 0, streamStatusJson(st), {}};
            }
            const std::string decoded = base64Decode(params["chunk_data"].get_ref<const std::string&>());
            if (st.useMemory) {
                st.memoryChunks[chunkIndex] = decoded;
            } else {
                const auto chunkPath = st.tempDir / (std::to_string(chunkIndex) + ".chunk");
                std::ofstream out(chunkPath, std::ios::binary);
                if (!out) return {false, 1200, nullptr, "Failed to write chunk file"};
                if (!decoded.empty()) out.write(decoded.data(), static_cast<std::streamsize>(decoded.size()));
            }
            st.missingChunks.erase(chunkIndex);
            st.receivedChunks++;
            st.lastActive = nowMs();
            return {true, 0, json{
                {"type", "stream"},
                {"stream_id", st.id},
                {"status", "chunk_received"},
                {"received_chunks", st.receivedChunks},
                {"total_chunks", st.totalChunks}
            }, {}};
        }

        if (isComplete || st.receivedChunks == st.totalChunks) {
            std::string merged;
            if (st.useMemory) {
                for (int i = 0; i < st.totalChunks; ++i) {
                    auto cit = st.memoryChunks.find(i);
                    if (cit == st.memoryChunks.end())
                        return {false, 1200, nullptr, "Missing memory chunk " + std::to_string(i)};
                    merged.append(cit->second);
                }
            } else {
                for (int i = 0; i < st.totalChunks; ++i) {
                    const auto chunkPath = st.tempDir / (std::to_string(i) + ".chunk");
                    std::ifstream in(chunkPath, std::ios::binary);
                    if (!in) return {false, 1200, nullptr, "Missing chunk file " + std::to_string(i)};
                    std::string chunk((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
                    merged.append(chunk);
                }
            }

            std::string actualSha;
            if (!st.expectedSha256.empty()) {
                actualSha = sha256Hex(merged);
                std::string expectedLower = st.expectedSha256;
                std::transform(expectedLower.begin(), expectedLower.end(), expectedLower.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (actualSha != expectedLower)
                    return {false, 1200, nullptr, "SHA256 mismatch. Expected: " + st.expectedSha256 + ", Got: " + actualSha};
            }

            const auto finalPath = st.finalPath;
            {
                std::ofstream out(finalPath, std::ios::binary);
                if (!out) return {false, 1200, nullptr, "Failed to save uploaded file"};
                if (!merged.empty()) out.write(merged.data(), static_cast<std::streamsize>(merged.size()));
            }

            const int received = st.receivedChunks;
            const int total = st.totalChunks;
            const int64_t retentionMs = st.fileRetentionMs;
            cleanupStreamLocked(streamId, false);
            if (retentionMs > 0) retained_.push_back({finalPath, nowMs() + retentionMs});

            json res{
                {"type", "response"},
                {"stream_id", streamId},
                {"status", "file_complete"},
                {"received_chunks", received},
                {"total_chunks", total},
                {"file_path", utf8(finalPath)},
                {"file_size", static_cast<int64_t>(merged.size())}
            };
            if (!actualSha.empty()) res["sha256"] = actualSha;
            return {true, 0, res, {}};
        }

        return {true, 0, streamStatusJson(st), {}};
    }

    // ── 2 / 3 / 4. download_file*_stream ─────────────────────

    StreamActionResult downloadFileStream(const json& params, const StreamSink& sink, bool imageMode, bool recordMode) {
        std::string target;
        if (params.contains("file") && params["file"].is_string()) target = params["file"].get<std::string>();
        if (target.empty() && params.contains("file_id") && params["file_id"].is_string()) target = params["file_id"].get<std::string>();

        const auto chunkSizeOpt = readInt(params, "chunk_size");
        std::size_t chunkSize = kDefaultChunkSize;
        if (params.contains("chunk_size") && !params["chunk_size"].is_null()) {
            if (!chunkSizeOpt || *chunkSizeOpt <= 0)
                return {false, 1400, nullptr, "Key: chunk_size, Message: Expected positive number"};
            chunkSize = static_cast<std::size_t>(std::min<int64_t>(*chunkSizeOpt, static_cast<int64_t>(kMaxChunkSize)));
        }

        std::string outFormat;
        if (recordMode && params.contains("out_format") && params["out_format"].is_string()) {
            outFormat = params["out_format"].get<std::string>();
            if (!outFormat.empty() && !isValidAudioOutFormat(outFormat))
                return {false, 1200, nullptr, "Download failed: 转换失败 out_format 字段可能格式不正确"};
        }

        std::string err;
        auto resolved = resolveFile(target, err);
        if (!resolved) return {false, 1200, nullptr, "Download failed: " + err};

        std::filesystem::path streamPath = resolved->localPath;
        if (recordMode && !outFormat.empty()) {
            const auto alt = std::filesystem::path(resolved->localPath.string() + "." + outFormat);
            std::error_code ec;
            if (std::filesystem::is_regular_file(alt, ec)) streamPath = alt;
        }

        std::error_code ec;
        const int64_t totalSize = std::filesystem::is_regular_file(streamPath, ec)
            ? static_cast<int64_t>(std::filesystem::file_size(streamPath, ec))
            : resolved->fileSize;

        json info{
            {"type", "stream"},
            {"data_type", "file_info"},
            {"file_name", resolved->fileName},
            {"file_size", totalSize},
            {"chunk_size", static_cast<int64_t>(chunkSize)}
        };
        if (imageMode) {
            const auto [w, h] = parseImageDimensions(streamPath);
            info["width"] = w;
            info["height"] = h;
        }
        if (recordMode && !outFormat.empty()) {
            info["out_format"] = outFormat;
        }
        if (sink) sink(info);

        std::ifstream in(streamPath, std::ios::binary);
        if (!in) return {false, 1200, nullptr, "Download failed: cannot open file"};

        std::vector<unsigned char> buf(chunkSize);
        int64_t chunkIndex = 0;
        int64_t bytesRead = 0;
        while (in) {
            in.read(reinterpret_cast<char*>(buf.data()), static_cast<std::streamsize>(chunkSize));
            const auto got = static_cast<std::size_t>(in.gcount());
            if (got == 0) break;
            bytesRead += static_cast<int64_t>(got);
            const std::string b64 = base64Encode(buf.data(), got);
            const int progress = totalSize > 0
                ? static_cast<int>(std::llround(static_cast<double>(bytesRead) * 100.0 / static_cast<double>(totalSize)))
                : 100;
            if (sink) {
                sink(json{
                    {"type", "stream"},
                    {"data_type", "file_chunk"},
                    {"index", chunkIndex},
                    {"data", b64},
                    {"size", static_cast<int64_t>(got)},
                    {"progress", progress},
                    {"base64_size", static_cast<int64_t>(b64.size())}
                });
            }
            ++chunkIndex;
        }

        return {true, 0, json{
            {"type", "response"},
            {"data_type", "file_complete"},
            {"total_chunks", chunkIndex},
            {"total_bytes", bytesRead},
            {"message", "Download completed"}
        }, {}};
    }

    // ── 5. test_download_stream ──────────────────────────────

    StreamActionResult testDownloadStream(const json& params, const StreamSink& sink) {
        const bool triggerError = readBool(params, "error", false);
        for (int i = 0; i < 10; ++i) {
            if (sink) {
                sink(json{
                    {"type", "stream"},
                    {"data", "Index-> " + std::to_string(i + 1)},
                    {"data_type", "data_chunk"}
                });
            }
        }
        if (triggerError) return {false, 1200, nullptr, "This is a test error"};
        return {true, 0, json{
            {"type", "response"},
            {"data_type", "data_complete"},
            {"data", "Stream transmission complete"}
        }, {}};
    }

private:
    struct UploadState {
        std::string id, filename, expectedSha256;
        int totalChunks = 0;
        int receivedChunks = 0;
        std::set<int> missingChunks;
        bool hasFileSize = false;
        std::size_t fileSize = 0;
        bool useMemory = false;
        std::map<int, std::string> memoryChunks;
        std::filesystem::path tempDir;
        std::filesystem::path finalPath;
        int64_t fileRetentionMs = 5 * 60 * 1000;
        int64_t lastActive = 0;
    };

    static bool inside(const std::filesystem::path& file, const std::filesystem::path& dir) {
        std::error_code ec;
        const auto root = std::filesystem::canonical(dir, ec);
        if (ec || dir.empty()) return false;
        const auto real = std::filesystem::canonical(file, ec);
        if (ec) return false;
        return std::mismatch(root.begin(), root.end(), real.begin(), real.end()).first == root.end();
    }

    static int64_t nowMs() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
    }

    static bool readBool(const json& params, const char* key, bool fallback) {
        if (!params.contains(key) || params[key].is_null()) return fallback;
        const auto& v = params[key];
        if (v.is_boolean()) return v.get<bool>();
        if (v.is_string()) {
            const auto& s = v.get_ref<const std::string&>();
            if (s == "true" || s == "1") return true;
            if (s == "false" || s == "0") return false;
        }
        return fallback;
    }

    static std::optional<int64_t> readInt(const json& params, const char* key) {
        if (!params.contains(key) || params[key].is_null()) return std::nullopt;
        const auto& v = params[key];
        if (v.is_number_integer()) return v.get<int64_t>();
        if (v.is_number_unsigned()) return static_cast<int64_t>(v.get<uint64_t>());
        if (v.is_string()) {
            const auto& s = v.get_ref<const std::string&>();
            if (s.empty()) return std::nullopt;
            try {
                std::size_t idx = 0;
                const int64_t n = std::stoll(s, &idx, 10);
                if (idx == s.size()) return n;
            } catch (...) {}
        }
        return std::nullopt;
    }

    static json streamStatusJson(const UploadState& st) {
        return json{
            {"type", "stream"},
            {"stream_id", st.id},
            {"status", "file_created"},
            {"received_chunks", st.receivedChunks},
            {"total_chunks", st.totalChunks}
        };
    }

    void cleanupStreamLocked(const std::string& streamId, bool deleteFinalFile) {
        auto it = streams_.find(streamId);
        if (it == streams_.end()) return;
        UploadState& st = it->second;
        if (st.useMemory && st.fileSize > 0) {
            memoryUsage_ = memoryUsage_ > st.fileSize ? memoryUsage_ - st.fileSize : 0;
            st.memoryChunks.clear();
        }
        std::error_code ec;
        if (!st.tempDir.empty()) std::filesystem::remove_all(st.tempDir, ec);
        if (deleteFinalFile && !st.finalPath.empty()) std::filesystem::remove(st.finalPath, ec);
        streams_.erase(it);
    }

    void sweepExpiredLocked() {
        const int64_t now = nowMs();
        std::vector<std::string> expired;
        for (const auto& [id, st] : streams_) {
            if (now - st.lastActive > kStreamTimeoutMs) expired.push_back(id);
        }
        for (const auto& id : expired) cleanupStreamLocked(id, true);

        std::error_code ec;
        for (auto it = retained_.begin(); it != retained_.end();) {
            if (now >= it->second) {
                std::filesystem::remove(it->first, ec);
                it = retained_.erase(it);
            } else {
                ++it;
            }
        }
    }

    std::string botId_;
    std::shared_ptr<Store> store_;
    std::filesystem::path tempDir_;
    std::mutex mu_;
    std::map<std::string, UploadState> streams_;
    std::size_t memoryUsage_ = 0;
    std::vector<std::pair<std::filesystem::path, int64_t>> retained_;
};

}  // namespace catofficial::app::stream
