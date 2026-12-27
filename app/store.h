#pragma once

// 本地存储（SQLite）：
//   · identities：OpenID ↔ OneBot 数字 ID。官方只给 OpenID，OneBot 应用只认数字，
//     所以每个 OpenID 分配一个固定的 13 位号码（群 1 开头、用户 2 开头，与 Dice!Next
//     相同）；已做官民绑定的直接使用真实 QQ 号 / 群号，应用里的旧数据因此能接上。
//   · names / members：平台给过的昵称、群成员与身份，供 get_*_info 使用。
//   · messages：消息索引。OneBot 的 message_id 是 int32，官方消息 ID 是字符串；
//     引用回复、get_msg、撤回都靠这张表换算。

#include <sqlite3.h>
#include <nlohmann/json.hpp>

#include <algorithm>
#include <cstdint>
#include <ctime>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <variant>
#include <vector>

#define MESSAGE_COLUMNS "id, official_id, scene, peer, sender, time, self, message, ref_idx, bot"

namespace catofficial::app {

enum class Kind { user, group };
inline const char* kindName(Kind kind) { return kind == Kind::group ? "group" : "user"; }

class Store {
public:
    static constexpr int64_t kGroupBase = 1000000000000;
    static constexpr int64_t kUserBase = 2000000000000;

    struct Message {
        int64_t id = 0;              // OneBot message_id
        std::string officialId;
        std::string refIdx;          // 引用索引（REFIDX_…）；引用回复靠它
        int scene = 0;               // event::Scene
        std::string peer;            // 单聊为用户 OpenID，群为 group_openid
        std::string sender;          // 发送者 OpenID；机器人自己发的为空
        std::string bot;             // 收发这条消息的机器人（配置里的 id）；旧记录为空
        int64_t time = 0;
        bool self = false;
        nlohmann::json message = nlohmann::json::array();   // OneBot 消息段
    };

    struct Member { std::string groupOpenId, userOpenId, role, card; int64_t lastSeen = 0; };

    struct Identity {
        Kind kind = Kind::user;
        std::string openId, name;
        int64_t number = 0;
        bool bound = false;
        bool direct = false;
    };

