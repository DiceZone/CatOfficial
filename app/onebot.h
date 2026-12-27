#pragma once

// OneBot V11 的消息段、CQ 码与官方消息之间的转换。这里全是纯函数：ID 换算通过
// Resolver 交给调用方，方便单元测试。

#include <catofficial/event.h>
#include <catofficial/media.h>
#include <catofficial/message.h>
#include <catofficial/protocol.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdint>
#include <functional>
#include <optional>
#include <set>
#include <string>
#include <string_view>
#include <vector>

namespace catofficial::app::onebot {
using json = nlohmann::json;

// ── CQ 码（与 NapCat helper/cqcode.ts 1:1 对齐）────────────────

inline std::string escape(std::string_view text, bool param) {
    std::string out;
    out.reserve(text.size());
    for (char ch : text) {
        switch (ch) {
        case '&': out += "&amp;"; break;
        case '[': out += "&#91;"; break;
        case ']': out += "&#93;"; break;
        case ',': if (param) out += "&#44;"; else out += ch; break;
        default: out += ch;
        }
    }
    return out;
}

/// 单遍反转义（等价于 NapCat 先换 &#91;/&#93;/&#44;、最后换 &amp;，避免二次反转义）。
inline std::string unescape(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    for (std::size_t i = 0; i < text.size();) {
        if (text[i] == '&' && i + 5 <= text.size()) {
            const auto sv = text.substr(i, 5);
            if (sv == "&#91;") { out += '['; i += 5; continue; }
            if (sv == "&#93;") { out += ']'; i += 5; continue; }
            if (sv == "&#44;") { out += ','; i += 5; continue; }
            if (sv == "&amp;") { out += '&'; i += 5; continue; }
        }
        out += text[i++];
    }
    return out;
}

inline bool isCqWordChar(unsigned char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '_';
}

inline json text(const std::string& value) { return json{{"type", "text"}, {"data", {{"text", value}}}}; }

/// 把 CQ 码字符串拆成消息段（严格匹配 NapCat `/\[CQ:(\w+)((,\w+=[^,\]]*)*)]/`）。
/// 畸形或不完整的 [CQ:... 原样作为文本并与相邻文本合并。
inline json parseCq(const std::string& raw) {
    json out = json::array();
    if (raw.empty()) return out;
    std::string pending;
    auto flush = [&] {
        if (!pending.empty()) {
            out.push_back(text(unescape(pending)));
            pending.clear();
        }
    };
    for (std::size_t i = 0; i < raw.size();) {
        if (raw.compare(i, 4, "[CQ:") == 0) {
            std::size_t p = i + 4;
            const std::size_t typeStart = p;
            while (p < raw.size() && isCqWordChar(static_cast<unsigned char>(raw[p]))) ++p;
            const std::size_t typeEnd = p;
            if (typeEnd > typeStart) {
                bool valid = true;
                std::vector<std::pair<std::string, std::string>> attrs;
                while (p < raw.size() && raw[p] == ',') {
                    ++p;
                    const std::size_t keyStart = p;
                    while (p < raw.size() && isCqWordChar(static_cast<unsigned char>(raw[p]))) ++p;
                    const std::size_t keyEnd = p;
                    if (keyEnd == keyStart || p >= raw.size() || raw[p] != '=') {
                        valid = false;
                        break;
                    }
                    ++p; // '='
                    const std::size_t valStart = p;
                    while (p < raw.size() && raw[p] != ',' && raw[p] != ']') ++p;
                    attrs.emplace_back(raw.substr(keyStart, keyEnd - keyStart), unescape(std::string_view(raw).substr(valStart, p - valStart)));
                }
                if (valid && p < raw.size() && raw[p] == ']') {
                    flush();
                    json data = json::object();
                    for (auto& [k, v] : attrs) data[k] = std::move(v);
                    out.push_back(json{{"type", raw.substr(typeStart, typeEnd - typeStart)}, {"data", std::move(data)}});
                    i = p + 1;
                    continue;
                }
            }
        }
        pending += raw[i++];
    }
    flush();
    return out;
}

inline std::string dataText(const json& value) {
    if (value.is_string()) return value.get<std::string>();
    if (value.is_number_integer()) return std::to_string(value.get<int64_t>());
    if (value.is_number_unsigned()) return std::to_string(value.get<uint64_t>());
    if (value.is_number_float()) return value.dump();
    if (value.is_boolean()) return value.get<bool>() ? "true" : "false";
    if (value.is_null()) return {};
    return value.dump();
}

/// 编码消息段数组为 CQ 字符串（匹配 NapCat `encodeCQCode`：text 不转义逗号；
/// 非 text 忽略 null 与空串，保留 0 与 false，对象用 JSON.stringify 后转义）。
inline std::string toCq(const json& segments) {
    std::string out;
    if (!segments.is_array()) return out;
    for (const auto& seg : segments) {
        if (!seg.is_object()) continue;
        const auto type = seg.value("type", std::string());
        const auto data = seg.contains("data") && seg["data"].is_object() ? seg["data"] : json::object();
        if (type == "text") {
            out += escape(dataText(data.value("text", json(""))), false);
            continue;
        }
        out += "[CQ:" + type;
        for (const auto& item : data.items()) {
            const auto& v = item.value();
            if (v.is_null()) continue;
            std::string encoded;
            if (v.is_object()) encoded = v.dump();
            else encoded = dataText(v);
            if (encoded.empty()) continue;
            out += "," + item.key() + "=" + escape(encoded, true);
        }
        out += "]";
    }
    return out;
}

/// 应用发来的 message 可能是字符串（CQ 码）、单个消息段或消息段数组。
inline json normalize(const json& message, bool autoEscape) {
    if (message.is_string()) return autoEscape ? json::array({text(message.get<std::string>())}) : parseCq(message.get<std::string>());
    if (message.is_object()) return json::array({message});
    if (message.is_array()) return message;
    return json::array();
}

/// 消息段的纯文字摘要（日志用）。
inline std::string plainText(const json& segments) {
    std::string out;
    for (const auto& seg : segments) {
        if (!seg.is_object()) continue;
        const auto type = seg.value("type", std::string());
        const auto data = seg.value("data", json::object());
        if (type == "text") out += dataText(data.value("text", json("")));
        else if (type == "at") out += "@" + dataText(data.value("qq", json("")));
        else if (type == "image") out += "[图片]";
        else if (type == "record") out += "[语音]";
        else if (type == "video") out += "[视频]";
        else if (type == "file") out += "[文件]";
        else if (type == "face") out += "[表情]";
        else if (type != "reply") out += "[" + type + "]";
    }
    return out;
}

/// 记入消息索引前去掉内联 base64 内容（图片本体可能有几 MB），只留一个标记。
inline json withoutInlineData(const json& segments) {
    json out = segments;
    if (!out.is_array()) return out;
    for (auto& seg : out) {
        if (!seg.is_object() || !seg.contains("data") || !seg["data"].is_object()) continue;
        auto& data = seg["data"];
        for (const char* key : {"file", "url", "path"}) {
            if (!data.contains(key) || !data[key].is_string()) continue;
            const auto& s = data[key].get_ref<const std::string&>();
            if (s.rfind("base64://", 0) == 0) data[key] = "base64://";
            else if (s.rfind("data:", 0) == 0 && s.find(";base64,") != std::string::npos) data[key] = "base64://";
        }
    }
    return out;
}

/// 消息里可以直接预览的图片地址。
inline std::vector<std::string> imageUrls(const json& segments) {
    std::vector<std::string> out;
    if (!segments.is_array()) return out;
    for (const auto& seg : segments) {
        if (!seg.is_object() || seg.value("type", std::string()) != "image" || !seg.contains("data")) continue;
        for (const char* key : {"url", "file"}) {
            const auto v = seg["data"].value(key, std::string());
            if (v.rfind("http://", 0) == 0 || v.rfind("https://", 0) == 0) { out.push_back(v); break; }
        }
    }
    return out;
}

// ── 收到的官方消息 → OneBot 消息段 ─────────────────────────

struct Resolver {
    /// 用户 OpenID → 数字 ID
    std::function<int64_t(const std::string& openId)> user;
    /// 被引用的消息 → OneBot message_id。参数为引用索引（REFIDX_…）与旧格式的官方消息 ID。
    std::function<std::optional<int64_t>(const event::MessageEvent& e)> quoted;
};

inline json attachmentSegment(const json& attachment) {
    const auto url = message::imageUrl(protocol::text(attachment, "url"));
    if (url.empty()) return nullptr;
    const auto mime = protocol::text(attachment, "content_type");
    const auto name = protocol::text(attachment, "filename");
    const auto attId = protocol::text(attachment, "id");
    json data{{"file", name.empty() ? url : name}, {"url", url}};
    if (attachment.contains("size") && !attachment["size"].is_null()) data["file_size"] = dataText(attachment["size"]);
    if (mime.rfind("image/", 0) == 0 || mime.empty()) {
        data["sub_type"] = 0;
        data["summary"] = "";
        return json{{"type", "image"}, {"data", data}};
    }
    if (mime == "voice" || mime.rfind("audio/", 0) == 0) {
        const auto wav = message::imageUrl(protocol::text(attachment, "voice_wav_url"));
        if (!wav.empty()) data["url"] = wav;
        return json{{"type", "record"}, {"data", data}};
    }
    if (mime.rfind("video/", 0) == 0) return json{{"type", "video"}, {"data", data}};
    data["file_id"] = !attId.empty() ? attId : (name.empty() ? url : name);
    if (!name.empty()) data["name"] = name;
    return json{{"type", "file"}, {"data", data}};
}

/// 群消息正文里的 @：<@openid>、<@!openid>、<qqbot-at-user id="…" />、<qqbot-at-everyone />。
/// 返回匹配长度，0 表示不是 @ 标记。
inline std::size_t parseMention(std::string_view text, std::string& openId, bool& everyone) {
    everyone = false;
    if (text.starts_with("<@")) {
        const auto end = text.find('>');
        if (end == std::string_view::npos || end > 128) return 0;
        auto id = text.substr(2, end - 2);
        if (id.starts_with("!")) id.remove_prefix(1);
        if (id.empty() || id.find_first_of(" <\"'") != std::string_view::npos) return 0;
        if (id == "all") { everyone = true; return end + 1; }   // 群消息里的 @全体成员
        openId = std::string(id);
        return end + 1;
    }
    if (text.starts_with("<qqbot-at-everyone")) {
        const auto end = text.find('>');
        if (end == std::string_view::npos || end > 64) return 0;
        everyone = true;
        return end + 1;
    }
    if (text.starts_with("<qqbot-at-user")) {
        const auto end = text.find('>');
        if (end == std::string_view::npos || end > 256) return 0;
        const auto tag = text.substr(0, end);
        const auto key = tag.find("id=\"");
        if (key == std::string_view::npos) return 0;
        const auto close = tag.find('"', key + 4);
        if (close == std::string_view::npos) return 0;
        openId = std::string(tag.substr(key + 4, close - key - 4));
        return openId.empty() ? 0 : end + 1;
    }
    return 0;
}

inline std::string normalizeIncomingLineEndings(std::string s) {
    // 匹配 NapCat：仅含 CR 换行时转为 LF
    if (s.find('\n') == std::string::npos && s.find('\r') != std::string::npos) {
        std::replace(s.begin(), s.end(), '\r', '\n');
    }
    return s;
}

inline json incomingSegments(const event::MessageEvent& e, int64_t selfNumber, const Resolver& resolve) {
    json out = json::array();
    if ((!e.quotedIndex.empty() || !e.quotedMessageId.empty()) && resolve.quoted) {
        if (const auto id = resolve.quoted(e)) out.push_back(json{{"type", "reply"}, {"data", {{"id", std::to_string(*id)}}}});
    }
    // 只投递给被 @ 的机器人的消息，正文里的 @ 已被剥离；补回一个 @机器人，让应用的
    // 「to_me」判断照常生效。
    bool mentionsSelf = e.atSelf;
    for (const auto& mention : e.mentions) mentionsSelf = mentionsSelf || mention.self;
    if (e.scene == event::Scene::group && mentionsSelf && selfNumber > 0)
        out.push_back(json{{"type", "at"}, {"data", {{"qq", std::to_string(selfNumber)}}}});

    struct Pending { json segment; std::string url; bool used = false; };
    std::vector<Pending> attachments;
    const auto list = e.data.contains("attachments") && e.data["attachments"].is_array() ? e.data["attachments"] : json::array();
    for (const auto& attachment : list) {
        if (!attachment.is_object()) continue;
        auto segment = attachmentSegment(attachment);
        if (segment.is_null()) continue;
        const auto url = segment["data"].value("url", std::string());
        attachments.push_back(Pending{std::move(segment), url});
    }

    std::string pending;
    auto flush = [&] {
        if (pending.empty()) return;
        out.push_back(text(normalizeIncomingLineEndings(std::move(pending))));
        pending.clear();
    };
    const std::string& content = e.content;
    for (std::size_t p = 0; p < content.size();) {
        if (content[p] == '<') {
            if (const auto face = message::parseFace(std::string_view(content).substr(p))) {
                flush();
                if (face->type == 1) {
                    const bool numeric = !face->id.empty() && face->id.find_first_not_of("0123456789") == std::string::npos;
                    out.push_back(numeric ? json{{"type", "face"}, {"data", {{"id", face->id}}}} : text("[表情]"));
                } else {
                    std::string url = face->url;
                    for (auto& a : attachments) {
                        if (!a.used && a.segment.value("type", std::string()) == "image" && (url.empty() || a.url == url)) {
                            url = a.url; a.used = true; break;
                        }
                    }
                    if (url.empty()) out.push_back(text("[图片]"));
                    else out.push_back(json{{"type", "image"}, {"data", {{"file", url}, {"url", url}, {"sub_type", 1}, {"summary", ""}}}});
                }
                p += face->length;
                continue;
            }
            std::string openId;
            bool everyone = false;
            if (const auto length = parseMention(std::string_view(content).substr(p), openId, everyone)) {
                flush();
                if (everyone) out.push_back(json{{"type", "at"}, {"data", {{"qq", "all"}}}});
                else {
                    const auto number = resolve.user ? resolve.user(openId) : 0;
                    out.push_back(json{{"type", "at"}, {"data", {{"qq", std::to_string(number)}}}});
                }
                p += length;
                continue;
            }
        }
        pending += content[p++];
    }
    flush();
    for (auto& a : attachments) if (!a.used) out.push_back(std::move(a.segment));
    return out;
}

// ── OneBot 消息段 → 官方发送计划 ───────────────────────────

struct OutMedia {
    enum class Source { url, path, base64 };
    int fileType = media::kImage;
    Source source = Source::url;
    std::string ref;     // URL、本地路径或 base64 内容
    std::string name;
};

struct OutPlan {
    std::string text;            // 群里的 @ 已写成 <@openid>
    int64_t replyId = 0;         // 引用的 OneBot message_id
    std::string replySeq;        // reply 段提供的 seq 或原始 ID（若有）
    std::vector<OutMedia> media;
    json markdown;               // 扩展段 markdown：{content} 或模板
    json keyboard;               // 扩展段 keyboard
    json suggestions = json::array();   // 每个 suggest_prompt 段提供一条建议
    std::vector<std::string> skipped;   // 已知 OneBot 段但官方无对应发送能力、被略过
    std::vector<std::string> unknown;   // 未定义的消息段类型（与 NapCat 一致拒绝）
    bool empty() const { return text.empty() && media.empty() && markdown.is_null(); }
};

struct OutResolver {
    /// 数字 ID → 用户 OpenID
    std::function<std::string(int64_t number)> user;
};

inline std::optional<int64_t> number(const json& value) {
    if (value.is_number_integer()) return value.get<int64_t>();
    if (value.is_number_unsigned()) return static_cast<int64_t>(value.get<uint64_t>());
    if (value.is_string()) {
        const auto& s = value.get_ref<const std::string&>();
        if (s.empty() || s.find_first_not_of("0123456789") != std::string::npos || s.size() > 18) return std::nullopt;
        return std::stoll(s);
    }
    return std::nullopt;
}

inline std::string percentDecodeUri(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (std::size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '%' && i + 2 < s.size()
            && std::isxdigit(static_cast<unsigned char>(s[i + 1]))
            && std::isxdigit(static_cast<unsigned char>(s[i + 2]))) {
            out += static_cast<char>(std::stoi(std::string(s.substr(i + 1, 2)), nullptr, 16));
            i += 2;
        } else {
            out += s[i];
        }
    }
    return out;
}

