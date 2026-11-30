#include <Geode/Geode.hpp>
#include <Geode/modify/PlayLayer.hpp>
#include <Geode/modify/CCEGLView.hpp>
#include <Geode/utils/web.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <deque>
#include <mutex>
#include <thread>

#include "gif.hpp"

using namespace geode::prelude;

// ---------------------------------------------------------------------------
// Config
// ---------------------------------------------------------------------------
static constexpr int   CAP_FPS      = 15;     // frames per second recorded
static constexpr int   CAP_WIDTH    = 384;    // recorded width (height follows aspect)
static constexpr float POST_DEATH_S = 0.45f;  // keep recording a bit to catch the explosion
static constexpr size_t MAX_UPLOAD  = 9'500'000; // Discord webhook limit is 10 MB

using Clock = std::chrono::steady_clock;

struct Frame {
    double t;
    std::vector<uint8_t> rgb;
};

struct DeathInfo {
    std::string levelName;
    int levelID = 0;
    int percent = 0;
    int oldBest = 0;
    bool newBest = false;
    bool practice = false;
    bool platformer = false;
    int attempts = 0;
};

static std::deque<Frame> g_frames;
static int g_fw = 0, g_fh = 0;
static double g_lastCap = -1.0;
static std::vector<uint8_t> g_readBuf;

static bool g_pending = false;
static double g_pendingAt = 0.0;
static DeathInfo g_pendingInfo;

static std::atomic<int> g_encoding{0};
static std::array<async::TaskHolder<web::WebResponse>, 4> g_holders;
static size_t g_holderIdx = 0;

static double nowSec() {
    using namespace std::chrono;
    return duration<double>(Clock::now().time_since_epoch()).count();
}

static float clipSeconds() {
    return static_cast<float>(Mod::get()->getSettingValue<double>("clip-seconds"));
}

// ---------------------------------------------------------------------------
// Discord upload
// ---------------------------------------------------------------------------
static std::string jsonEscape(std::string const& s) {
    std::string o;
    for (unsigned char c : s) {
        switch (c) {
            case '"': o += "\\\""; break;
            case '\\': o += "\\\\"; break;
            case '\n': o += "\\n"; break;
            case '\r': o += "\\r"; break;
            case '\t': o += "\\t"; break;
            default:
                if (c < 0x20) o += fmt::format("\\u{:04x}", c);
                else o += static_cast<char>(c);
        }
    }
    return o;
}

static void notify(std::string const& msg, NotificationIcon icon = NotificationIcon::Info) {
    log::info("{}", msg);
    queueInMainThread([msg, icon] { Notification::create(msg, icon, 2.5f)->show(); });
}

static std::string webhookUrl() {
    auto url = Mod::get()->getSettingValue<std::string>("webhook-url");
    while (!url.empty() && (url.back() == ' ' || url.back() == '*' || url.back() == '\n' || url.back() == '\r')) url.pop_back();
    while (!url.empty() && (url.front() == ' ' || url.front() == '*')) url.erase(url.begin());
    return url;
}