    explicit Store(const std::string& path) {
        if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK) {
            const std::string error = db_ ? sqlite3_errmsg(db_) : "无法打开数据库";
            sqlite3_close(db_); db_ = nullptr;
            throw std::runtime_error("打开数据库失败：" + error);
        }
        exec("PRAGMA journal_mode=WAL");
        exec("PRAGMA busy_timeout=5000");
        exec("CREATE TABLE IF NOT EXISTS identities(kind TEXT NOT NULL, open_id TEXT NOT NULL, number INTEGER NOT NULL,"
             " bound INTEGER NOT NULL DEFAULT 0, direct INTEGER NOT NULL DEFAULT 0, PRIMARY KEY(kind, open_id))");
        exec("CREATE UNIQUE INDEX IF NOT EXISTS identities_number ON identities(kind, number)");
        // 已分配过的最大号码。号码一旦发出就不再回收，绑定或解绑后空出的号码也不会给别人。
        exec("CREATE TABLE IF NOT EXISTS counters(kind TEXT PRIMARY KEY, last INTEGER NOT NULL)");
        // 群绑定的确认：普通成员各自完成 .bind 后记一票，够数才关联群号。
        exec("CREATE TABLE IF NOT EXISTS group_votes(group_open TEXT NOT NULL, real_group INTEGER NOT NULL, qq INTEGER NOT NULL,"
             " time INTEGER NOT NULL, PRIMARY KEY(group_open, real_group, qq))");
        exec("CREATE TABLE IF NOT EXISTS names(kind TEXT NOT NULL, open_id TEXT NOT NULL, name TEXT NOT NULL,"
             " updated INTEGER NOT NULL, PRIMARY KEY(kind, open_id))");
        exec("CREATE TABLE IF NOT EXISTS members(group_id TEXT NOT NULL, user_id TEXT NOT NULL, role TEXT NOT NULL DEFAULT 'member',"
             " card TEXT NOT NULL DEFAULT '', last_seen INTEGER NOT NULL, PRIMARY KEY(group_id, user_id))");
        exec("CREATE TABLE IF NOT EXISTS messages(id INTEGER PRIMARY KEY AUTOINCREMENT, official_id TEXT NOT NULL,"
             " scene INTEGER NOT NULL, peer TEXT NOT NULL, sender TEXT NOT NULL, time INTEGER NOT NULL,"
             " self INTEGER NOT NULL, message TEXT NOT NULL)");
        exec("CREATE INDEX IF NOT EXISTS messages_official ON messages(official_id)");
        if (!hasColumn("messages", "ref_idx")) exec("ALTER TABLE messages ADD COLUMN ref_idx TEXT NOT NULL DEFAULT ''");
        exec("CREATE INDEX IF NOT EXISTS messages_ref ON messages(ref_idx)");
        if (!hasColumn("messages", "bot")) exec("ALTER TABLE messages ADD COLUMN bot TEXT NOT NULL DEFAULT ''");
        // 加 bot 列之前的旧消息：OpenID 只在一个机器人下有效，按同一会话里已知的机器人补上。
        exec("UPDATE messages SET bot=(SELECT m2.bot FROM messages m2 WHERE m2.peer=messages.peer AND m2.bot<>'' LIMIT 1)"
             " WHERE bot='' AND EXISTS(SELECT 1 FROM messages m3 WHERE m3.peer=messages.peer AND m3.bot<>'')");
        exec("CREATE TABLE IF NOT EXISTS group_info(open_id TEXT PRIMARY KEY, member_count INTEGER NOT NULL DEFAULT 0,"
             " memo TEXT NOT NULL DEFAULT '', bot_role TEXT NOT NULL DEFAULT '', updated INTEGER NOT NULL DEFAULT 0)");
        exec("CREATE INDEX IF NOT EXISTS messages_time ON messages(time)");
        exec("CREATE INDEX IF NOT EXISTS messages_peer ON messages(peer, id)");
        if (!hasColumn("names", "avatar")) exec("ALTER TABLE names ADD COLUMN avatar TEXT NOT NULL DEFAULT ''");
        // 群主（官方「获取群信息」的 owner_openid）与机器人在群里的状态快照（bot_state + 状态事件）。
        if (!hasColumn("group_info", "owner")) exec("ALTER TABLE group_info ADD COLUMN owner TEXT NOT NULL DEFAULT ''");
        if (!hasColumn("group_info", "bot_state")) exec("ALTER TABLE group_info ADD COLUMN bot_state TEXT NOT NULL DEFAULT ''");
    }
    ~Store() { sqlite3_close(db_); }
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    /// OpenID 对应的数字 ID；第一次见到时分配。
    int64_t number(Kind kind, const std::string& openId) {
        if (openId.empty()) return 0;
        std::lock_guard lock(mu_);
        if (auto existing = numberLocked(kind, openId)) return *existing;
        const int64_t base = kind == Kind::group ? kGroupBase : kUserBase;
        int64_t last = base;
        {
            Statement s(db_, "SELECT last FROM counters WHERE kind=?");
            s.bind(1, kindName(kind));
            if (s.step()) last = sqlite3_column_int64(s.raw(), 0);
        }
        {
            Statement s(db_, "SELECT MAX(number) FROM identities WHERE kind=? AND number>? AND number<?");
            s.bind(1, kindName(kind)); s.bind(2, base); s.bind(3, base + kGroupBase);
            if (s.step() && sqlite3_column_type(s.raw(), 0) != SQLITE_NULL) last = (std::max)(last, static_cast<int64_t>(sqlite3_column_int64(s.raw(), 0)));
        }
        const int64_t next = last + 1;
        {
            Statement s(db_, "INSERT INTO counters(kind, last) VALUES(?,?) ON CONFLICT(kind) DO UPDATE SET last=excluded.last");
            s.bind(1, kindName(kind)); s.bind(2, next); s.run();
        }
        Statement insert(db_, "INSERT INTO identities(kind, open_id, number, bound) VALUES(?,?,?,0)");
        insert.bind(1, kindName(kind)); insert.bind(2, openId); insert.bind(3, next);
        insert.run();
        return next;
    }