inline std::string trimSpaces(std::string_view s) {
    const auto first = s.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) return {};
    const auto last = s.find_last_not_of(" \t\r\n");
    return std::string(s.substr(first, last - first + 1));
}

/// 严格按 NapCat `handleOb11FileLikeMessage` 优先级：url > file > path（首个非空去空白字符串生效）。
inline std::optional<OutMedia> mediaSource(const json& data, int fileType) {
    std::string ref;
    for (const char* key : {"url", "file", "path"}) {
        if (!data.contains(key) || data[key].is_null()) continue;
        auto candidate = trimSpaces(dataText(data[key]));
        if (!candidate.empty()) { ref = std::move(candidate); break; }
    }
    if (ref.empty()) return std::nullopt;

    OutMedia m;
    m.fileType = fileType;
    m.name = dataText(data.value("name", json("")));
    if (m.name.empty() && data.contains("file") && data["file"].is_string()) {
        const auto f = trimSpaces(data["file"].get_ref<const std::string&>());
        if (f.find("://") == std::string::npos && f.find('/') == std::string::npos && f.find('\\') == std::string::npos)
            m.name = f;
    }

    if (ref.rfind("http://", 0) == 0 || ref.rfind("https://", 0) == 0) {
        m.source = OutMedia::Source::url;
        m.ref = ref;
    } else if (ref.rfind("base64://", 0) == 0) {
        m.source = OutMedia::Source::base64;
        m.ref = ref.substr(9);
    } else if (ref.rfind("data:", 0) == 0 && ref.find(";base64,") != std::string::npos) {
        m.source = OutMedia::Source::base64;
        m.ref = ref.substr(ref.find(";base64,") + 8);
    } else if (ref.rfind("file:///", 0) == 0) {
        m.source = OutMedia::Source::path;
        m.ref = percentDecodeUri(ref.substr(8));
        // file:///C:/x → C:/x；file:///home/x → /home/x
        if (!(m.ref.size() > 1 && m.ref[1] == ':')) m.ref = "/" + m.ref;
    } else if (ref.rfind("file://", 0) == 0) {
        m.source = OutMedia::Source::path;
        m.ref = percentDecodeUri(ref.substr(7));
    } else {
        m.source = OutMedia::Source::path;
        m.ref = ref;
    }
    return m;
}

