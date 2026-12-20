#include "Tiers.hpp"
#include <Geode/Geode.hpp>
#include <Geode/utils/web.hpp>
#include <unordered_map>
#include <vector>

using namespace geode::prelude;

namespace tiers {

struct Raw {
    int id;
    int pos;
    std::string name;
};

static std::vector<Raw> s_demonlist;
static std::vector<Raw> s_ill;
static std::unordered_map<int, Entry> s_map;
static std::vector<Raw> s_pcPages[2];
static bool s_pcDone[2] = {false, false};

static void rebuild() {
    s_map.clear();
    bool useIll = Mod::get()->getSettingValue<bool>("use-ill");
    bool useDl = Mod::get()->getSettingValue<bool>("use-demonlist");
    if (useIll) {
        for (auto& r : s_ill) {
            int t = fromILL(r.pos);
            if (t) s_map[r.id] = Entry{t, true, r.pos, r.name};
        }
    }
    if (useDl) {
        // the Demonlist wins when a level is on both lists (it has been verified)
        for (auto& r : s_demonlist) {
            int t = fromDemonlist(r.pos);
            if (t) s_map[r.id] = Entry{t, false, r.pos, r.name};
        }
    }
}

static matjson::Value toJson(const std::vector<Raw>& v) {
    auto arr = matjson::Value::array();
    for (auto& r : v) {
        auto o = matjson::Value::object();
        o["id"] = r.id;
        o["pos"] = r.pos;
        o["name"] = r.name;
        arr.push(o);
    }
    return arr;
}

static std::vector<Raw> fromJson(const matjson::Value& v) {
    std::vector<Raw> out;
    if (!v.isArray()) return out;
    for (auto& o : v) {
        auto id = o.get<int>("id");
        auto pos = o.get<int>("pos");
        if (!id || !pos) continue;
        out.push_back({id.unwrap(), pos.unwrap(), o.get<std::string>("name").unwrapOr("")});
    }
    return out;
}

static void saveCache() {
    auto root = matjson::Value::object();
    root["demonlist"] = toJson(s_demonlist);
    root["ill"] = toJson(s_ill);
    (void)utils::file::writeString(Mod::get()->getSaveDir() / "lists.json", root.dump(0));
}

static void loadCache() {
    auto text = utils::file::readString(Mod::get()->getSaveDir() / "lists.json");
    if (!text) return;
    auto json = matjson::parse(text.unwrap());
    if (!json) return;
    auto root = json.unwrap();
    if (root.contains("demonlist")) s_demonlist = fromJson(root["demonlist"]);
    if (root.contains("ill")) s_ill = fromJson(root["ill"]);
    rebuild();
    log::info("More Demons: cached lists loaded ({} Demonlist, {} ILL)", s_demonlist.size(), s_ill.size());
}

static int intFrom(const matjson::Value& v) {
    if (v.isNumber()) return (int)v.asInt().unwrapOr(0);
    if (v.isString()) return utils::numFromString<int>(v.asString().unwrapOr("")).unwrapOr(0);
    return 0;
}

static void finishPointercrate() {
    if (!s_pcDone[0] || !s_pcDone[1]) return;
    std::vector<Raw> all = s_pcPages[0];
    all.insert(all.end(), s_pcPages[1].begin(), s_pcPages[1].end());
    if (all.size() < 50) {
        log::warn("More Demons: Demonlist download incomplete ({} levels), keeping the cached list", all.size());
        return;
    }
    std::unordered_map<int, Raw> byPos;
    for (auto& r : all) byPos[r.pos] = r;
    s_demonlist.clear();
    for (auto& [_, r] : byPos) s_demonlist.push_back(r);
    rebuild();
    saveCache();
    log::info("More Demons: Demonlist loaded ({} levels)", s_demonlist.size());
}

static void fetchPointercratePage(int page) {
    auto url = fmt::format("https://pointercrate.com/api/v2/demons/listed/?limit=100&after={}", page * 100);
    spawn(web::WebRequest().userAgent("MoreDemons-Geode/1.0").timeout(asp::Duration::fromSecs(30)).get(url),
        [page](web::WebResponse res) {
            s_pcDone[page] = true;
            s_pcPages[page].clear();
            if (!res.ok()) {
                log::warn("More Demons: Demonlist page {} failed (HTTP {})", page, res.code());
                return finishPointercrate();
            }
            auto json = res.json();
            if (json && json.unwrap().isArray()) {
                for (auto& d : json.unwrap()) {
                    int pos = d.get<int>("position").unwrapOr(0);
                    int id = d.contains("level_id") ? intFrom(d["level_id"]) : 0;
                    if (pos <= 0 || pos > 150 || id <= 0) continue;
                    s_pcPages[page].push_back({id, pos, d.get<std::string>("name").unwrapOr("")});
                }
            }
            finishPointercrate();
        });
}

static void fetchILL() {
    spawn(web::WebRequest().userAgent("MoreDemons-Geode/1.0").timeout(asp::Duration::fromSecs(30)).get("https://api.impossiblelevels.com/api/Levels"),
        [](web::WebResponse res) {
            if (!res.ok()) {
                log::warn("More Demons: Impossible Levels List failed (HTTP {})", res.code());
                return;
            }
            auto json = res.json();
            if (!json || !json.unwrap().isArray()) {
                log::warn("More Demons: Impossible Levels List sent an unexpected reply");
                return;
            }
            std::vector<Raw> out;
            for (auto& l : json.unwrap()) {
                if (l.contains("visible") && l["visible"].isBool() && !l["visible"].asBool().unwrapOr(true)) continue;
                int id = 0;
                for (auto key : {"levelId", "levelID", "level_id", "id"}) {
                    if (l.contains(key)) { id = intFrom(l[key]); if (id > 0) break; }
                }
                int rank = 0;
                for (auto key : {"rank", "position", "placement"}) {
                    if (l.contains(key)) { rank = intFrom(l[key]); if (rank > 0) break; }
                }
                if (id <= 0 || rank <= 0) continue;
                out.push_back({id, rank, l.get<std::string>("name").unwrapOr("")});
            }
            if (out.size() < 20) {
                log::warn("More Demons: Impossible Levels List looked empty ({}), keeping the cached list", out.size());
                return;
            }
            s_ill = std::move(out);
            rebuild();
            saveCache();
            log::info("More Demons: Impossible Levels List loaded ({} levels)", s_ill.size());
        });
}

void start() {
    loadCache();
    fetchPointercratePage(0);
    fetchPointercratePage(1);
    fetchILL();
}

std::optional<Entry> find(int levelID) {
    auto it = s_map.find(levelID);
    if (it == s_map.end()) return std::nullopt;
    return it->second;
}

int demonlistCount() { return (int)s_demonlist.size(); }
int illCount() { return (int)s_ill.size(); }

$on_mod(Loaded) {
    listenForSettingChanges<bool>("use-ill", [](bool) { rebuild(); });
    listenForSettingChanges<bool>("use-demonlist", [](bool) { rebuild(); });
}

}  // namespace tiers