    /// 数字 ID 对应的 OpenID；未知时为空。
    std::string openId(Kind kind, int64_t number) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT open_id FROM identities WHERE kind=? AND number=?");
        s.bind(1, kindName(kind)); s.bind(2, number);
        return s.step() ? s.text(0) : std::string();
    }

    /// 官民绑定：让 OpenID 改用真实号码。号码已被别的 OpenID 占用时返回 false。
    bool bind(Kind kind, const std::string& openId, int64_t realNumber) {
        if (openId.empty() || realNumber <= 0) return false;
        std::lock_guard lock(mu_);
        {
            Statement s(db_, "SELECT open_id FROM identities WHERE kind=? AND number=?");
            s.bind(1, kindName(kind)); s.bind(2, realNumber);
            if (s.step() && s.text(0) != openId) return false;
        }
        Statement s(db_, "INSERT INTO identities(kind, open_id, number, bound) VALUES(?,?,?,1)"
                         " ON CONFLICT(kind, open_id) DO UPDATE SET number=excluded.number, bound=1");
        s.bind(1, kindName(kind)); s.bind(2, openId); s.bind(3, realNumber);
        s.run();
        return true;
    }

    bool bound(Kind kind, const std::string& openId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT bound FROM identities WHERE kind=? AND open_id=?");
        s.bind(1, kindName(kind)); s.bind(2, openId);
        return s.step() && sqlite3_column_int(s.raw(), 0) != 0;
    }

    void markDirect(const std::string& userOpenId) {
        if (userOpenId.empty()) return;
        number(Kind::user, userOpenId);
        std::lock_guard lock(mu_);
        Statement s(db_, "UPDATE identities SET direct=1 WHERE kind='user' AND open_id=?");
        s.bind(1, userOpenId); s.run();
    }
    void unmarkDirect(const std::string& userOpenId) {
        if (userOpenId.empty()) return;
        std::lock_guard lock(mu_);
        Statement s(db_, "UPDATE identities SET direct=0 WHERE kind='user' AND open_id=?");
        s.bind(1, userOpenId); s.run();
    }
    /// 私聊过的用户（OneBot 的好友列表）。
    std::vector<std::string> directUsers() {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT open_id FROM identities WHERE kind='user' AND direct=1 ORDER BY number");
        std::vector<std::string> out;
        while (s.step()) out.push_back(s.text(0));
        return out;
    }
    std::vector<std::string> groups() {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT open_id FROM identities WHERE kind='group' ORDER BY number");
        std::vector<std::string> out;
        while (s.step()) out.push_back(s.text(0));
        return out;
    }

    /// 只记平台给出的非空名称，不让空值或失败覆盖已知名称。
    void rememberName(Kind kind, const std::string& openId, const std::string& name) {
        if (openId.empty() || name.empty() || name == openId || name.size() > 1024) return;
        std::lock_guard lock(mu_);
        Statement s(db_, "INSERT INTO names(kind, open_id, name, updated) VALUES(?,?,?,?)"
                         " ON CONFLICT(kind, open_id) DO UPDATE SET name=excluded.name, updated=excluded.updated");
        s.bind(1, kindName(kind)); s.bind(2, openId); s.bind(3, name); s.bind(4, static_cast<int64_t>(std::time(nullptr)));
        s.run();
    }
    void rememberAvatar(const std::string& userOpenId, const std::string& url) {
        if (userOpenId.empty() || url.empty() || url.size() > 2048) return;
        std::lock_guard lock(mu_);
        Statement s(db_, "INSERT INTO names(kind, open_id, name, updated, avatar) VALUES('user',?,'',?,?)"
                         " ON CONFLICT(kind, open_id) DO UPDATE SET avatar=excluded.avatar");
        s.bind(1, userOpenId); s.bind(2, static_cast<int64_t>(std::time(nullptr))); s.bind(3, url);
        s.run();
    }
    std::string avatar(const std::string& userOpenId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT avatar FROM names WHERE kind='user' AND open_id=?");
        s.bind(1, userOpenId);
        return s.step() ? s.text(0) : std::string();
    }
    std::string name(Kind kind, const std::string& openId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT name FROM names WHERE kind=? AND open_id=?");
        s.bind(1, kindName(kind)); s.bind(2, openId);
        return s.step() ? s.text(0) : std::string();
    }

    /// card 是群昵称（官方 member_nickname）；为空时保留已知的。
    void rememberMember(const std::string& groupOpenId, const std::string& userOpenId, const std::string& role, const std::string& card = {}) {
        if (groupOpenId.empty() || userOpenId.empty()) return;
        std::lock_guard lock(mu_);
        Statement s(db_, "INSERT INTO members(group_id, user_id, role, card, last_seen) VALUES(?,?,?,?,?)"
                         " ON CONFLICT(group_id, user_id) DO UPDATE SET last_seen=excluded.last_seen,"
                         " role=CASE WHEN excluded.role='' THEN members.role ELSE excluded.role END,"
                         " card=CASE WHEN excluded.card='' THEN members.card ELSE excluded.card END");
        s.bind(1, groupOpenId); s.bind(2, userOpenId); s.bind(3, role); s.bind(4, card.size() > 1024 ? std::string() : card);
        s.bind(5, static_cast<int64_t>(std::time(nullptr)));
        s.run();
    }
    void forgetMember(const std::string& groupOpenId, const std::string& userOpenId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "DELETE FROM members WHERE group_id=? AND user_id=?");
        s.bind(1, groupOpenId); s.bind(2, userOpenId); s.run();
    }
    void forgetGroupMembers(const std::string& groupOpenId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "DELETE FROM members WHERE group_id=?");
        s.bind(1, groupOpenId); s.run();
    }
    std::optional<Member> member(const std::string& groupOpenId, const std::string& userOpenId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT group_id, user_id, role, card, last_seen FROM members WHERE group_id=? AND user_id=?");
        s.bind(1, groupOpenId); s.bind(2, userOpenId);
        if (!s.step()) return std::nullopt;
        return Member{s.text(0), s.text(1), s.text(2), s.text(3), sqlite3_column_int64(s.raw(), 4)};
    }
    std::vector<Member> members(const std::string& groupOpenId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT group_id, user_id, role, card, last_seen FROM members WHERE group_id=? ORDER BY last_seen DESC");
        s.bind(1, groupOpenId);
        std::vector<Member> out;
        while (s.step()) out.push_back(Member{s.text(0), s.text(1), s.text(2), s.text(3), sqlite3_column_int64(s.raw(), 4)});
        return out;
    }

    /// 记录一条消息，返回 OneBot message_id。
    int64_t rememberMessage(const Message& m) {
        std::lock_guard lock(mu_);
        Statement s(db_, "INSERT INTO messages(official_id, scene, peer, sender, time, self, message, ref_idx, bot) VALUES(?,?,?,?,?,?,?,?,?)");
        s.bind(1, m.officialId); s.bind(2, static_cast<int64_t>(m.scene)); s.bind(3, m.peer); s.bind(4, m.sender);
        s.bind(5, m.time); s.bind(6, static_cast<int64_t>(m.self ? 1 : 0)); s.bind(7, m.message.dump()); s.bind(8, m.refIdx);
        s.bind(9, m.bot);
        s.run();
        // OneBot 的 message_id 是 int32；超出时取低 31 位，与旧记录冲突的概率可以忽略。
        return sqlite3_last_insert_rowid(db_) & 0x7fffffff;
    }
    std::optional<Message> messageById(int64_t id) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE id=?");
        s.bind(1, id);
        return s.step() ? std::optional<Message>(row(s)) : std::nullopt;
    }
    std::optional<Message> messageByIdForBot(const std::string& bot, int64_t id) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE id=? AND (?='' OR bot=? OR bot='')");
        s.bind(1, id); s.bind(2, bot); s.bind(3, bot);
        return s.step() ? std::optional<Message>(row(s)) : std::nullopt;
    }
    std::optional<Message> messageByOfficialId(const std::string& officialId) {
        if (officialId.empty()) return std::nullopt;
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE official_id=? ORDER BY id DESC LIMIT 1");
        s.bind(1, officialId);
        return s.step() ? std::optional<Message>(row(s)) : std::nullopt;
    }
    std::optional<Message> messageByOfficialIdForBot(const std::string& bot, const std::string& officialId, const std::string& peer = {}) {
        if (officialId.empty()) return std::nullopt;
        std::lock_guard lock(mu_);
        if (peer.empty()) {
            Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE official_id=? AND (?='' OR bot=? OR bot='') ORDER BY id DESC LIMIT 1");
            s.bind(1, officialId); s.bind(2, bot); s.bind(3, bot);
            return s.step() ? std::optional<Message>(row(s)) : std::nullopt;
        }
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE official_id=? AND peer=? AND (?='' OR bot=? OR bot='') ORDER BY id DESC LIMIT 1");
        s.bind(1, officialId); s.bind(2, peer); s.bind(3, bot); s.bind(4, bot);
        return s.step() ? std::optional<Message>(row(s)) : std::nullopt;
    }
    std::optional<Message> messageByRefIdx(const std::string& refIdx) {
        if (refIdx.empty()) return std::nullopt;
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE ref_idx=? ORDER BY id DESC LIMIT 1");
        s.bind(1, refIdx);
        return s.step() ? std::optional<Message>(row(s)) : std::nullopt;
    }
    std::optional<Message> messageByRefIdxForBot(const std::string& bot, const std::string& refIdx) {
        if (refIdx.empty()) return std::nullopt;
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE ref_idx=? AND (?='' OR bot=? OR bot='') ORDER BY id DESC LIMIT 1");
        s.bind(1, refIdx); s.bind(2, bot); s.bind(3, bot);
        return s.step() ? std::optional<Message>(row(s)) : std::nullopt;
    }
    /// 某个会话里最近的消息，新的在前。
    std::vector<Message> recentMessages(const std::string& peer, int limit) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE peer=? ORDER BY id DESC LIMIT ?");
        s.bind(1, peer); s.bind(2, static_cast<int64_t>(limit));
        std::vector<Message> out;
        while (s.step()) out.push_back(row(s));
        return out;
    }
    std::vector<Message> recentMessagesForBot(const std::string& bot, const std::string& peer, int limit) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE peer=? AND (?='' OR bot=? OR bot='') ORDER BY id DESC LIMIT ?");
        s.bind(1, peer); s.bind(2, bot); s.bind(3, bot); s.bind(4, static_cast<int64_t>(limit));
        std::vector<Message> out;
        while (s.step()) out.push_back(row(s));
        return out;
    }
    /// OneBot 历史消息查询（按机器人、会话与场景过滤），按时间从旧到新返回。
    /// anchorId == 0 时取最新 limit 条；anchorId > 0 且 forward == false 取 id <= anchorId 的最近 limit 条；
    /// anchorId > 0 且 forward == true 取 id >= anchorId 的前 limit 条。
    std::vector<Message> conversationHistory(const std::string& bot, const std::string& peer, int sceneFilter,
                                             int64_t anchorId, int limit, bool forward) {
        std::lock_guard lock(mu_);
        std::vector<Message> out;
        const std::string sceneCond = sceneFilter == 1 ? " AND scene=1" : (sceneFilter > 1 ? " AND scene<>1" : "");
        if (anchorId > 0 && forward) {
            const std::string sql = "SELECT " MESSAGE_COLUMNS " FROM messages WHERE peer=? AND (?='' OR bot=? OR bot='')"
                + sceneCond + " AND id>=? ORDER BY id ASC LIMIT ?";
            Statement st(db_, sql.c_str());
            st.bind(1, peer); st.bind(2, bot); st.bind(3, bot); st.bind(4, anchorId); st.bind(5, static_cast<int64_t>(limit));
            while (st.step()) out.push_back(row(st));
            return out;
        }
        const std::string sql = "SELECT " MESSAGE_COLUMNS " FROM messages WHERE peer=? AND (?='' OR bot=? OR bot='')"
            + sceneCond + " AND (?=0 OR id<=?) ORDER BY id DESC LIMIT ?";
        Statement st(db_, sql.c_str());
        st.bind(1, peer); st.bind(2, bot); st.bind(3, bot); st.bind(4, anchorId); st.bind(5, anchorId); st.bind(6, static_cast<int64_t>(limit));
        while (st.step()) out.push_back(row(st));
        std::reverse(out.begin(), out.end());
        return out;
    }
    /// 在当前机器人的最近消息中查找匹配文件名、file_id 或 URL 的媒体段。
    std::optional<nlohmann::json> findAttachmentByFile(const std::string& bot, const std::string& target, int limit = 500) {
        if (target.empty()) return std::nullopt;
        std::lock_guard lock(mu_);
        Statement st(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE (?='' OR bot=? OR bot='') ORDER BY id DESC LIMIT ?");
        st.bind(1, bot); st.bind(2, bot); st.bind(3, static_cast<int64_t>(limit));
        while (st.step()) {
            const auto m = row(st);
            if (!m.message.is_array()) continue;
            for (const auto& seg : m.message) {
                if (!seg.is_object() || !seg.contains("data") || !seg["data"].is_object()) continue;
                const auto type = seg.value("type", std::string());
                if (type != "image" && type != "record" && type != "video" && type != "file") continue;
                const auto& d = seg["data"];
                for (const char* k : {"file", "file_id", "url", "name"}) {
                    if (d.contains(k) && d[k].is_string() && d[k].get_ref<const std::string&>() == target)
                        return std::optional<nlohmann::json>(d);
                }
            }
        }
        return std::nullopt;
    }
    void setRefIdx(int64_t id, const std::string& refIdx) {
        std::lock_guard lock(mu_);
        Statement s(db_, "UPDATE messages SET ref_idx=? WHERE id=? AND ref_idx=''");
        s.bind(1, refIdx); s.bind(2, id); s.run();
    }

    /// 已做官民绑定的身份。
    std::vector<Identity> boundIdentities() {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT i.kind, i.open_id, i.number, i.bound, i.direct, COALESCE(n.name, '') FROM identities i"
                         " LEFT JOIN names n ON n.kind=i.kind AND n.open_id=i.open_id WHERE i.bound=1 ORDER BY i.kind, i.number");
        std::vector<Identity> out;
        while (s.step()) out.push_back(identityRow(s));
        return out;
    }
    /// 按号码、OpenID 或名称查身份。
    std::vector<Identity> searchIdentities(const std::string& query, int limit) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT i.kind, i.open_id, i.number, i.bound, i.direct, COALESCE(n.name, '') FROM identities i"
                         " LEFT JOIN names n ON n.kind=i.kind AND n.open_id=i.open_id"
                         " WHERE i.open_id NOT LIKE 'bot:%' AND (?='' OR CAST(i.number AS TEXT) LIKE ? OR i.open_id LIKE ? OR n.name LIKE ?)"
                         " ORDER BY i.kind, i.number LIMIT ?");
        const auto like = "%" + query + "%";
        s.bind(1, query); s.bind(2, like); s.bind(3, like); s.bind(4, like); s.bind(5, static_cast<int64_t>(limit));
        std::vector<Identity> out;
        while (s.step()) out.push_back(identityRow(s));
        return out;
    }
    /// 解除官民绑定：改回分配的号码。返回新号码，未绑定时返回 0。
    int64_t unbind(Kind kind, const std::string& openId) {
        {
            std::lock_guard lock(mu_);
            Statement check(db_, "SELECT bound FROM identities WHERE kind=? AND open_id=?");
            check.bind(1, kindName(kind)); check.bind(2, openId);
            if (!check.step() || sqlite3_column_int(check.raw(), 0) == 0) return 0;
            Statement s(db_, "DELETE FROM identities WHERE kind=? AND open_id=?");
            s.bind(1, kindName(kind)); s.bind(2, openId); s.run();
        }
        return number(kind, openId);
    }
    /// 全部会话的消息，新的在前，按页取。
    std::vector<Message> recentAll(int limit, int64_t offset) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT " MESSAGE_COLUMNS " FROM messages"
                         " ORDER BY id DESC LIMIT ? OFFSET ?");
        s.bind(1, static_cast<int64_t>(limit)); s.bind(2, offset);
        std::vector<Message> out;
        while (s.step()) out.push_back(row(s));
        return out;
    }
    struct GroupInfo { int64_t memberCount = 0; std::string memo, botRole; int64_t updated = 0; std::string owner, botState; };
    void rememberGroupInfo(const std::string& groupOpenId, const GroupInfo& g) {
        std::lock_guard lock(mu_);
        Statement s(db_, "INSERT INTO group_info(open_id, member_count, memo, bot_role, updated, owner) VALUES(?,?,?,?,?,?)"
                         " ON CONFLICT(open_id) DO UPDATE SET member_count=CASE WHEN excluded.member_count>0 THEN excluded.member_count ELSE group_info.member_count END,"
                         " memo=excluded.memo, bot_role=CASE WHEN excluded.bot_role='' THEN group_info.bot_role ELSE excluded.bot_role END, updated=excluded.updated,"
                         " owner=CASE WHEN excluded.owner='' THEN group_info.owner ELSE excluded.owner END");
        s.bind(1, groupOpenId); s.bind(2, g.memberCount); s.bind(3, g.memo); s.bind(4, g.botRole); s.bind(5, g.updated); s.bind(6, g.owner);
        s.run();
        if (g.owner.empty()) return;
        // 群主换人时，成员表里原来的群主降为普通成员。
        Statement demote(db_, "UPDATE members SET role='member' WHERE group_id=? AND role='owner' AND user_id<>?");
        demote.bind(1, groupOpenId); demote.bind(2, g.owner); demote.run();
        Statement promote(db_, "UPDATE members SET role='owner' WHERE group_id=? AND user_id=?");
        promote.bind(1, groupOpenId); promote.bind(2, g.owner); promote.run();
    }
    void rememberBotRole(const std::string& groupOpenId, const std::string& role) {
        std::lock_guard lock(mu_);
        Statement s(db_, "INSERT INTO group_info(open_id, bot_role) VALUES(?,?) ON CONFLICT(open_id) DO UPDATE SET bot_role=excluded.bot_role");
        s.bind(1, groupOpenId); s.bind(2, role); s.run();
    }
    /// 机器人在群里的状态快照（JSON：member_role、admin_permissions、allow_proactive_msg、recv_msg_setting…）。
    void rememberBotState(const std::string& groupOpenId, const std::string& role, const std::string& state) {
        std::lock_guard lock(mu_);
        Statement s(db_, "INSERT INTO group_info(open_id, bot_role, bot_state) VALUES(?,?,?) ON CONFLICT(open_id) DO UPDATE SET"
                         " bot_role=CASE WHEN excluded.bot_role='' THEN group_info.bot_role ELSE excluded.bot_role END, bot_state=excluded.bot_state");
        s.bind(1, groupOpenId); s.bind(2, role); s.bind(3, state); s.run();
    }
    GroupInfo groupInfo(const std::string& groupOpenId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT member_count, memo, bot_role, updated, owner, bot_state FROM group_info WHERE open_id=?");
        s.bind(1, groupOpenId);
        if (!s.step()) return {};
        return GroupInfo{sqlite3_column_int64(s.raw(), 0), s.text(1), s.text(2), sqlite3_column_int64(s.raw(), 3), s.text(4), s.text(5)};
    }

    /// 消息记录页的筛选条件。时间是 Unix 秒，0 表示不限。
    struct MessageQuery {
        std::string bot, peer, sender, text;
        int scene = 0;              // 0 = 全部；1 = 私聊；2 = 群（含频道）
        int64_t from = 0, to = 0;
        bool ascending = false;
        int limit = 50;
        int64_t offset = 0;
    };
    /// 按条件查消息，返回本页与总数。text 匹配消息内容（JSON 原文）。
    std::pair<std::vector<Message>, int64_t> queryMessages(const MessageQuery& q) {
        std::string where = " WHERE 1=1";
        std::vector<std::variant<std::string, int64_t>> args;
        if (!q.bot.empty()) { where += " AND bot=?"; args.emplace_back(q.bot); }
        if (!q.peer.empty()) { where += " AND peer=?"; args.emplace_back(q.peer); }
        if (q.sender == "@self") where += " AND self=1";
        else if (!q.sender.empty()) { where += " AND sender=?"; args.emplace_back(q.sender); }
        if (q.scene == 1) where += " AND scene=1";
        else if (q.scene > 1) where += " AND scene<>1";
        if (q.from > 0) { where += " AND time>=?"; args.emplace_back(q.from); }
        if (q.to > 0) { where += " AND time<=?"; args.emplace_back(q.to); }
        if (!q.text.empty()) { where += " AND message LIKE ? ESCAPE '!'"; args.emplace_back("%" + likeEscape(jsonEscaped(q.text)) + "%"); }
        auto bindAll = [&](Statement& st) {
            int i = 1;
            for (const auto& a : args) std::visit([&](const auto& v) { st.bind(i++, v); }, a);
            return i;
        };
        std::lock_guard lock(mu_);
        int64_t total = 0;
        {
            Statement st(db_, ("SELECT COUNT(*) FROM messages" + where).c_str());
            bindAll(st);
            if (st.step()) total = sqlite3_column_int64(st.raw(), 0);
        }
        const std::string order = q.ascending ? "ASC" : "DESC";
        Statement st(db_, ("SELECT " MESSAGE_COLUMNS " FROM messages" + where + " ORDER BY time " + order + ", id " + order + " LIMIT ? OFFSET ?").c_str());
        int i = bindAll(st);
        st.bind(i++, static_cast<int64_t>(q.limit)); st.bind(i, q.offset);
        std::vector<Message> out;
        while (st.step()) out.push_back(row(st));
        return {std::move(out), total};
    }

    /// 会话列表：每个会话的最近一条消息，新的在前。bot 为空表示全部机器人。
    struct Conversation { std::string bot, peer; int scene = 0; int64_t time = 0; int64_t count = 0; Message last; };
    std::vector<Conversation> conversations(const std::string& bot, int limit) {
        std::lock_guard lock(mu_);
        Statement st(db_, "SELECT " MESSAGE_COLUMNS ", (SELECT COUNT(*) FROM messages c WHERE c.peer=m.peer) FROM messages m"
                          " WHERE m.id IN (SELECT MAX(id) FROM messages WHERE (?='' OR bot=?) AND peer<>'' GROUP BY peer)"
                          " ORDER BY m.time DESC, m.id DESC LIMIT ?");
        st.bind(1, bot); st.bind(2, bot); st.bind(3, static_cast<int64_t>(limit));
        std::vector<Conversation> out;
        while (st.step()) {
            Conversation c;
            c.last = row(st);
            c.bot = c.last.bot; c.peer = c.last.peer; c.scene = c.last.scene; c.time = c.last.time;
            c.count = sqlite3_column_int64(st.raw(), 10);
            out.push_back(std::move(c));
        }
        return out;
    }
    /// 一个会话的消息，从旧到新。afterId > 0 时取比它新的；否则取 beforeId（0 = 最新）之前的 limit 条。
    std::vector<Message> conversationMessages(const std::string& peer, int64_t beforeId, int64_t afterId, int limit) {
        std::lock_guard lock(mu_);
        std::vector<Message> out;
        if (afterId > 0) {
            Statement st(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE peer=? AND id>? ORDER BY id ASC LIMIT ?");
            st.bind(1, peer); st.bind(2, afterId); st.bind(3, static_cast<int64_t>(limit));
            while (st.step()) out.push_back(row(st));
            return out;
        }
        Statement st(db_, "SELECT " MESSAGE_COLUMNS " FROM messages WHERE peer=? AND (?=0 OR id<?) ORDER BY id DESC LIMIT ?");
        st.bind(1, peer); st.bind(2, beforeId); st.bind(3, beforeId); st.bind(4, static_cast<int64_t>(limit));
        while (st.step()) out.push_back(row(st));
        std::reverse(out.begin(), out.end());
        return out;
    }
    /// 出现过的发送者与会话（消息记录页的筛选下拉用），近的在前。
    std::vector<std::pair<std::string, std::string>> senders(int limit) {
        std::lock_guard lock(mu_);
        Statement st(db_, "SELECT m.sender, COALESCE(n.name, '') FROM messages m LEFT JOIN names n ON n.kind='user' AND n.open_id=m.sender"
                          " WHERE m.sender<>'' GROUP BY m.sender ORDER BY MAX(m.id) DESC LIMIT ?");
        st.bind(1, static_cast<int64_t>(limit));
        std::vector<std::pair<std::string, std::string>> out;
        while (st.step()) out.emplace_back(st.text(0), st.text(1));
        return out;
    }

    int64_t count(const char* table) {
        std::lock_guard lock(mu_);
        Statement s(db_, (std::string("SELECT COUNT(*) FROM ") + table).c_str());
        return s.step() ? sqlite3_column_int64(s.raw(), 0) : 0;
    }

    /// 记一票，返回这个（官方群, 真实群号）组合目前的票数。
    int addGroupVote(const std::string& groupOpen, int64_t realGroup, int64_t qq) {
        std::lock_guard lock(mu_);
        {
            Statement s(db_, "INSERT OR IGNORE INTO group_votes(group_open, real_group, qq, time) VALUES(?,?,?,?)");
            s.bind(1, groupOpen); s.bind(2, realGroup); s.bind(3, qq); s.bind(4, static_cast<int64_t>(std::time(nullptr))); s.run();
        }
        Statement s(db_, "SELECT COUNT(*) FROM group_votes WHERE group_open=? AND real_group=?");
        s.bind(1, groupOpen); s.bind(2, realGroup);
        return s.step() ? sqlite3_column_int(s.raw(), 0) : 0;
    }
    void clearGroupVotes(const std::string& groupOpen) {
        std::lock_guard lock(mu_);
        Statement s(db_, "DELETE FROM group_votes WHERE group_open=?");
        s.bind(1, groupOpen); s.run();
    }
    /// 等待确认的群：[{group_open, real_group, votes}]
    std::vector<std::tuple<std::string, int64_t, int>> pendingGroups() {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT group_open, real_group, COUNT(*) FROM group_votes GROUP BY group_open, real_group ORDER BY MAX(time) DESC");
        std::vector<std::tuple<std::string, int64_t, int>> out;
        while (s.step()) out.emplace_back(s.text(0), sqlite3_column_int64(s.raw(), 1), sqlite3_column_int(s.raw(), 2));
        return out;
    }
    std::optional<int64_t> boundNumber(Kind kind, const std::string& openId) {
        std::lock_guard lock(mu_);
        Statement s(db_, "SELECT number FROM identities WHERE kind=? AND open_id=? AND bound=1");
        s.bind(1, kindName(kind)); s.bind(2, openId);
        if (s.step()) return sqlite3_column_int64(s.raw(), 0);
        return std::nullopt;
    }

    /// 删除早于 cutoff 的消息索引。
    void pruneMessages(int64_t cutoff) {
        std::lock_guard lock(mu_);
        Statement s(db_, "DELETE FROM messages WHERE time<?");
        s.bind(1, cutoff); s.run();
    }

private:
    class Statement {
    public:
        Statement(sqlite3* db, const char* sql) : db_(db) {
            if (sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr) != SQLITE_OK)
                throw std::runtime_error(std::string("SQL 准备失败：") + sqlite3_errmsg(db));
        }
        ~Statement() { sqlite3_finalize(stmt_); }
        void bind(int i, const std::string& v) { sqlite3_bind_text(stmt_, i, v.c_str(), static_cast<int>(v.size()), SQLITE_TRANSIENT); }
        void bind(int i, const char* v) { sqlite3_bind_text(stmt_, i, v, -1, SQLITE_TRANSIENT); }
        void bind(int i, int64_t v) { sqlite3_bind_int64(stmt_, i, v); }
        bool step() {
            const int rc = sqlite3_step(stmt_);
            if (rc == SQLITE_ROW) return true;
            if (rc == SQLITE_DONE) return false;
            throw std::runtime_error(std::string("SQL 执行失败：") + sqlite3_errmsg(db_));
        }
        void run() { step(); }
        std::string text(int col) const {
            const auto* p = sqlite3_column_text(stmt_, col);
            return p ? std::string(reinterpret_cast<const char*>(p), sqlite3_column_bytes(stmt_, col)) : std::string();
        }
        sqlite3_stmt* raw() const { return stmt_; }
    private:
        sqlite3* db_;
        sqlite3_stmt* stmt_ = nullptr;
    };

    static Identity identityRow(Statement& s) {
        Identity i;
        i.kind = s.text(0) == "group" ? Kind::group : Kind::user;
        i.openId = s.text(1);
        i.number = sqlite3_column_int64(s.raw(), 2);
        i.bound = sqlite3_column_int(s.raw(), 3) != 0;
        i.direct = sqlite3_column_int(s.raw(), 4) != 0;
        i.name = s.text(5);
        return i;
    }

    static Message row(Statement& s) {
        Message m;
        m.id = sqlite3_column_int64(s.raw(), 0) & 0x7fffffff;
        m.officialId = s.text(1);
        m.scene = sqlite3_column_int(s.raw(), 2);
        m.peer = s.text(3);
        m.sender = s.text(4);
        m.time = sqlite3_column_int64(s.raw(), 5);
        m.self = sqlite3_column_int(s.raw(), 6) != 0;
        m.message = nlohmann::json::parse(s.text(7), nullptr, false);
        if (!m.message.is_array()) m.message = nlohmann::json::array();
        m.refIdx = s.text(8);
        m.bot = s.text(9);
        return m;
    }

    /// 消息存的是 JSON；搜索词按 JSON 字符串转义后再比，引号与换行才对得上。
    static std::string jsonEscaped(const std::string& text) {
        auto dumped = nlohmann::json(text).dump(-1, ' ', false, nlohmann::json::error_handler_t::replace);
        return dumped.size() >= 2 ? dumped.substr(1, dumped.size() - 2) : std::string();
    }
    /// LIKE 的通配符用 ! 转义。
    static std::string likeEscape(const std::string& text) {
        std::string out;
        for (char c : text) { if (c == '%' || c == '_' || c == '!') out += '!'; out += c; }
        return out;
    }

    std::optional<int64_t> numberLocked(Kind kind, const std::string& openId) {
        Statement s(db_, "SELECT number FROM identities WHERE kind=? AND open_id=?");
        s.bind(1, kindName(kind)); s.bind(2, openId);
        if (s.step()) return sqlite3_column_int64(s.raw(), 0);
        return std::nullopt;
    }
    bool hasColumn(const char* table, const char* column) {
        Statement s(db_, (std::string("PRAGMA table_info(") + table + ")").c_str());
        while (s.step()) if (s.text(1) == column) return true;
        return false;
    }
    void exec(const char* sql) {
        char* error = nullptr;
        if (sqlite3_exec(db_, sql, nullptr, nullptr, &error) != SQLITE_OK) {
            const std::string message = error ? error : "未知错误";
            sqlite3_free(error);
            throw std::runtime_error(std::string("初始化数据库失败：") + message);
        }
    }

    std::mutex mu_;
    sqlite3* db_ = nullptr;
};

}  // namespace catofficial::app