inline bool isKnownSkippedSegment(const std::string& type) {
    static const std::set<std::string> kKnown{
        "face", "mface", "dice", "rps", "poke", "xml", "miniapp", "location",
        "contact", "music", "json", "node", "forward", "share", "onlinefile", "flashtransfer"
    };
    return kKnown.count(type) > 0;
}

inline OutPlan plan(const json& segments, bool group, const OutResolver& resolve) {
    OutPlan out;
    for (const auto& seg : segments) {
        if (!seg.is_object()) continue;
        const auto type = seg.value("type", std::string());
        const auto data = seg.contains("data") && seg["data"].is_object() ? seg["data"] : json::object();
        if (type == "text") out.text += dataText(data.value("text", json("")));
        else if (type == "at") {
            const auto qq = dataText(data.value("qq", json("")));
            if (!group) continue;
            if (qq == "all") { out.text += "<qqbot-at-everyone />"; continue; }
            const auto n = number(data.value("qq", json("")));
            const auto openId = n && resolve.user ? resolve.user(*n) : std::string();
            if (openId.empty()) { const auto name = dataText(data.value("name", json(""))); out.text += "@" + (name.empty() ? qq : name); }
            else out.text += "<@" + openId + ">";
        }
        else if (type == "reply") {
            if (data.contains("seq") && !data["seq"].is_null()) {
                const auto seqStr = trimSpaces(dataText(data["seq"]));
                if (!seqStr.empty()) {
                    out.replySeq = seqStr;
                    if (const auto n = number(data["seq"]); n && !out.replyId) out.replyId = *n;
                }
            }
            if (data.contains("id") && !data["id"].is_null()) {
                if (const auto id = number(data["id"])) out.replyId = *id;
                else if (out.replySeq.empty()) out.replySeq = trimSpaces(dataText(data["id"]));
            }
        }
        else if (type == "image") { if (auto m = mediaSource(data, media::kImage)) out.media.push_back(*m); }
        else if (type == "video") { if (auto m = mediaSource(data, media::kVideo)) out.media.push_back(*m); }
        else if (type == "record") { if (auto m = mediaSource(data, media::kVoice)) out.media.push_back(*m); }
        else if (type == "file") { if (auto m = mediaSource(data, media::kFile)) out.media.push_back(*m); }
        else if (type == "markdown") out.markdown = data.contains("content") && data["content"].is_string() ? json{{"content", data["content"]}} : data;
        else if (type == "keyboard") out.keyboard = data;
        else if (type == "suggest_prompt") out.suggestions.push_back({{"text", data.value("text", json())}});
        else if (isKnownSkippedSegment(type)) out.skipped.push_back(type);
        else out.unknown.push_back(type);
    }
    return out;
}

}  // namespace catofficial::app::onebot