static void sendToDiscord(DeathInfo info, std::vector<uint8_t> gif) {
    auto url = webhookUrl();
    if (url.empty()) return;

    int best = std::max(info.oldBest, info.percent);
    std::string title = info.newBest
        ? fmt::format("NEW BEST! Died at {}% on {}", info.percent, info.levelName)
        : fmt::format("Died at {}% on {}", info.percent, info.levelName);
    std::string desc = fmt::format(
        "**Level:** {} (ID {})\\n**Died at:** {}%\\n**Best:** {}%{}\\n**Attempt:** {}{}",
        jsonEscape(info.levelName), info.levelID, info.percent, best,
        info.newBest ? fmt::format(" (was {}%)", info.oldBest) : "",
        info.attempts,
        info.practice ? "\\n*Practice mode*" : ""
    );
    auto user = Mod::get()->getSettingValue<std::string>("discord-user");
    bool isId = !user.empty() && std::all_of(user.begin(), user.end(), [](char ch) { return ch >= '0' && ch <= '9'; });
    std::string who = isId ? fmt::format("<@{}>", user) : (user.empty() ? "" : "@" + jsonEscape(user));
    std::string content = who.empty() ? "" : fmt::format("{} died at {}%{}", who, info.percent, info.newBest ? " - new best!" : "");
    int color = info.newBest ? 0x2ECC71 : 0xE74C3C;

    std::string payload = fmt::format(
        R"({{"username":"GD Death Clips","content":"{}","allowed_mentions":{{"parse":["users"]}},"embeds":[{{"title":"{}","description":"{}","color":{},"image":{{"url":"attachment://death.gif"}}}}],"attachments":[{{"id":0,"filename":"death.gif"}}]}})",
        content, jsonEscape(title), desc, color
    );

    web::MultipartForm form;
    form.param("payload_json", payload);
    form.file("files[0]", gif, "death.gif", "image/gif");

    web::WebRequest req;
    req.bodyMultipart(form);

    auto& holder = g_holders[g_holderIdx++ % g_holders.size()];
    holder.spawn(req.post(url), [](web::WebResponse res) {
        if (res.ok()) {
            notify("Death clip sent to Discord!", NotificationIcon::Success);
        } else {
            auto body = res.string().unwrapOr("");
            if (body.size() > 120) body = body.substr(0, 120);
            notify(fmt::format("Discord error {}: {}", res.code(), body), NotificationIcon::Error);
        }
    });
}

// Encodes frames on a background thread, shrinking if over Discord's limit.
static void encodeAndSend(DeathInfo info, std::vector<Frame> frames, int w, int h) {
    g_encoding++;
    std::thread([info = std::move(info), frames = std::move(frames), w, h]() mutable {
        std::vector<uint8_t> result;
        int step = 1;     // frame skip
        int scale = 1;    // spatial downscale
        for (int attempt = 0; attempt < 4; ++attempt) {
            int ow = w / scale, oh = h / scale;
            int delay = (100 * step) / CAP_FPS; // centiseconds
            gifenc::Encoder enc(ow, oh, std::max(delay, 2));
            std::vector<uint8_t> buf(size_t(ow) * oh * 3);
            for (size_t i = 0; i < frames.size(); i += step) {
                auto const& src = frames[i].rgb;
                if (scale == 1) {
                    enc.addFrame(src.data());
                } else {
                    for (int y = 0; y < oh; ++y)
                        for (int x = 0; x < ow; ++x)
                            for (int c = 0; c < 3; ++c)
                                buf[(size_t(y) * ow + x) * 3 + c] = src[(size_t(y * scale) * w + x * scale) * 3 + c];
                    enc.addFrame(buf.data());
                }
            }
            result = std::move(enc.finish());
            if (result.size() <= MAX_UPLOAD) break;
            if (attempt % 2 == 0) step *= 2; else scale *= 2;
        }
        queueInMainThread([info = std::move(info), result = std::move(result)]() mutable {
            g_encoding--;
            if (result.size() <= MAX_UPLOAD) sendToDiscord(std::move(info), std::move(result));
            else notify("Clip too large to upload", NotificationIcon::Error);
        });
    }).detach();
}

static void finishPendingDeath() {
    g_pending = false;
    double cutoff = nowSec() - clipSeconds() - POST_DEATH_S;
    std::vector<Frame> clip;
    for (auto const& f : g_frames)
        if (f.t >= cutoff) clip.push_back(f);
    if (clip.size() < 2 || g_fw == 0) { notify(fmt::format("No frames recorded ({})", clip.size()), NotificationIcon::Error); return; }
    if (g_encoding.load() >= 2) { log::info("Skipping clip, encoder busy"); return; }
    encodeAndSend(g_pendingInfo, std::move(clip), g_fw, g_fh);
}

// ---------------------------------------------------------------------------
// Frame capture (rolling buffer of the last few seconds)
// ---------------------------------------------------------------------------
static void captureFrame() {
    auto pl = PlayLayer::get();
    if (!pl || !Mod::get()->getSettingValue<bool>("enabled")) {
        if (!g_frames.empty()) g_frames.clear();
        g_pending = false;
        return;
    }
    if (webhookUrl().empty()) return;

    double t = nowSec();
    if (g_pending && t >= g_pendingAt) finishPendingDeath();
    if (g_lastCap >= 0 && t - g_lastCap < 1.0 / CAP_FPS) return;
    g_lastCap = t;

    GLint vp[4];
    glGetIntegerv(GL_VIEWPORT, vp);
    int sw = vp[2], sh = vp[3];
    if (sw <= 0 || sh <= 0) return;

    int ow = std::min(CAP_WIDTH, sw);
    int oh = std::max(2, sh * ow / sw) & ~1;
    if (ow != g_fw || oh != g_fh) { g_frames.clear(); g_fw = ow; g_fh = oh; }

    g_readBuf.resize(size_t(sw) * sh * 4);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(vp[0], vp[1], sw, sh, GL_RGBA, GL_UNSIGNED_BYTE, g_readBuf.data());

    Frame f;
    f.t = t;
    f.rgb.resize(size_t(ow) * oh * 3);
    // Box-ish downsample (nearest with 2x2 average) and flip vertically
    for (int y = 0; y < oh; ++y) {
        int sy = (sh - 1) - (y * sh / oh);
        int sy2 = std::max(0, sy - 1);
        for (int x = 0; x < ow; ++x) {
            int sx = x * sw / ow;
            int sx2 = std::min(sw - 1, sx + 1);
            auto p = [&](int px, int py, int c) { return int(g_readBuf[(size_t(py) * sw + px) * 4 + c]); };
            for (int c = 0; c < 3; ++c) {
                int v = (p(sx, sy, c) + p(sx2, sy, c) + p(sx, sy2, c) + p(sx2, sy2, c)) / 4;
                f.rgb[(size_t(y) * ow + x) * 3 + c] = uint8_t(v);
            }
        }
    }
    g_frames.push_back(std::move(f));

    double keep = 8.0 + POST_DEATH_S + 0.5;
    while (!g_frames.empty() && t - g_frames.front().t > keep) g_frames.pop_front();
}

class $modify(DCEGLView, CCEGLView) {
    void swapBuffers() {
        captureFrame();
        CCEGLView::swapBuffers();
    }
};

// ---------------------------------------------------------------------------
// Death detection
// ---------------------------------------------------------------------------
class $modify(DCPlayLayer, PlayLayer) {
    struct Fields {
        bool handledDeath = false;
    };

    void destroyPlayer(PlayerObject* player, GameObject* obj) {
        int oldBestNormal = m_level ? m_level->m_normalPercent.value() : 0;
        int oldBestPractice = m_level ? m_level->m_practicePercent : 0;

        PlayLayer::destroyPlayer(player, obj);

        if (!player || !player->m_isDead || m_fields->handledDeath) return;
        m_fields->handledDeath = true;

        auto mod = Mod::get();
        if (!mod->getSettingValue<bool>("enabled")) return;
        if (webhookUrl().empty()) return;
        if (m_isPracticeMode && !mod->getSettingValue<bool>("include-practice")) return;

        DeathInfo info;
        info.levelName = m_level ? std::string(m_level->m_levelName) : "Unknown";
        info.levelID = m_level ? m_level->m_levelID.value() : 0;
        info.percent = this->getCurrentPercentInt();
        info.practice = m_isPracticeMode;
        info.platformer = m_isPlatformer;
        info.oldBest = m_isPracticeMode ? oldBestPractice : oldBestNormal;
        info.newBest = info.percent > info.oldBest;
        info.attempts = m_attempts;

        if (info.percent < mod->getSettingValue<int64_t>("min-percent")) return;
        if (mod->getSettingValue<bool>("only-new-best") && !info.newBest) return;

        g_pendingInfo = std::move(info);
        g_pending = true;
        g_pendingAt = nowSec() + POST_DEATH_S;
    }

    void resetLevel() {
        // Grab the clip before the buffer is wiped for the new attempt
        if (g_pending) finishPendingDeath();
        PlayLayer::resetLevel();
        m_fields->handledDeath = false;
        g_frames.clear();
    }

    void onQuit() {
        if (g_pending) finishPendingDeath();
        PlayLayer::onQuit();
    }
};
