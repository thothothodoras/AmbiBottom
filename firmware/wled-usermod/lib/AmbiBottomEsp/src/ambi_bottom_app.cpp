#include "ambi_bottom_app.h"

#if __has_include(<cjson/cJSON.h>)
#include <cjson/cJSON.h>
#else
#include <cJSON.h>  // ESP-IDF "json" component
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <deque>
#include <thread>
#include <map>
#include <mutex>
#include <new>

#include "ambi_dtls.h"
#include "bridge_identity.hpp"
#include "color_pipeline.hpp"
#include "hue_core.hpp"
#include "jointspace_fetch.hpp"
#include "huestream.hpp"
#include "settings.hpp"
#include "ssdp_text.hpp"
#include "stream_renderer.hpp"
#include "strip_stats.hpp"
#include "tv_lock.hpp"

namespace ambi_bottom {

namespace {

// v0.74.1: the look of the author's TV (2026-12-04, Philips 65OLED707, WS2812B 30 LED/m, eye-tuned at Ambilight 3):
// colours like the TV's own LEDs × 4, per-hue table, the camera calibration matrix of that strip, LED black,
// dithering, dark white point, zones blend with lamp corners. Hardware and safety fields (LED count, current
// limit, mA per LED) are NOT here: a fresh install keeps the safe library defaults for those.
const char* first_install_json() {
    return R"({"hue_internal":true,"internal_gain":4,"hue_fix":true,)"
           R"("hue_table":[3,1,1.05,22,1,1.05,-12,1.1,1.1,9,1,1,11,1.08,1,8,1.25,1,-1,1.22,1,-6,1.14,1,-8,1.15,1,15,1.05,1,21,1.03,1.1,16,1,1.1],)"
           R"("cm_on":true,"cm":[0.7087,0.06,0,0.0056,0.33,0.03,0.01,0,0.3364],"wb_g":0.38,"wb_b":0.22,"wb_keep_pure":false,)"
           R"("black_mode":"led","black_r":3,"black_g":4,"black_b":7,"black_led_r":1.4,"black_led_g":1,"black_led_b":0.85,)"
           R"("dither":true,"dark_white":true,"blend_mode":"zones_mid","corner_mode":"lamp","edge_leds":4,"edge_strength":0.8})";
}
color_pipeline::Settings first_install_settings() {
    color_pipeline::Settings s;
    cJSON* o = cJSON_Parse(first_install_json());
    if (cJSON_IsObject(o)) settings::merge_json(s, o);
    if (o) cJSON_Delete(o);
    settings::sanitize(s);
    return s;
}

double mono_s() {
    return std::chrono::duration<double>(std::chrono::steady_clock::now().time_since_epoch()).count();
}

// v0.76 (user 2026-12-06): the boot intro. While the TV boots, its Ambilight plays a ~18 s flow in Google's four
// colours (video 2026-12-06: left red -> purple -> blue, then dims; right green -> yellow; the colours start ~2 s
// after the Philips logo). The TV's Hue app is not running yet, so nothing reaches us: the strip plays its own
// version. Keys: time (s), left end colour, right end colour (sRGB 0..255); between keys the colour moves in
// linear light (red -> blue passes purple, as on the TV). The strip's middle mixes the two ends.
struct IntroKey {
    double t;
    uint8_t l[3], r[3];
};
const IntroKey kIntroKeys[] = {
    {0.0, {0, 0, 0}, {0, 0, 0}},
    {0.6, {234, 67, 53}, {52, 168, 83}},     // red | green
    {2.0, {234, 67, 53}, {52, 168, 83}},
    {5.0, {66, 133, 244}, {52, 168, 83}},    // blue | green
    {9.0, {66, 133, 244}, {52, 168, 83}},
    {11.5, {66, 133, 244}, {251, 188, 5}},   // blue | yellow
    {15.8, {66, 133, 244}, {251, 188, 5}},   // v0.79: both full to the end (video 2026-12-06 21:48: TV 17.1 s)
    {16.6, {0, 0, 0}, {251, 188, 5}},        // the left side dims first
    {17.2, {0, 0, 0}, {0, 0, 0}},
};
// The level the TV's frames carry for full colours at the author's Ambilight brightness 3/10 (bri8 77 for white,
// red, green, blue and yellow alike, results/patterns 2026-11-06); the strip settings (internal gain, brightness,
// the current limit) then apply as to any frame.
constexpr double kIntroLevel = 77.0 / 255.0;

double srgb_lin(double c) { return c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4); }
double lin_srgb(double c) { return c <= 0.0031308 ? 12.92 * c : 1.055 * std::pow(c, 1.0 / 2.4) - 0.055; }

}  // namespace

double intro_length_s() { return kIntroLengthDefault; }

void intro_colour(double t, double u, double out[3], double length) {
    constexpr size_t n = sizeof(kIntroKeys) / sizeof(kIntroKeys[0]);
    // v0.80: the last three keys (hold / left dark / end) move with the length, as offsets from the table's end
    const double table_end = kIntroKeys[n - 1].t;
    length = std::max(13.0, std::min(20.0, length));
    auto key_t = [&](size_t i) { return i + 3 >= n ? kIntroKeys[i].t - table_end + length : kIntroKeys[i].t; };
    out[0] = out[1] = out[2] = 0.0;
    if (t <= 0.0 || t >= length) return;
    size_t k = 0;
    while (k + 2 < n && t >= key_t(k + 1)) ++k;
    const IntroKey& a = kIntroKeys[k];
    const IntroKey& b = kIntroKeys[k + 1];
    const double at = key_t(k), bt = key_t(k + 1);
    const double f = std::max(0.0, std::min(1.0, (t - at) / (bt - at)));
    u = std::max(0.0, std::min(1.0, u));
    const double w = u <= 0.25 ? 0.0 : u >= 0.75 ? 1.0 : (u - 0.25) / 0.5;
    const double ws = w * w * (3.0 - 2.0 * w);  // smoothstep: the ends keep their side's colour
    for (int c = 0; c < 3; ++c) {
        const double l = srgb_lin(a.l[c] / 255.0) * (1.0 - f) + srgb_lin(b.l[c] / 255.0) * f;
        const double r = srgb_lin(a.r[c] / 255.0) * (1.0 - f) + srgb_lin(b.r[c] / 255.0) * f;
        out[c] = lin_srgb(l * (1.0 - ws) + r * ws);
    }
}

namespace {

// v0.76: an sRGB colour (0..1) as a Hue stream channel: xy from the Wide Gamut D65 matrix (the inverse of the one
// xy_bri_to_rgb() uses), bri = the TV-like level times the colour's brightest channel.
// v0.78: gain = the user's intro brightness (1 = kIntroLevel). white = the power-on case: where the colour is dark
// (its start, the end, a side that fades) the channel is the TV's black floor (xy and bri of the floor the TV sends
// for a black picture), so the renderer shows the near-black white the way it does for the TV. v0.80: no xy glide
// any more - the colour fades in its own xy to near dark, then the floor (the TV fades to dark, then white).
constexpr uint16_t kBootWhiteX16 = 20176, kBootWhiteY16 = 21194, kBootWhiteBri16 = 4112;  // = the TV's floor
constexpr double kIntroWhiteBelow = 0.06;  // v0.80: colour (max channel, 0..1) below this = the white
huestream::Channel intro_channel(const std::string& id, const double c[3], double gain = 1.0, bool white = false) {
    const double r = srgb_lin(c[0]), g = srgb_lin(c[1]), b = srgb_lin(c[2]);
    const double X = r * 0.664511 + g * 0.154324 + b * 0.162028;
    const double Y = r * 0.283881 + g * 0.668433 + b * 0.047685;
    const double Z = r * 0.000088 + g * 0.072310 + b * 0.986039;
    const double m = std::max({c[0], c[1], c[2]});
    const double sum = X + Y + Z, level = std::min(1.0, kIntroLevel * gain * m);
    auto u16 = [](double v) { return static_cast<uint16_t>(std::lround(std::max(0.0, std::min(1.0, v)) * 65535.0)); };
    if (white && (sum <= 1e-6 || m < kIntroWhiteBelow)) return huestream::Channel{id, kBootWhiteX16, kBootWhiteY16, kBootWhiteBri16};
    if (sum <= 1e-6 || level < 0.004) return huestream::Channel{id, 0, 0, 0};
    return huestream::Channel{id, u16(X / sum), u16(Y / sum), u16(level)};
}

std::string to_hex(const uint8_t* data, size_t len) {
    static const char* digits = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(digits[data[i] >> 4]);
        out.push_back(digits[data[i] & 15]);
    }
    return out;
}

std::vector<uint8_t> from_hex(const std::string& hex) {
    auto val = [](char c) -> int {
        if (c >= '0' && c <= '9') return c - '0';
        if (c >= 'a' && c <= 'f') return c - 'a' + 10;
        if (c >= 'A' && c <= 'F') return c - 'A' + 10;
        return -1;
    };
    std::vector<uint8_t> out;
    if (hex.size() % 2 != 0) return out;
    for (size_t i = 0; i < hex.size(); i += 2) {
        const int hi = val(hex[i]), lo = val(hex[i + 1]);
        if (hi < 0 || lo < 0) return {};
        out.push_back(static_cast<uint8_t>(hi * 16 + lo));
    }
    return out;
}

// ---- pairing store: users in one JSON text under the key "pairing" --------
// {"users":{"<32 hex>":{"devicetype":"..","clientkey":"<32 hex or empty>"}}}
// Same rules as the Linux bridge's pairing_store: pairing the same devicetype
// again gives the same username back; a clientkey is made when it is asked
// for and there is none yet.
class Store : public hue_core::Pairing {
public:
    explicit Store(const Platform& platform) : platform_(platform) { load(); }

    bool get(const std::string& username) override {
        std::lock_guard<std::mutex> lk(mu_);
        return users_.count(username) != 0;
    }

    std::pair<std::string, hue_core::PairedUser> pair(const std::string& devicetype, bool generate_clientkey) override {
        std::lock_guard<std::mutex> lk(mu_);
        std::string name;
        for (const auto& [u, info] : users_)
            if (info.devicetype == devicetype) name = u;
        bool changed = false;
        if (name.empty()) {
            uint8_t raw[16];
            platform_.random(raw, sizeof(raw));
            name = to_hex(raw, sizeof(raw));
            users_[name].devicetype = devicetype;
            changed = true;
        }
        User& user = users_[name];
        if (generate_clientkey && user.clientkey_hex.empty()) {
            uint8_t raw[16];
            platform_.random(raw, sizeof(raw));
            user.clientkey_hex = to_hex(raw, sizeof(raw));
            changed = true;
        }
        if (changed) save();
        refused_at_ = -1.0;
        return {name, hue_core::PairedUser{user.clientkey_hex}};
    }

    std::vector<std::pair<std::string, std::string>> users_with_devicetype() override {
        std::lock_guard<std::mutex> lk(mu_);
        std::vector<std::pair<std::string, std::string>> out;
        for (const auto& [u, info] : users_) out.emplace_back(u, info.devicetype);
        return out;
    }

    long link_remaining_ms() override {
        std::lock_guard<std::mutex> lk(mu_);
        const double left = link_until_ - mono_s();
        return left > 0 ? static_cast<long>(left * 1000.0) : 0;
    }

    void note_pair_refused() override {
        std::lock_guard<std::mutex> lk(mu_);
        refused_at_ = mono_s();
    }

    void press(double window_s) {
        std::lock_guard<std::mutex> lk(mu_);
        link_until_ = mono_s() + window_s;
    }

    bool tv_wants_pair() {
        std::lock_guard<std::mutex> lk(mu_);
        return refused_at_ >= 0 && mono_s() - refused_at_ < 30.0;
    }

    std::vector<uint8_t> psk_for(const std::string& username) {
        std::lock_guard<std::mutex> lk(mu_);
        auto it = users_.find(username);
        return it == users_.end() ? std::vector<uint8_t>() : from_hex(it->second.clientkey_hex);
    }

    int count() {
        std::lock_guard<std::mutex> lk(mu_);
        return static_cast<int>(users_.size());
    }

    void clear() {
        std::lock_guard<std::mutex> lk(mu_);
        users_.clear();
        save();
    }

private:
    struct User {
        std::string devicetype, clientkey_hex;
    };

    void load() {
        const std::string text = platform_.load ? platform_.load("pairing") : std::string();
        cJSON* root = text.empty() ? nullptr : cJSON_Parse(text.c_str());
        cJSON* users = root ? cJSON_GetObjectItemCaseSensitive(root, "users") : nullptr;
        cJSON* u = nullptr;
        cJSON_ArrayForEach(u, users) {
            if (!u->string || !cJSON_IsObject(u)) continue;
            cJSON* dt = cJSON_GetObjectItemCaseSensitive(u, "devicetype");
            cJSON* ck = cJSON_GetObjectItemCaseSensitive(u, "clientkey");
            User info;
            if (cJSON_IsString(dt) && dt->valuestring) info.devicetype = dt->valuestring;
            if (cJSON_IsString(ck) && ck->valuestring) info.clientkey_hex = ck->valuestring;
            users_[u->string] = info;
        }
        if (root) cJSON_Delete(root);
    }

    void save() {
        if (!platform_.save) return;
        cJSON* root = cJSON_CreateObject();
        cJSON* users = cJSON_CreateObject();
        for (const auto& [u, info] : users_) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "devicetype", info.devicetype.c_str());
            cJSON_AddStringToObject(o, "clientkey", info.clientkey_hex.c_str());
            cJSON_AddItemToObject(users, u.c_str(), o);
        }
        cJSON_AddItemToObject(root, "users", users);
        char* text = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);
        if (text) {
            platform_.save("pairing", text);
            cJSON_free(text);
        }
    }

    const Platform& platform_;
    std::mutex mu_;
    std::map<std::string, User> users_;
    double link_until_ = 0.0;
    double refused_at_ = -1.0;
};

}  // namespace

struct App::Impl {
    Platform platform;
    Config config;
    bridge_identity::Identity identity;
    Store store;
    hue_core::Bridge* bridge = nullptr;

    std::mutex http_mu;   // hue_core::Bridge is not thread safe
    std::mutex state_mu;  // everything below
    tv_lock::Tracker lock;
    color_pipeline::StreamRenderer renderer;
    color_pipeline::Settings strip;
    bool strip_preview = false;  // v0.51: wb / brightness from the sliders, not saved yet
    struct Asker {  // v0.52: «who is asking»
        std::string ip, kind, what, ua;
        unsigned count = 0;
        int64_t first_ms = 0, last_ms = 0;
        bool answered = false;
    };
    std::mutex askers_mu;
    std::vector<Asker> askers;
    color_pipeline::Settings strip_saved;  // v0.51: what is saved, while strip_preview
    struct Mailbox {  // v0.55: the companion's remote control (RAM only, ~1 KB)
        unsigned seq = 0;
        std::string cmd;              // lock / start / stop / cancel / try / untry / keep ("" = none yet)
        int arg = 0;                  // v0.60: keep -> the slot 1..3
        std::string what;             // v0.61: cast -> the colour / video, start -> quick / full
        double cmd_t = -1.0;
        unsigned ack = 0;             // the last command the phone has taken
        std::string phone;            // the phone's status object, as JSON text (<= 600 bytes)
        double phone_t = -1.0;
    };
    std::mutex mail_mu;
    Mailbox mail;
    bool stream_active = false;
    bool in_session = false;
    bool old_session = false;
    double old_session_seen = 0.0;
    std::string old_session_ip;
    double old_session_since = -1.0;  // v0.37: start of this old-session episode (the nudge stops after 90 s)
    unsigned long nudges = 0;          // 503s sent to make the TV reconnect
    unsigned long stuck_nudges = 0;  // v0.65..v0.69.1 (the nudge is gone since v0.70; kept 0 for the diag field)
    std::mutex log_mu;
    struct LogLine {
        double t, last;
        std::string text;
        unsigned n;
    };
    std::deque<LogLine> log;  // v0.37: /ambi/api/log
    double t0 = mono_s();
    void add_log(const std::string& text) {
        std::lock_guard<std::mutex> lk(log_mu);
        const double now = mono_s() - t0;
        if (!log.empty() && log.back().text == text) {  // the same again: one line with a count
            log.back().n++;
            log.back().last = now;
            return;
        }
        log.push_back(LogLine{now, now, text, 1});
        while (log.size() > 60) log.pop_front();
    }
    bool new_leds = false;
    bool release_pending = false;
    std::deque<double> frame_times;

    // v0.72 (2026-12-01: the TV left the stream for its LightGroup path - single PUT /lights/<id>/state, ~8 a
    // second - and the strip stayed dark for 4.4 h until Ambilight+hue off / on): while no stream frame comes
    // and the TV sends lamp commands, the strip follows them. Each command glides over its transitiontime
    // (Hue default 400 ms); frames of the same shape as the stream's (XY + bri) go through the same pipeline.
    struct RestLamp {
        double fx = 0.3127, fy = 0.329, fb = 0.0;  // where the glide started
        double x = 0.3127, y = 0.329, b = 0.0;     // its target
        double level = 0.0;                         // the lamp's bri while on
        bool on = true;
        double t0 = -1.0, dur = 0.0;
    };
    static constexpr size_t kRestStartCmds = 6;   // lamp commands within 2 s before the strip follows them
    static constexpr double kRestEndS = 3.0;       // no lamp command for this long: stop (the strip fades as after a stream)
    static constexpr double kRestFrameS = 0.04;    // 25 frames a second, like the stream
    // v0.73: the lamp commands' bri is NOT the stream's. Recorded 2026-12-04 (7 min of TV, Ambilight 3, 674
    // samples, corner lamps vs the JointSpace bottom zones of the sides): black = bri ~0.33 (sides 0), and
    // side ≈ 816·(bri − 0.34)², i.e. the stream's equivalent sqrt(side / 255) ≈ 1.79·(bri − 0.34). v0.72 used the
    // bri as it came: a dark scene showed as a ~33 % warm white (user: «πολύ φωτεινό, εντελώς λάθος»).
    static constexpr double kRestBriFloor = 0.34;
    // 1.79 from the fit; on the device (v0.73.1, 118 samples, sides >= 8) the bottom came out 8 % above the
    // sides (median) -> 1.79 / sqrt(1.08) = 1.72
    static constexpr double kRestBriGain = 1.72;
    // at or below the stream's own black (bri16 4112 at the TV's floor xy) the frame carries exactly that
    // value, so black_mode «led» gives the same black as with the stream
    static constexpr uint16_t kFloorX16 = 20176, kFloorY16 = 21194, kFloorBri16 = 4112;
    std::map<std::string, RestLamp> rest_lamps;
    std::deque<double> rest_times;
    double rest_last = -1.0, rest_frame_t = -1.0, stream_last = -1.0;
    bool rest_on = false;
    unsigned long rest_cmds = 0, rest_frames = 0, rest_episodes = 0;
    // v0.73: stream.active released by us after kStreamIdleS without data
    static constexpr double kStreamIdleS = 10.0;
    double stream_active_since = -1.0;
    unsigned long stream_releases = 0;

    static void rest_value(const RestLamp& l, double now, double& x, double& y, double& b) {
        const double f = l.dur <= 0.0 || l.t0 < 0.0 ? 1.0 : std::min(1.0, std::max(0.0, (now - l.t0) / l.dur));
        x = l.fx + (l.x - l.fx) * f;
        y = l.fy + (l.y - l.fy) * f;
        b = l.fb + (l.b - l.fb) * f;
    }
    // under state_mu
    void on_light_command(const hue_core::LightCommand& c, double now) {
        RestLamp& l = rest_lamps[c.lamp_id];
        double cx, cy, cb;
        rest_value(l, now, cx, cy, cb);
        l.fx = cx;
        l.fy = cy;
        l.fb = cb;
        if (c.on >= 0) l.on = c.on == 1;
        if (c.bri >= 0) l.level = c.bri / 254.0;
        if (c.x >= 0.0 && c.y >= 0.0) {
            l.x = c.x;
            l.y = c.y;
        }
        l.b = l.on ? l.level : 0.0;
        l.t0 = now;
        l.dur = c.transition_ds >= 0 ? c.transition_ds / 10.0 : 0.4;
        if (c.from_group) return;  // a group command alone (the TV sends one when a stream ends) starts nothing
        // v0.73: after a restart without a stream the TV's address was unknown and JointSpace stayed off
        if (tv_ip_seen.empty() && !c.src_ip.empty() && c.src_ip != "0.0.0.0") tv_ip_seen = c.src_ip;
        ++rest_cmds;
        rest_last = now;
        rest_times.push_back(now);
        while (!rest_times.empty() && now - rest_times.front() > 2.0) rest_times.pop_front();
    }
    // under state_mu, from poll_leds
    void rest_tick(double now) {
        const bool stream_recent = stream_last >= 0.0 && now - stream_last < 1.5;
        while (!rest_times.empty() && now - rest_times.front() > 2.0) rest_times.pop_front();
        if (!rest_on) {
            if (stream_recent || rest_times.size() < kRestStartCmds) return;
            rest_on = true;
            ++rest_episodes;
            rest_frame_t = -1.0;
            add_log("The TV sends single lamp commands (no stream): the strip follows them");
        } else if (stream_recent || rest_last < 0.0 || now - rest_last > kRestEndS) {
            rest_on = false;
            add_log(stream_recent ? "Stream back: single lamp commands no longer drawn" : "Single lamp commands stopped");
            return;
        }
        if (rest_frame_t >= 0.0 && now - rest_frame_t < kRestFrameS) return;
        rest_frame_t = now;
        huestream::Frame f;
        f.major = 1;
        f.minor = 0;
        f.colorspace = 1;
        f.channels.reserve(lamp_names.size());
        for (size_t i = 0; i < lamp_names.size(); ++i) {
            const std::string id = std::to_string(i + 1);
            double x = 0.3127, y = 0.329, b = 0.0;
            auto it = rest_lamps.find(id);
            if (it != rest_lamps.end()) rest_value(it->second, now, x, y, b);
            auto u16 = [](double v) { return static_cast<uint16_t>(std::lround(std::max(0.0, std::min(1.0, v)) * 65535.0)); };
            const double eq = std::max(0.0, std::min(1.0, (b - kRestBriFloor) * kRestBriGain));  // v0.73
            if (b < 0.01) f.channels.push_back(huestream::Channel{id, kFloorX16, kFloorY16, 0});  // off (on:false)
            else if (u16(eq) <= kFloorBri16) f.channels.push_back(huestream::Channel{id, kFloorX16, kFloorY16, kFloorBri16});
            else f.channels.push_back(huestream::Channel{id, u16(x), u16(y), u16(eq)});
        }
        ++rest_frames;
        process_frame(std::move(f), now);
    }

    // v0.76: the boot intro (see kIntroKeys). intro_start = the mono time of its t = 0 (ahead of now = waiting);
    // < 0 = off. A TV stream or the TV's lamp commands end it at once; under state_mu.
    double intro_start = -1.0;
    double intro_frame_t = -1.0;
    unsigned long intro_plays = 0;
    bool intro_white = false;        // v0.78: the power-on white before / after the intro
    bool intro_done_logged = false;
    double intro_gain = 1.0;         // v0.78
    double intro_white_after = App::kIntroWhiteAfterS;
    double intro_len = kIntroLengthDefault;  // v0.80
    void intro_tick(double now) {
        if (intro_start < 0.0) return;
        const bool stream_recent = stream_last >= 0.0 && now - stream_last < 1.5;
        if (stream_recent || rest_on) {
            intro_start = -1.0;
            add_log("Boot intro: the TV took over");
            return;
        }
        const double t = now - intro_start, len = intro_len;
        if (t < 0.0 && !intro_white) return;
        if (t > len) {
            if (!intro_done_logged) {
                intro_done_logged = true;
                add_log(intro_white ? "Boot intro done; the white stays until the TV's picture" : "Boot intro done");
            }
            if (!intro_white || t > len + intro_white_after) {
                if (intro_white) add_log("Boot white off: no picture from the TV after the intro");
                intro_start = -1.0;
                return;
            }
        }
        if (intro_frame_t >= 0.0 && now - intro_frame_t < kIntroFrameS) return;
        intro_frame_t = now;
        huestream::Frame f;
        f.major = 1;
        f.minor = 0;
        f.colorspace = 1;
        const size_t n = lamp_names.size();
        f.channels.reserve(n);
        for (size_t i = 0; i < n; ++i) {
            double c[3];
            intro_colour(t, n > 1 ? static_cast<double>(i) / (n - 1) : 0.5, c, len);  // black outside 0..len
            f.channels.push_back(intro_channel(std::to_string(i + 1), c, intro_gain, intro_white));
        }
        process_frame(std::move(f), now, true);
    }
    static constexpr double kIntroFrameS = 0.04;  // 25 frames a second, like the TV

    std::atomic<bool> stop{false};
    std::atomic<bool> drop{false};

    // v0.37: the page
    std::vector<std::string> lamp_names;
    std::vector<huestream::Channel> last_channels;  // the last good frame, as received
    int last_colorspace = -1;
    std::string last_version;
    unsigned long bad_frames = 0;
    std::atomic<bool> running{false};  // boots stopped: the strip belongs to WLED until Start
    std::atomic<bool> js_paused{false};  // v0.42: a firmware update is running
    std::atomic<bool> js_conn{false};    // v0.48: a JointSpace connection is open
    std::atomic<bool> js_on{true};       // v0.48: the user can switch JointSpace off (saves ~45 KB while the TV streams)
    // v0.45: JointSpace pairing (under js_mu)
    int js_pair_cmd = 0;                // 1 = send pair/request, 2 = send pair/grant
    std::string js_pair_state = "idle", js_pair_error, js_pair_ip, js_pair_pin;
    jointspace::PairState js_pair;
    double js_pair_time = -1.0, js_pair_deadline = -1.0;
    // v0.44: diagnostics (under state_mu)
    unsigned long hs_ok = 0, hs_fail = 0, js_fail = 0, js_lowmem = 0;  // v0.47: js_lowmem
    long js_cost = -1;      // v0.57: free heap before the JointSpace connection minus after its first answer (B)
    long js_free_live = -1; // v0.57: the free heap at the last JointSpace answer
    int hs_fail_streak = 0, js_fail_streak = 0;
    double hs_last_time = -1.0;
    std::string hs_last_error;
    // v0.44: Hue capture ring (under state_mu)
    struct CapRow {
        unsigned long seq = 0;
        uint32_t t_ms = 0;
        uint8_t cs = 0, n = 0;
        uint16_t v[15] = {0};
        uint8_t out[9] = {0};
        uint16_t ma = 0;
        uint8_t js[6] = {0};
        bool js_ok = false;
    };
    static constexpr size_t kCapRing = 128;
    std::vector<CapRow> cap;
    bool cap_on = false;
    unsigned long cap_seq = 0;
    double cap_t0 = 0.0, cap_until = 0.0;
    Night night_cfg;  // v0.44 (under state_mu)
    bool night_now = false;
    Demo demo;                         // under state_mu

    // v0.37: JointSpace
    std::mutex js_mu;                  // the three below (credentials, address)
    std::string js_user, js_pass, js_ip;
    bool js_loaded = false;
    std::string tv_ip_seen;            // under state_mu: the TV's DTLS address
    std::vector<jointspace::Zone> js_left, js_top, js_right;  // under state_mu: last good reply
    double js_ok_time = -1.0;
    std::string js_status = "not_configured", js_error;
    std::deque<double> js_times;
    color_pipeline::Corners corner_last;
    double corner_weight = 0.0, corner_time = 0.0;
    color_pipeline::CornerFreshness corner_fresh;  // v0.61
    double corner_fresh_now = 1.0, hue_level_now = -1.0;
    static constexpr double kJsMaxAgeS = 2.5;      // as the Linux monitor: older = not live
    static constexpr double kCornerFadeMs = 1000.0;  // as the Linux bridge

    void load_js() {
        std::lock_guard<std::mutex> lk(js_mu);
        if (js_loaded) return;
        js_loaded = true;
        if (!platform.load) return;
        js_user = platform.load("js_user");
        js_pass = platform.load("js_pass");
        js_ip = platform.load("js_ip");
        js_on = platform.load("js_on") != "0";  // v0.48
    }

    // The JointSpace corner colours for this frame, faded in / out over 1 s
    // exactly as the Linux bridge does (main.cpp). Called with state_mu held.
    const color_pipeline::Corners* corners_for(const color_pipeline::Settings& s, int lamp_count, double now,
                                               color_pipeline::Corners& out) {
        const bool want = color_pipeline::wants_side_colours(s, lamp_count);
        bool live = false;
        if (want && js_ok_time >= 0 && now - js_ok_time <= kJsMaxAgeS && js_status == "live" &&
            (!js_left.empty() || !js_right.empty())) {
            live = true;
            corner_last.has_left = !js_left.empty();
            corner_last.has_right = !js_right.empty();
            if (corner_last.has_left) corner_last.left = color_pipeline::jointspace_to_led(js_left.front().r, js_left.front().g, js_left.front().b, s);
            if (corner_last.has_right) corner_last.right = color_pipeline::jointspace_to_led(js_right.back().r, js_right.back().g, js_right.back().b, s);
        }
        const double step = corner_time > 0 ? (now - corner_time) * 1000.0 / kCornerFadeMs : 0.0;
        corner_time = now;
        if (!want) corner_weight = 0.0;
        else if (live) corner_weight = std::min(1.0, corner_weight + step);
        else corner_weight = std::max(0.0, corner_weight - step);
        // v0.61: and only as fresh as the side sample is (age, scene cut)
        corner_fresh_now = live ? corner_fresh.factor(now, js_ok_time, hue_level_now) : 0.0;
        if (!live && hue_level_now >= 0.0) corner_fresh.factor(now, -1e9, hue_level_now);  // keep seeing cuts
        const double w = corner_weight * (live ? corner_fresh_now : 1.0);
        if (w <= 0.0) return nullptr;
        out = corner_last;
        out.weight = w;
        return &out;
    }

    Impl(Platform p, Config c)
        : platform(std::move(p)), config(std::move(c)),
          identity(bridge_identity::make_identity(config.ip, config.http_port, config.mac, config.name)),
          store(platform), lock(config.tv_dtls_limit_s) {
        hue_core::Options o;
        if (config.lamps == 5) {
            o.lamp_names = {"Bottom-Left", "Bottom-CenterLeft", "Bottom-Middle", "Bottom-CenterRight", "Bottom-Right"};
        }
        o.tv_ip = config.tv_ip;
        // v0.37: the TV streams from an old session -> fail its lamp check so it reconnects by itself
        o.fail_lamp_check = [this](const std::string& src) {
            std::lock_guard<std::mutex> lk(state_mu);
            const double now = mono_s();
            // old-session packets from this address within the last 3 s (the DTLS server reports every 2 s),
            // for at most 90 s per episode (if the TV does not react, stop and leave the warning)
            const bool active = old_session && src == old_session_ip && now - old_session_seen <= 3.0 &&
                                old_session_since >= 0 && now - old_session_since <= 90.0;
            if (active && (nudges++ % 4) == 0)
                AMBI_LOG("[app] %s streams from an old session: lamp check answered 503 so the TV reconnects\n", src.c_str());
            // v0.70: the v0.65 «stuck stream» nudge is gone (2026-11-29 it kept the TV from setting up a new session
            // for 25 min; v0.69.1 had switched it off)
            return active;
        };
        o.require_link_button = true;  // on the ESP pairing is ALWAYS by the button
        o.load_groups_text = [this] { return platform.load ? platform.load("groups") : std::string(); };
        o.save_groups_text = [this](const std::string& text) {
            if (platform.save) platform.save("groups", text);
        };
        o.on_lightgroup_used = [this] {
            std::lock_guard<std::mutex> lk(state_mu);
            lock.lightgroup_used();
        };
        o.on_light_command = [this](const hue_core::LightCommand& c) {  // v0.72
            try {
                std::lock_guard<std::mutex> lk(state_mu);
                on_light_command(c, mono_s());
            } catch (const std::bad_alloc&) {
            }
        };
        o.on_stream_active = [this](const std::string&, const std::string& group, bool active,
                                    const std::vector<std::string>& lamp_ids) {
            AMBI_LOG("[app] group %s stream.active=%s (%u lamps)\n", group.c_str(), active ? "true" : "false",
                     static_cast<unsigned>(lamp_ids.size()));
            std::lock_guard<std::mutex> lk(state_mu);
            stream_active = active;
            // The TV sends false, then true, then a NEW handshake and gives it
            // tv_dtls_limit_s. On false: free the DTLS server at once.
            if (active) {
                stream_active_since = mono_s();  // v0.73
                lock.stream_requested(mono_s());
            } else {
                lock.stream_released();
                drop = true;
                renderer.skip_hold(mono_s(), strip);  // v0.42: ended on purpose - fade now, no 1 s hold
            }
        };
        lamp_names = o.lamp_names;
        bridge = new hue_core::Bridge(o, identity, store);
        // v0.37: the strip settings saved from the page (NVS key "strip"); the
        // usermod's own fields are applied on top by set_strip() right after.
        const std::string saved = platform.load ? platform.load("strip") : std::string();
        if (saved.empty() && config.first_install_profile) strip = first_install_settings();  // v0.74.1
        if (!saved.empty()) {
            cJSON* obj = cJSON_Parse(saved.c_str());
            if (cJSON_IsObject(obj)) settings::merge_json(strip, obj);
            if (obj) cJSON_Delete(obj);
        }
        settings::sanitize(strip);
        strip_stats::Storage io;
        io.load = platform.stats_load;
        io.save = platform.stats_save;
        stats = new strip_stats::Stats(io);
    }

    // v0.37: the strip settings as text, for NVS ("" on failure).
    static std::string settings_text(const color_pipeline::Settings& s) {
        cJSON* o = settings::to_json(s);
        char* t = o ? cJSON_PrintUnformatted(o) : nullptr;
        if (o) cJSON_Delete(o);
        std::string out = t ? t : "";
        if (t) cJSON_free(t);
        return out;
    }
    // Saves when the text differs from what is stored (NVS wears with writes).
    void save_strip(const color_pipeline::Settings& s) {
        if (!platform.save) return;
        const std::string text = settings_text(s);
        if (text.empty()) return;
        const std::string old = platform.load ? platform.load("strip") : std::string();
        if (old != text) platform.save("strip", text);
    }

    ~Impl() {
        delete bridge;
        delete stats;
    }

    // v0.44: one row of the Hue capture (under state_mu; last_channels = the frame just received)
    void capture_row(double now) {
        if (now > cap_until) {
            cap_on = false;
            std::vector<CapRow>().swap(cap);
            add_log("Hue capture stopped (10 min)");
            return;
        }
        if (cap.size() != kCapRing) cap.assign(kCapRing, CapRow());
        CapRow r;
        r.seq = ++cap_seq;
        r.t_ms = static_cast<uint32_t>((now - cap_t0) * 1000.0);
        r.cs = static_cast<uint8_t>(last_colorspace < 0 ? 0 : last_colorspace);
        std::vector<huestream::Channel> ch = last_channels;
        std::sort(ch.begin(), ch.end(), [](const huestream::Channel& x, const huestream::Channel& y) {
            return std::atoi(x.lamp_id.c_str()) < std::atoi(y.lamp_id.c_str());
        });
        r.n = static_cast<uint8_t>(std::min<size_t>(ch.size(), 5));
        for (size_t i = 0; i < r.n; ++i) {
            r.v[i * 3] = ch[i].a;
            r.v[i * 3 + 1] = ch[i].b;
            r.v[i * 3 + 2] = ch[i].c;
        }
        const auto& leds = renderer.leds();
        if (!leds.empty()) {
            const color_pipeline::RGB8 pick[3] = {leds.front(), leds[leds.size() / 2], leds.back()};
            for (int i = 0; i < 3; ++i) {
                r.out[i * 3] = pick[i].r;
                r.out[i * 3 + 1] = pick[i].g;
                r.out[i * 3 + 2] = pick[i].b;
            }
        }
        r.ma = static_cast<uint16_t>(std::min(65535.0, renderer.current_ma()));
        if (!js_left.empty() && !js_right.empty() && js_ok_time >= 0 && now - js_ok_time < 2.5) {
            r.js_ok = true;
            const jointspace::Zone& L = js_left.front();
            const jointspace::Zone& R = js_right.back();
            const uint8_t js[6] = {L.r, L.g, L.b, R.r, R.g, R.b};
            std::copy(js, js + 6, r.js);
        }
        cap[r.seq % kCapRing] = r;
    }

    // v0.41: the wear log
    strip_stats::Stats* stats = nullptr;
    double last_stats_frame = -1;
    std::vector<double> wear_cache;
    double wear_cache_time = -1e9;
    double epoch() const { return platform.local_epoch_s ? platform.local_epoch_s() : 0.0; }

    void on_frame(const uint8_t* data, size_t len) {
        huestream::Frame frame;
        if (!huestream::parse_frame(data, len, frame)) {
            std::lock_guard<std::mutex> lk(state_mu);
            ++bad_frames;
            return;
        }
        const double now = mono_s();
        std::lock_guard<std::mutex> lk(state_mu);
        stream_last = now;  // v0.72
        process_frame(std::move(frame), now);
    }
    // v0.72: a stream frame, or one made from the lamp commands; under state_mu
    // v0.76: intro = a frame of the boot intro (no wear log, the Demo stays as it is)
    void process_frame(huestream::Frame&& frame, double now, bool intro = false) {
        last_channels = frame.channels;
        last_colorspace = frame.colorspace;
        last_version = std::to_string(frame.major) + "." + std::to_string(frame.minor);
        // v0.61: the frame's mean level (bri for XY+bri, the RGB mean otherwise), for the corners' scene-cut rule
        if (!frame.channels.empty()) {
            double sum = 0.0;
            for (const auto& c : frame.channels) sum += frame.colorspace == 1 ? c.c / 65535.0 : (c.a + c.b + c.c) / (3.0 * 65535.0);
            hue_level_now = sum / frame.channels.size();
        }
        color_pipeline::Corners corners;
        const color_pipeline::Corners* cp = corners_for(strip, static_cast<int>(frame.channels.size()), now, corners);
        // v0.41: wear-aware limiter, from the mAh since the strip was mounted (refreshed once a minute)
        const std::vector<double>* wear = nullptr;
        if (strip.wear_strength > 0.0 && stats) {
            if (now - wear_cache_time >= 60.0 || static_cast<int>(wear_cache.size()) != strip.led_count) {
                wear_cache = color_pipeline::wear_from_mah(stats->install_mah(), strip.led_count);
                wear_cache_time = now;
            }
            wear = &wear_cache;
        }
        // v0.44: night limit - the TV's colours at night_cfg.pct % between from_h and to_h (local)
        const color_pipeline::Settings* sp = &strip;
        color_pipeline::Settings night_s;
        night_now = false;
        if (night_cfg.on && platform.local_epoch_s) {
            const double ep = platform.local_epoch_s();
            if (ep > 1.6e9) {
                const int h = static_cast<int>(std::fmod(ep / 3600.0, 24.0));
                const int a = night_cfg.from_h, b = night_cfg.to_h;
                night_now = a == b ? false : (a < b ? (h >= a && h < b) : (h >= a || h < b));
            }
        }
        if (night_now) {
            night_s = strip;
            night_s.brightness = strip.brightness * night_cfg.pct / 100.0;
            sp = &night_s;
        }
        if (renderer.on_frame(std::move(frame), *sp, now, cp, wear)) {
            if (cap_on) capture_row(now);
            new_leds = true;
            // v0.43 (user 2026-11-19): the TV streams -> the Demo switches itself off, so it never
            // plays after the TV goes to standby (the TV's USB port stays powered then)
            if (demo.on && !intro) {
                demo.on = false;
                add_log("Demo off: the TV is streaming");
            }
            // v0.41: the wear log - only while the strip shows the TV (Start); stopped = WLED's effects
            // are on the strip, not these frames. Saved from the usermod's loop, not from this task.
            if (stats && running && !intro) {
                const double dt = last_stats_frame < 0 ? 0.0 : now - last_stats_frame;
                stats->add_frame(renderer.leds(), strip, renderer.info(), epoch(), dt, false);
            }
            last_stats_frame = now;
        }
        frame_times.push_back(now);
        while (!frame_times.empty() && now - frame_times.front() > 2.0) frame_times.pop_front();
    }
};

double max_budget_ma() { return color_pipeline::kMaxBudgetMa; }
double strip_budget_ma(double budget_ma, double esp_ma) {
    color_pipeline::Settings s;
    s.current_budget_ma = budget_ma;
    s.esp_same_port_ma = esp_ma;
    return color_pipeline::effective_budget_ma(s);
}

App::App(Platform platform, Config config) : impl_(new Impl(std::move(platform), std::move(config))) {}

App::~App() { delete impl_; }

bool App::owns_path(const std::string& path) {
    return path == "/description.xml" || path == "/api" || path.rfind("/api/", 0) == 0;
}

App::HttpResponse App::http(const std::string& method, const std::string& path, const std::string& body,
                            const std::string& src_ip, const std::string& user_agent) {
    hue_core::Response r;
    {
        std::lock_guard<std::mutex> lk(impl_->http_mu);
        r = impl_->bridge->handle(method, path, body, src_ip, user_agent);
    }
    // v0.37 log: "/api/<32 hex>/x" -> "/api/<8 hex>.../x"; PUT/POST bodies only by size
    std::string shown = path;
    if (shown.rfind("/api/", 0) == 0 && shown.size() >= 37) {
        bool hex = true;
        for (size_t i = 5; i < 37 && hex; ++i) hex = std::isxdigit(static_cast<unsigned char>(shown[i])) != 0;
        if (hex) shown = shown.substr(0, 13) + "..." + shown.substr(37);
    }
    // v0.71 (ultra review): a bounded line - long distinct paths from the LAN could pin 60 × KB in the log
    if (shown.size() > 96) shown = shown.substr(0, 96) + "...";
    // v0.72: the TV's single lamp commands (~8 a second, lamps 1..5 in turn) as ONE counted line, not 60 lines
    // that push everything else out of the log
    bool lamp_cmd = false;
    if (method == "PUT" && r.status == 200) {
        const size_t lp = shown.find("/lights/");
        const size_t sp = lp == std::string::npos ? lp : shown.find("/state", lp + 8);
        if (sp != std::string::npos && sp + 6 == shown.size()) {
            shown = shown.substr(0, lp) + "/lights/*/state";
            lamp_cmd = true;
        }
    }
    std::string line = src_ip + " " + method + " " + shown + " -> " + std::to_string(r.status);
    if (!body.empty()) {
        // the TV's stream on/off is worth seeing; nothing else from a body is logged
        if (body.find("\"active\":true") != std::string::npos || body.find("\"active\": true") != std::string::npos) line += " (stream.active=true)";
        else if (body.find("\"active\":false") != std::string::npos || body.find("\"active\": false") != std::string::npos) line += " (stream.active=false)";
        else if (lamp_cmd) line += " (lamp commands)";
        else line += " (" + std::to_string(body.size()) + " B)";
    }
    impl_->add_log(line);
    return HttpResponse{r.status, r.content_type, r.body};
}

std::vector<std::string> App::ssdp_replies(const std::string& datagram) {
    std::vector<std::string> out;
    const std::string st = ssdp_text::search_target(datagram);
    if (st.empty()) return out;
    for (int v : ssdp_text::answers(st, impl_->identity)) out.push_back(ssdp_text::search_reply(impl_->identity, v));
    return out;
}

namespace {
std::string print_and_delete(cJSON* o);  // below
}  // namespace

void App::note_asker(const std::string& ip, const std::string& kind, const std::string& what, const std::string& ua,
                     bool answered) {
    auto cut = [](const std::string& s, size_t n) { return s.size() > n ? s.substr(0, n) : s; };
    const std::string w = cut(what, 96), u = cut(ua.empty() ? std::string("-") : ua, 160);
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
    std::lock_guard<std::mutex> lk(impl_->askers_mu);
    for (auto& a : impl_->askers) {
        if (a.ip == ip && a.kind == kind && a.what == w && a.ua == u) {
            a.count++;
            a.last_ms = now;
            a.answered = a.answered || answered;
            return;
        }
    }
    if (impl_->askers.size() >= 16) {  // the one heard from longest ago goes
        auto old = std::min_element(impl_->askers.begin(), impl_->askers.end(),
                                    [](const Impl::Asker& x, const Impl::Asker& y) { return x.last_ms < y.last_ms; });
        impl_->askers.erase(old);
    }
    Impl::Asker a;
    a.ip = ip;
    a.kind = kind;
    a.what = w;
    a.ua = u;
    a.count = 1;
    a.first_ms = a.last_ms = now;
    a.answered = answered;
    impl_->askers.push_back(a);
}

std::string App::discovery_json() {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(
                            std::chrono::steady_clock::now().time_since_epoch()).count();
    cJSON* o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "available", true);
    cJSON_AddBoolToObject(o, "can_edit", false);
    cJSON_AddBoolToObject(o, "hue_only", true);
    cJSON_AddNumberToObject(o, "now_ms", (double)now);
    cJSON* list = cJSON_AddArrayToObject(o, "askers");
    std::lock_guard<std::mutex> lk(impl_->askers_mu);
    for (const auto& a : impl_->askers) {
        cJSON* it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "ip", a.ip.c_str());
        cJSON_AddStringToObject(it, "kind", a.kind.c_str());
        cJSON_AddStringToObject(it, "what", a.what.c_str());
        cJSON_AddStringToObject(it, "ua", a.ua.c_str());
        cJSON_AddNumberToObject(it, "count", a.count);
        cJSON_AddNumberToObject(it, "first_ago_ms", (double)(now - a.first_ms));
        cJSON_AddNumberToObject(it, "last_ago_ms", (double)(now - a.last_ms));
        cJSON_AddBoolToObject(it, "answered", a.answered);
        cJSON_AddBoolToObject(it, "hue_search", a.kind == "ssdp" && a.answered);
        cJSON_AddItemToArray(list, it);
    }
    return print_and_delete(o);
}

std::vector<std::string> App::ssdp_notifies() {
    std::vector<std::string> out;
    for (int v = 0; v < 3; ++v) out.push_back(ssdp_text::notify(impl_->identity, v));
    return out;
}

void App::press_link_button() {
    AMBI_LOG("[app] link button: pairing open for %.0f s\n", impl_->config.link_window_s);
    impl_->store.press(impl_->config.link_window_s);
}

void App::forget_pairing() {
    AMBI_LOG("[app] every paired user removed\n");
    impl_->store.clear();
}

void App::run_dtls() {
    ambi_dtls::Options o;
    o.port = impl_->config.stream_port;
    o.idle_timeout_s = impl_->config.dtls_idle_timeout_s;
    o.stop = &impl_->stop;
    o.drop_session = &impl_->drop;
    Impl* impl = impl_;
    o.on_handshake = [impl](bool ok, const std::string& ip, const std::string& detail) {
      try {  // v0.71 (ultra review): an out-of-memory here must not end the DTLS task (std::terminate)
        std::lock_guard<std::mutex> lk(impl->state_mu);
        if (ok) impl->tv_ip_seen = ip;  // v0.37: JointSpace asks the same TV
        // v0.44: diagnostics
        if (ok) {
            impl->hs_ok++;
            impl->hs_fail_streak = 0;
        } else {
            impl->hs_fail++;
            impl->hs_fail_streak++;
            impl->hs_last_error = detail;
        }
        impl->hs_last_time = mono_s();
        impl->add_log("DTLS handshake from " + ip + (ok ? " OK" : " FAILED: " + detail));
        const double latency = impl->lock.handshake(ok, detail, mono_s());
        if (ok && latency >= 0) {
            AMBI_LOG("[app] DTLS handshake %.2f s after stream.active=true (the TV allows %.0f s)\n", latency,
                     impl->lock.limit_s());
        } else if (!ok) {
            AMBI_LOG("[app] DTLS handshake from %s FAILED (%s)\n", ip.c_str(), detail.c_str());
        }
      } catch (const std::bad_alloc&) {
      }
    };
    o.on_old_session = [impl](const std::string& ip, uint64_t, bool active) {
      try {  // v0.71 (ultra review)
        std::lock_guard<std::mutex> lk(impl->state_mu);
        const double now = mono_s();
        if (active && (!impl->old_session || ip != impl->old_session_ip || now - impl->old_session_seen > 10.0))
            impl->old_session_since = now;  // a new episode
        if (!active) impl->old_session_since = -1.0;
        if (active != impl->old_session || ip != impl->old_session_ip)
            impl->add_log(active ? "OLD DTLS session from " + ip + " (we restarted while it streamed)" : "old session from " + ip + " ended");
        impl->old_session = active;
        impl->old_session_ip = ip;
        impl->old_session_seen = now;
      } catch (const std::bad_alloc&) {
      }
    };
    o.on_session = [impl](bool in_session) {
        std::lock_guard<std::mutex> lk(impl->state_mu);
        impl->in_session = in_session;
    };
    ambi_dtls::run_server(
        o, [impl](const std::string& username) { return impl->store.psk_for(username); },
        [impl](const uint8_t* data, size_t len) {
            try {  // v0.63: a failed allocation drops this frame (counted as bad) instead of abort()
                impl->on_frame(data, len);
            } catch (const std::bad_alloc&) {
                std::lock_guard<std::mutex> lk(impl->state_mu);
                ++impl->bad_frames;
            }
        });
}

void App::stop() { impl_->stop = true; }

void App::set_strip(const StripConfig& c) {
    // v0.37: on top of the settings in force (the page may have set the ones
    // the usermod does not expose); before, the rest went back to the defaults.
    color_pipeline::Settings s;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        s = impl_->strip;
    }
    s.led_count = c.led_count;
    s.ma_per_led_full_white = c.ma_per_led;
    s.current_budget_ma = c.budget_ma;
    s.esp_same_port_ma = c.esp_ma;  // v0.49
    s.ma_scale_r = c.ma_scale_r;
    s.ma_scale_g = c.ma_scale_g;
    s.ma_scale_b = c.ma_scale_b;
    s.brightness = c.brightness;
    s.rise_ms = c.rise_ms;
    s.peak_emphasis = c.peak_emphasis;
    s.strip_layout = color_pipeline::strip_layout_from(c.layout, color_pipeline::kLayoutTv);
    s.lamp_positions = c.lamp_positions;
    settings::sanitize(s);  // the same limits as the Linux bridge's settings
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        impl_->strip = s;
    }
    impl_->save_strip(s);
}

constexpr double kDemoBlackS = 2.0;  // v0.41: black after a stream ends, while the Demo is on

bool App::poll_leds(double, std::vector<Rgb>& leds, bool* release) {
    if (release) *release = false;
    const double now = mono_s();
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    if (impl_->lock.check_deadline(now, impl_->stream_last)) {  // v0.72: stream frames only
        AMBI_LOG("[app] no DTLS handshake within %.0f s of stream.active=true: the TV has locked itself to "
                 "LightGroup (no stream) - it needs a TV RESTART to try again\n", impl_->lock.limit_s());
    }
    try {
        impl_->rest_tick(now);  // v0.72
        impl_->intro_tick(now);  // v0.76
    } catch (const std::bad_alloc&) {
    }
    const bool was_driving = impl_->renderer.driving();
    bool show = impl_->new_leds;
    impl_->new_leds = false;
    // v0.41 (queue 2026-11-18 (5)): with the Demo on, the strip goes back to the demo 2 s after the
    // fade instead of after loss_black_s (30 s of black that only make sense with the demo off)
    bool ticked;
    if (impl_->demo.on && impl_->strip.loss_black_s > kDemoBlackS) {
        color_pipeline::Settings s = impl_->strip;
        s.loss_black_s = kDemoBlackS;
        ticked = impl_->renderer.tick(s, now);
    } else {
        ticked = impl_->renderer.tick(impl_->strip, now);
    }
    if (ticked) show = true;
    if (was_driving && !impl_->renderer.driving()) {
        if (release) *release = true;
        return false;
    }
    if (!show || !impl_->renderer.driving()) return false;
    const auto& src = impl_->renderer.leds();
    leds.resize(src.size());
    if (impl_->strip.rgbw) {  // v0.65
        for (size_t i = 0; i < src.size(); ++i) {
            const color_pipeline::RGBW8 c = color_pipeline::to_rgbw(src[i], impl_->strip);
            leds[i] = Rgb{c.r, c.g, c.b, c.w};
        }
    } else {
        for (size_t i = 0; i < src.size(); ++i) leds[i] = Rgb{src[i].r, src[i].g, src[i].b};
    }
    return true;
}

void App::housekeeping(double) {
    const double now = mono_s();
    bool release = false;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        // v0.73.3: ONLY while no DTLS session is open. The TV app sets a «DTLS failed» flag when its stream
        // connection is lost and then uses lamp commands until the TV restarts (PostALState.mIsDtlsFail, reset
        // only in its constructor) - so we never close a session the TV still holds, only tidy up after one.
        if (impl_->stream_active && !impl_->in_session) {
            // the last sign of life: stream.active=true, the handshake, a frame (the TV must shake hands
            // within 3 s of stream.active, then frames come 25 a second, also for a still picture)
            const double since = std::max({impl_->stream_last, impl_->stream_active_since, impl_->hs_last_time});
            release = since < 0.0 || now - since > Impl::kStreamIdleS;
        }
    }
    if (!release) return;
    int n = 0;
    {
        std::lock_guard<std::mutex> lk(impl_->http_mu);
        n = impl_->bridge->release_streams();  // calls on_stream_active(false): DTLS freed, the strip fades
    }
    if (n > 0) {
        {
            std::lock_guard<std::mutex> lk(impl_->state_mu);
            impl_->stream_releases++;
        }
        impl_->add_log("No stream data for 10 s: stream.active back to false (as a Hue bridge does)");
    }
}

Status App::status(double) {
    const double now = mono_s();
    Status s;
    s.paired_users = impl_->store.count();
    s.link_remaining_ms = impl_->store.link_remaining_ms();
    s.tv_wants_pair = impl_->store.tv_wants_pair();
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    s.stream_active = impl_->stream_active;
    s.in_session = impl_->in_session;
    const double last = impl_->stream_last;  // v0.72: the stream, not the frames made from lamp commands
    s.live = last >= 0 && now - last < 1.5;
    s.rest = impl_->rest_on;
    while (!impl_->frame_times.empty() && now - impl_->frame_times.front() > 2.0) impl_->frame_times.pop_front();
    s.fps = impl_->frame_times.size() / 2.0;
    s.frames = impl_->renderer.frames();
    s.lamps_in_stream = impl_->renderer.lamp_count();
    s.phase = impl_->renderer.phase();
    s.current_ma = impl_->renderer.current_ma();
    const tv_lock::Status ls = impl_->lock.status(now);
    s.tv_locked = ls.locked && !s.live;
    s.tv_lock_reason = ls.reason;
    s.tv_lock_detail = ls.detail;
    s.tv_lock_age_s = ls.age_s;
    s.tv_lock_confirmed = ls.confirmed;
    s.handshake_latency_s = ls.last_handshake_latency_s;
    s.old_session = impl_->old_session && now - impl_->old_session_seen <= 6.0 && !s.live;
    return s;
}

Indicator App::indicator(double now_s) {
    const Status s = status(now_s);
    if (s.tv_locked) return Indicator::tv_locked;
    if (s.old_session) return Indicator::old_session;
    if (s.link_remaining_ms > 0) return Indicator::pairing_open;
    if (s.tv_wants_pair) return Indicator::tv_wants_pair;
    if (s.live) return Indicator::streaming;
    if (s.paired_users == 0) return Indicator::not_paired;
    return Indicator::idle;
}

std::string App::bridge_id() { return impl_->identity.bridgeid; }

std::string App::status_json(double now_s) {
    const Status s = status(now_s);
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "bridge_ip", impl_->identity.ip.c_str());
    cJSON_AddStringToObject(o, "bridge_mac", impl_->identity.mac.c_str());
    cJSON_AddStringToObject(o, "bridgeid", impl_->identity.bridgeid.c_str());
    cJSON_AddNumberToObject(o, "paired_users", s.paired_users);
    cJSON_AddNumberToObject(o, "link_remaining_ms", static_cast<double>(s.link_remaining_ms));
    cJSON_AddBoolToObject(o, "tv_wants_pair", s.tv_wants_pair);
    cJSON_AddBoolToObject(o, "stream_active", s.stream_active);
    cJSON_AddBoolToObject(o, "in_session", s.in_session);
    cJSON_AddBoolToObject(o, "live", s.live);
    cJSON_AddNumberToObject(o, "fps", s.fps);
    cJSON_AddNumberToObject(o, "frames", static_cast<double>(s.frames));
    cJSON_AddNumberToObject(o, "lamps_in_stream", s.lamps_in_stream);
    cJSON_AddStringToObject(o, "phase", s.phase.c_str());
    cJSON_AddNumberToObject(o, "current_ma", s.current_ma);
    if (s.tv_locked) {
        cJSON* l = cJSON_CreateObject();
        cJSON_AddStringToObject(l, "reason", s.tv_lock_reason.c_str());
        cJSON_AddStringToObject(l, "detail", s.tv_lock_detail.c_str());
        cJSON_AddNumberToObject(l, "age_s", s.tv_lock_age_s);
        cJSON_AddBoolToObject(l, "confirmed", s.tv_lock_confirmed);
        cJSON_AddItemToObject(o, "tv_dtls_lock", l);
    } else {
        cJSON_AddNullToObject(o, "tv_dtls_lock");
    }
    if (s.handshake_latency_s < 0) cJSON_AddNullToObject(o, "handshake_latency_s");
    else cJSON_AddNumberToObject(o, "handshake_latency_s", s.handshake_latency_s);
    cJSON_AddBoolToObject(o, "old_session", s.old_session);
    char* text = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    std::string out = text ? text : "{}";
    if (text) cJSON_free(text);
    return out;
}


// ---- v0.37: the page -----------------------------------------------------------

void App::set_running(bool running) {
    if (running && !impl_->running) {  // v0.42: Start - the TV's colours come in softly (fade_in_ms)
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        impl_->renderer.restart_from_black();
    }
    if (impl_->running.exchange(running) != running)
        AMBI_LOG("[app] %s from the page\n", running ? "START: the strip is ours" : "STOP: the strip is WLED's again");
}

bool App::running() { return impl_->running; }

namespace {
std::string print_and_delete(cJSON* o);  // below
}  // namespace

std::string App::diag_json() {
    const double now = mono_s();
    cJSON* o = cJSON_CreateObject();
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        Impl& m = *impl_;
        cJSON_AddNumberToObject(o, "hs_ok", static_cast<double>(m.hs_ok));
        cJSON_AddNumberToObject(o, "hs_fail", static_cast<double>(m.hs_fail));
        cJSON_AddNumberToObject(o, "hs_fail_streak", m.hs_fail_streak);
        cJSON_AddNumberToObject(o, "hs_last_age_s", m.hs_last_time < 0 ? -1.0 : std::round((now - m.hs_last_time) * 10) / 10);
        cJSON_AddStringToObject(o, "hs_last_error", m.hs_last_error.c_str());
        const double last = m.renderer.last_frame_time();
        cJSON_AddNumberToObject(o, "frame_age_s", last < 0 ? -1.0 : std::round((now - last) * 100) / 100);
        cJSON_AddNumberToObject(o, "frames", static_cast<double>(m.renderer.frames()));
        cJSON_AddNumberToObject(o, "stuck_nudges", static_cast<double>(m.stuck_nudges));  // v0.65
        cJSON_AddNumberToObject(o, "stream_releases", static_cast<double>(m.stream_releases));  // v0.73
        cJSON_AddBoolToObject(o, "rest_on", m.rest_on);  // v0.72: the strip follows single lamp commands
        cJSON_AddNumberToObject(o, "rest_cmds", static_cast<double>(m.rest_cmds));
        cJSON_AddNumberToObject(o, "rest_frames", static_cast<double>(m.rest_frames));
        cJSON_AddNumberToObject(o, "rest_episodes", static_cast<double>(m.rest_episodes));
        cJSON_AddNumberToObject(o, "rest_cmd_age_s", m.rest_last < 0 ? -1.0 : std::round((now - m.rest_last) * 10) / 10);
        double fps = 0.0;
        if (m.frame_times.size() >= 2) {
            const double span = m.frame_times.back() - m.frame_times.front();
            if (span > 0 && now - m.frame_times.back() < 1.0) fps = (m.frame_times.size() - 1) / span;
        }
        cJSON_AddNumberToObject(o, "fps", std::round(fps * 10) / 10);
        cJSON_AddNumberToObject(o, "bad_frames", static_cast<double>(m.bad_frames));
        cJSON_AddBoolToObject(o, "stream_active", m.stream_active);
        cJSON_AddBoolToObject(o, "old_session", m.old_session);
        cJSON_AddBoolToObject(o, "tv_locked", m.lock.status(now).locked && !(last >= 0 && now - last < 1.0));
        cJSON_AddStringToObject(o, "js_status", m.js_status.c_str());
        cJSON_AddStringToObject(o, "js_error", m.js_error.c_str());
        cJSON_AddNumberToObject(o, "js_ok_age_s", m.js_ok_time < 0 ? -1.0 : std::round((now - m.js_ok_time) * 10) / 10);
        cJSON_AddNumberToObject(o, "js_fail", static_cast<double>(m.js_fail));
        cJSON_AddNumberToObject(o, "js_lowmem", static_cast<double>(m.js_lowmem));
        cJSON_AddNumberToObject(o, "js_cost", static_cast<double>(m.js_cost));  // v0.57
        cJSON_AddNumberToObject(o, "js_free_live", static_cast<double>(m.js_free_live));
        cJSON_AddNumberToObject(o, "js_fail_streak", m.js_fail_streak);
        cJSON_AddBoolToObject(o, "demo_on", m.demo.on);
        cJSON_AddBoolToObject(o, "night_now", m.night_now);
        cJSON_AddBoolToObject(o, "capture_on", m.cap_on);
    }
    cJSON_AddNumberToObject(o, "paired", impl_->store.count());
    cJSON_AddBoolToObject(o, "running", impl_->running.load());
    {
        std::lock_guard<std::mutex> lk(impl_->js_mu);
        cJSON_AddBoolToObject(o, "js_configured", !impl_->js_user.empty() && !impl_->js_pass.empty());
    }
    return print_and_delete(o);
}

void App::capture(bool on) {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    if (on == impl_->cap_on) return;
    impl_->cap_on = on;
    if (on) {
        impl_->cap_t0 = mono_s();
        impl_->cap_until = impl_->cap_t0 + 600.0;
        impl_->cap.assign(Impl::kCapRing, Impl::CapRow());
        impl_->add_log("Hue capture started (raw frames, max 10 min)");
    } else {
        std::vector<Impl::CapRow>().swap(impl_->cap);
        impl_->add_log("Hue capture stopped");
    }
}

std::string App::capture_json(unsigned long from) {
    std::string out;
    // v0.63: ~140 B per row; reserved once so it never doubles while the rows are appended
    out.reserve(96 + kCaptureRowsPerReply * 150);
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    const unsigned long last = impl_->cap_seq;
    const unsigned long first = last >= Impl::kCapRing ? last - Impl::kCapRing + 1 : 1;
    const unsigned long start = std::max(from + 1, first);
    const unsigned long stop = std::min(last, start + kCaptureRowsPerReply - 1);  // v0.63
    out += "{\"on\":";
    out += impl_->cap_on ? "true" : "false";
    out += ",\"next\":" + std::to_string(start <= last ? stop : last);
    out += stop < last ? ",\"more\":true" : ",\"more\":false";
    out += ",\"lost\":" + std::to_string(from + 1 < first && from > 0 ? first - from - 1 : 0);
    out += ",\"rows\":[";
    bool firstRow = true;
    if (!impl_->cap.empty()) {
        for (unsigned long s = start; s <= stop; ++s) {
            const Impl::CapRow& r = impl_->cap[s % Impl::kCapRing];
            if (r.seq != s) continue;
            if (!firstRow) out += ',';
            firstRow = false;
            out += '[' + std::to_string(r.seq) + ',' + std::to_string(r.t_ms) + ',' + std::to_string(r.cs) + ',' + std::to_string(r.n);
            for (int i = 0; i < 15; ++i) out += ',' + std::to_string(r.v[i]);
            for (int i = 0; i < 9; ++i) out += ',' + std::to_string(r.out[i]);
            out += ',' + std::to_string(r.ma);
            for (int i = 0; i < 6; ++i) out += ',' + (r.js_ok ? std::to_string(r.js[i]) : std::string("-1"));
            out += ']';
        }
    }
    out += "]}";
    return out;
}

std::string App::capture_bin(unsigned long from) {
    std::string out;
    out.reserve(16 + kCaptureBinRowsPerReply * 47);
    auto u8 = [&](unsigned v) { out += static_cast<char>(v & 0xFF); };
    auto u16 = [&](unsigned v) { u8(v); u8(v >> 8); };
    auto u32 = [&](unsigned long v) { u16(v & 0xFFFF); u16((v >> 16) & 0xFFFF); };
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    const unsigned long last = impl_->cap_seq;
    const unsigned long first = last >= Impl::kCapRing ? last - Impl::kCapRing + 1 : 1;
    const unsigned long start = std::max(from + 1, first);
    const unsigned long stop = std::min(last, start + kCaptureBinRowsPerReply - 1);
    out += "AC";
    u8(1);
    u8(impl_->cap_on ? 1 : 0);
    u8(stop < last ? 1 : 0);
    u32(start <= last ? stop : last);
    u32(from + 1 < first && from > 0 ? first - from - 1 : 0);
    const size_t count_at = out.size();
    u16(0);
    unsigned rows = 0;
    if (!impl_->cap.empty()) {
        for (unsigned long s = start; s <= stop; ++s) {
            const Impl::CapRow& r = impl_->cap[s % Impl::kCapRing];
            if (r.seq != s) continue;
            u32(r.seq);
            u32(r.t_ms);
            u8(r.cs);
            u8(r.n);
            for (int i = 0; i < 15; ++i) u16(r.v[i]);
            u8(r.js_ok ? 1 : 0);
            for (int i = 0; i < 6; ++i) u8(r.js[i]);
            ++rows;
        }
    }
    out[count_at] = static_cast<char>(rows & 0xFF);
    out[count_at + 1] = static_cast<char>(rows >> 8);
    return out;
}

void App::set_night(const Night& n) {
    Night v = n;
    v.from_h = std::max(0, std::min(23, v.from_h));
    v.to_h = std::max(0, std::min(23, v.to_h));
    v.pct = std::max(5, std::min(100, v.pct));
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    impl_->night_cfg = v;
}

Night App::night() {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->night_cfg;
}

std::string App::tv_ip_seen() {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->tv_ip_seen;
}

void App::pause_jointspace(bool paused) {
    if (impl_->js_paused.exchange(paused) != paused)
        note(paused ? "firmware update: JointSpace paused (frees ~45 KB)" : "JointSpace resumed");
}

void App::set_demo(const Demo& d) {
    Demo v = d;
    if (v.bri_pct < 1) v.bri_pct = 1;
    if (v.bri_pct > 100) v.bri_pct = 100;
    if (v.speed < 0) v.speed = 0;
    if (v.speed > 255) v.speed = 255;
    if (v.fx < -1 || v.fx > 255) v.fx = -1;
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    impl_->demo = v;
}

Demo App::demo() {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->demo;
}

// v0.76: the boot intro
bool App::start_intro(double delay_s, bool boot_white) {
    const double now = mono_s();
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    if ((impl_->stream_last >= 0.0 && now - impl_->stream_last < 1.5) || impl_->rest_on) return false;  // the TV shows
    impl_->intro_start = now + std::max(0.0, std::min(60.0, delay_s));
    impl_->intro_frame_t = -1.0;
    impl_->intro_white = boot_white;
    impl_->intro_done_logged = false;
    ++impl_->intro_plays;
    impl_->add_log(boot_white ? "Boot intro: power-on, the white until the TV's start-up colours"
                   : delay_s > 0.0 ? "Boot intro: power-on, waiting for the TV's start-up colours" : "Boot intro: played from the page");
    return true;
}

void App::set_intro_gain(double gain) {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    impl_->intro_gain = std::isfinite(gain) ? std::max(0.5, std::min(3.0, gain)) : 1.0;
}

void App::set_intro_length(double s) {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    impl_->intro_len = std::isfinite(s) ? std::max(13.0, std::min(20.0, s)) : kIntroLengthDefault;
}

void App::set_intro_white_after(double s) {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    impl_->intro_white_after = std::isfinite(s) ? std::max(0.0, std::min(600.0, s)) : kIntroWhiteAfterS;
}

uint8_t App::dither_level(double v, int led, int ch) { return color_pipeline::dither_level(v, led, ch); }

bool App::boot_white_levels(const std::string& saved_strip, double out[3]) {
    color_pipeline::Settings s = saved_strip.empty() ? first_install_settings() : color_pipeline::Settings();
    if (!saved_strip.empty()) {
        cJSON* obj = cJSON_Parse(saved_strip.c_str());
        if (cJSON_IsObject(obj)) settings::merge_json(s, obj);
        if (obj) cJSON_Delete(obj);
    }
    settings::sanitize(s);
    out[0] = s.black_led_r;
    out[1] = s.black_led_g;
    out[2] = s.black_led_b;
    return s.black_mode == color_pipeline::kBlackLed;
}

void App::stop_intro() {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    impl_->intro_start = -1.0;
}

double App::intro_time() {
    std::lock_guard<std::mutex> lk(impl_->state_mu);
    return impl_->intro_start < 0.0 ? kIntroOff : mono_s() - impl_->intro_start;
}

bool App::post_demo(const std::string& body) {
    cJSON* o = cJSON_Parse(body.c_str());
    if (!cJSON_IsObject(o)) {
        if (o) cJSON_Delete(o);
        return false;
    }
    Demo d = demo();
    cJSON* v = cJSON_GetObjectItemCaseSensitive(o, "on");
    if (cJSON_IsBool(v)) d.on = cJSON_IsTrue(v);
    v = cJSON_GetObjectItemCaseSensitive(o, "fx");
    if (cJSON_IsNumber(v)) d.fx = static_cast<int>(v->valuedouble);
    v = cJSON_GetObjectItemCaseSensitive(o, "bri_pct");
    if (cJSON_IsNumber(v)) d.bri_pct = static_cast<int>(v->valuedouble);
    v = cJSON_GetObjectItemCaseSensitive(o, "speed");
    if (cJSON_IsNumber(v)) d.speed = static_cast<int>(v->valuedouble);
    cJSON_Delete(o);
    set_demo(d);
    return true;
}

std::string App::demo_json() {
    const Demo d = demo();
    cJSON* o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "on", d.on);
    cJSON_AddNumberToObject(o, "fx", d.fx);
    cJSON_AddNumberToObject(o, "bri_pct", d.bri_pct);
    cJSON_AddNumberToObject(o, "speed", d.speed);
    cJSON_AddBoolToObject(o, "running", impl_->running.load());
    char* text = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    std::string out = text ? text : "{}";
    if (text) cJSON_free(text);
    return out;
}

namespace {
std::string print_and_delete(cJSON* o) {
    char* text = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    std::string out = text ? text : "{}";
    if (text) cJSON_free(text);
    return out;
}
// v0.72 (heap_min 2.4 KB on 2026-12-03, with the page open while the TV streamed and JointSpace was on):
// /state had ~470 cJSON nodes (~65 B each on the ESP = ~30 KB at once, polled 4 times a second). The long
// lists go in as ONE prebuilt text node each (cJSON_CreateRaw): the same JSON, ~130 nodes.
template <typename V>
cJSON* rgb_rows_raw(const V& v) {
    std::string t;
    t.reserve(v.size() * 14 + 2);
    t += '[';
    char b[24];
    for (size_t i = 0; i < v.size(); ++i) {
        std::snprintf(b, sizeof b, "%s[%u,%u,%u]", i ? "," : "", static_cast<unsigned>(v[i].r), static_cast<unsigned>(v[i].g),
                      static_cast<unsigned>(v[i].b));
        t += b;
    }
    t += ']';
    return cJSON_CreateRaw(t.c_str());
}
void json_escape_into(std::string& out, const std::string& in) {
    for (char c : in) {
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (static_cast<unsigned char>(c) < 0x20) {
            out += ' ';
        } else {
            out += c;
        }
    }
}
}  // namespace

std::string App::strip_settings_json(bool can_edit, int wled_led_count) {
    color_pipeline::Settings s;
    bool preview = false;
    color_pipeline::Settings saved;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        s = impl_->strip;
        preview = impl_->strip_preview;
        if (preview) saved = impl_->strip_saved;
    }
    if (wled_led_count > 0 && s.led_count > wled_led_count) s.led_count = wled_led_count;
    cJSON* o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "available", true);
    cJSON_AddBoolToObject(o, "can_edit", can_edit);
    cJSON_AddBoolToObject(o, "preview", preview);  // v0.51: white balance / brightness not saved yet
    if (preview) {  // ... and what is saved (the page's Cancel after a reload)
        cJSON* sv = cJSON_CreateObject();
        cJSON_AddNumberToObject(sv, "wb_r", saved.wb_r);
        cJSON_AddNumberToObject(sv, "wb_g", saved.wb_g);
        cJSON_AddNumberToObject(sv, "wb_b", saved.wb_b);
        cJSON_AddNumberToObject(sv, "brightness", saved.brightness);
        cJSON_AddBoolToObject(sv, "cm_on", saved.cm_on);  // v0.52
        cJSON* scm = cJSON_CreateArray();
        for (double v : saved.cm) cJSON_AddItemToArray(scm, cJSON_CreateNumber(v));
        cJSON_AddItemToObject(sv, "cm", scm);
        cJSON_AddNumberToObject(sv, "trim_warm", saved.trim_warm);  // v0.55
        cJSON_AddNumberToObject(sv, "trim_green", saved.trim_green);
        cJSON_AddNumberToObject(sv, "saturation", saved.saturation);
        cJSON_AddItemToObject(o, "saved", sv);
    }
    cJSON_AddItemToObject(o, "settings", settings::to_json(s));
    cJSON_AddItemToObject(o, "defaults", settings::to_json(impl_->config.first_install_profile ? first_install_settings()
                                                                                                 : color_pipeline::Settings{}));
    cJSON* limits = cJSON_CreateObject();
    cJSON_AddNumberToObject(limits, "current_budget_ma_max", color_pipeline::kMaxBudgetMa);
    // v0.37: led_count = the LEDs USED (the rest are kept dark); at most WLED's Length (all LEDs on the strip)
    if (wled_led_count > 0) cJSON_AddNumberToObject(limits, "led_count_max", wled_led_count);
    cJSON_AddItemToObject(o, "limits", limits);
    return print_and_delete(o);
}

int App::post_test_colour(const std::string& body, std::string* reply, TestColour* out) {
    cJSON* in = body.empty() ? nullptr : cJSON_Parse(body.c_str());
    if (!cJSON_IsObject(in)) {
        if (in) cJSON_Delete(in);
        if (reply) *reply = "{\"error\":\"invalid_json\"}";
        return 400;
    }
    TestColour t;
    if (cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(in, "off"))) {
        cJSON_Delete(in);
        if (out) *out = t;
        if (reply) *reply = "{\"ok\":true,\"off\":true}";
        return 200;
    }
    auto whole = [&](const char* k, int lo, int hi, int dflt, bool need, bool* ok) {
        cJSON* v = cJSON_GetObjectItemCaseSensitive(in, k);
        if (!v) {
            if (need) *ok = false;
            return dflt;
        }
        if (!cJSON_IsNumber(v) || !std::isfinite(v->valuedouble) || v->valuedouble != std::floor(v->valuedouble) ||
            v->valuedouble < lo || v->valuedouble > hi) {
            *ok = false;
            return dflt;
        }
        return (int)v->valuedouble;
    };
    bool rgb_ok = true, ms_ok = true;
    const int r = whole("r", 0, 255, 0, true, &rgb_ok), g = whole("g", 0, 255, 0, true, &rgb_ok),
              b = whole("b", 0, 255, 0, true, &rgb_ok);
    const int ms = whole("ms", 500, 60000, 30000, false, &ms_ok);
    cJSON_Delete(in);
    if (!rgb_ok || !ms_ok) {
        if (reply) *reply = rgb_ok ? "{\"error\":\"ms_500_60000\"}" : "{\"error\":\"rgb_0_255\"}";
        return 422;
    }
    color_pipeline::Settings s;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        s = impl_->strip;
    }
    // the current budget holds for a test colour too: scale the whole colour down if needed
    color_pipeline::RGB8 c{(uint8_t)r, (uint8_t)g, (uint8_t)b};
    const int n = std::max(1, s.led_count);
    const double budget = color_pipeline::effective_budget_ma(s);  // the port limit minus the board's share
    const double idle = s.idle_ma_per_led * n, col = color_pipeline::led_colour_ma(c, s) * n;
    bool scaled = false;
    if (col > 0.0 && idle + col > budget) {
        const double f = std::max(0.0, (budget - idle) / col);
        c = {(uint8_t)std::floor(r * f), (uint8_t)std::floor(g * f), (uint8_t)std::floor(b * f)};
        scaled = true;
    }
    t.on = true;
    t.r = c.r;
    t.g = c.g;
    t.b = c.b;
    t.ms = ms;
    if (out) *out = t;
    if (reply) {
        char buf[120];
        snprintf(buf, sizeof buf, "{\"ok\":true,\"rgb\":[%d,%d,%d],\"scaled\":%s,\"ms\":%d}", c.r, c.g, c.b,
                 scaled ? "true" : "false", ms);
        *reply = buf;
    }
    return 200;
}

int App::post_strip_settings(const std::string& body, int wled_led_count, std::string* reply, StripConfig* applied,
                             bool* previewed) {
    cJSON* in = body.empty() ? nullptr : cJSON_Parse(body.c_str());
    if (!cJSON_IsObject(in)) {
        if (in) cJSON_Delete(in);
        if (reply) *reply = "{\"error\":\"invalid_json\"}";
        return 400;
    }
    // v0.51: "preview": true = the eye fine-tune sliders. Only the white balance and the
    // brightness, applied at once but NOT saved (no NVS write while a slider moves); a normal
    // POST (Save, or Cancel with the old values) saves and ends the preview.
    // v0.52: also the calibration's colour matrix (cm_on: bool, cm: 9 numbers), for the companion's
    // closed loop.
    const bool preview = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(in, "preview"));
    if (preview) {
        bool ok = true;
        for (cJSON* it = in->child; it; it = it->next) {
            const std::string k = it->string ? it->string : "";
            if (k == "cm_on") ok = ok && cJSON_IsBool(it);
            else if (k == "cm") ok = ok && cJSON_IsArray(it) && cJSON_GetArraySize(it) == 9;
            else if (k != "preview" && k != "wb_r" && k != "wb_g" && k != "wb_b" && k != "brightness" &&
                     k != "trim_warm" && k != "trim_green" && k != "saturation")  // v0.55: the eye trim too
                ok = false;
            else if (k != "preview" && !cJSON_IsNumber(it)) ok = false;
        }
        if (!ok) {
            cJSON_Delete(in);
            if (reply) *reply = "{\"error\":\"preview_wb_only\"}";
            return 422;
        }
    }
    cJSON_DeleteItemFromObjectCaseSensitive(in, "preview");
    color_pipeline::Settings s;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        s = impl_->strip;
        if (!preview && impl_->strip_preview) {  // a preview never gets saved by another change
            s.wb_r = impl_->strip_saved.wb_r;
            s.wb_g = impl_->strip_saved.wb_g;
            s.wb_b = impl_->strip_saved.wb_b;
            s.brightness = impl_->strip_saved.brightness;
            s.cm_on = impl_->strip_saved.cm_on;  // v0.52
            s.cm = impl_->strip_saved.cm;
            s.trim_warm = impl_->strip_saved.trim_warm;  // v0.55
            s.trim_green = impl_->strip_saved.trim_green;
            s.saturation = impl_->strip_saved.saturation;
        }
    }
    settings::merge_json(s, in);  // partial, clamped: the Linux page's older route
    cJSON_Delete(in);
    if (wled_led_count > 0 && s.led_count > wled_led_count) s.led_count = wled_led_count;  // at most WLED's Length
    settings::sanitize(s);
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        if (preview && !impl_->strip_preview) impl_->strip_saved = impl_->strip;  // the first slider move
        impl_->strip = s;
        impl_->strip_preview = preview;
    }
    if (previewed) *previewed = preview;
    if (preview) {
        if (reply) {
            char b[280];
            snprintf(b, sizeof b, "{\"preview\":true,\"wb_r\":%.3f,\"wb_g\":%.3f,\"wb_b\":%.3f,\"brightness\":%.3f,\"cm_on\":%s,"
                     "\"trim_warm\":%.3f,\"trim_green\":%.3f,\"saturation\":%.3f}",
                     s.wb_r, s.wb_g, s.wb_b, s.brightness, s.cm_on ? "true" : "false", s.trim_warm, s.trim_green, s.saturation);
            *reply = b;
        }
        return 200;
    }
    impl_->save_strip(s);
    AMBI_LOG("[app] strip settings from the page: leds=%d budget=%.0f mA mA/LED=%.1f pe=%.2f rise=%.0f ms\n",
             s.led_count, s.current_budget_ma, s.ma_per_led_full_white, s.peak_emphasis, s.rise_ms);
    if (applied) {
        StripConfig c;
        c.led_count = s.led_count;
        c.ma_per_led = s.ma_per_led_full_white;
        c.budget_ma = s.current_budget_ma;
        c.esp_ma = s.esp_same_port_ma;  // v0.49: kept (set from the device settings)
        c.ma_scale_r = s.ma_scale_r;
        c.ma_scale_g = s.ma_scale_g;
        c.ma_scale_b = s.ma_scale_b;
        c.brightness = s.brightness;
        c.rise_ms = s.rise_ms;
        c.peak_emphasis = s.peak_emphasis;
        c.layout = color_pipeline::strip_layout_name(s.strip_layout);
        c.lamp_positions = s.lamp_positions;
        *applied = c;
    }
    if (reply) {
        std::string r = strip_settings_json(true, wled_led_count);
        // + "saved_to_disk": true (the page's message); NVS write errors are not reported back
        if (!r.empty() && r.back() == '}') r.insert(r.size() - 1, ",\"saved_to_disk\":true");
        *reply = r;
    }
    return 200;
}

namespace {
const char* const kWbSlotKeys[3] = {"wb_slot1", "wb_slot2", "wb_slot3"};

// 1-24 characters (UTF-8 code points), no control characters, none of < > & " ' backslash
bool wb_slot_name_ok(const std::string& n) {
    int chars = 0;
    for (unsigned char c : n) {
        if (c < 0x20 || c == 0x7f || c == '<' || c == '>' || c == '&' || c == '"' || c == '\'' || c == '\\') return false;
        if ((c & 0xC0) != 0x80) ++chars;
    }
    return chars >= 1 && chars <= 24;
}

cJSON* wb_slot_read(const Platform& p, int i) {  // the stored object, or nullptr
    if (!p.load) return nullptr;
    const std::string t = p.load(kWbSlotKeys[i]);
    if (t.empty()) return nullptr;
    cJSON* s = cJSON_Parse(t.c_str());
    cJSON* wb = cJSON_IsObject(s) ? cJSON_GetObjectItemCaseSensitive(s, "wb") : nullptr;
    if (!cJSON_IsArray(wb) || cJSON_GetArraySize(wb) != 3 || !cJSON_IsNumber(cJSON_GetArrayItem(wb, 0)) ||
        !cJSON_IsNumber(cJSON_GetArrayItem(wb, 1)) || !cJSON_IsNumber(cJSON_GetArrayItem(wb, 2))) {
        if (s) cJSON_Delete(s);
        return nullptr;
    }
    return s;
}

// v0.55: does the stored slot hold what plays now? (an older slot: no profile -> only its colour part)
bool slot_matches(cJSON* slot, const color_pipeline::Settings& s) {
    auto num = [&](const char* k, double now, double dflt, double tol) {
        cJSON* v = cJSON_GetObjectItemCaseSensitive(slot, k);
        const double want = cJSON_IsNumber(v) ? v->valuedouble : dflt;
        return std::fabs(want - now) <= tol;
    };
    cJSON* wb = cJSON_GetObjectItemCaseSensitive(slot, "wb");
    if (std::fabs(cJSON_GetArrayItem(wb, 0)->valuedouble - s.wb_r) > 1e-3 ||
        std::fabs(cJSON_GetArrayItem(wb, 1)->valuedouble - s.wb_g) > 1e-3 ||
        std::fabs(cJSON_GetArrayItem(wb, 2)->valuedouble - s.wb_b) > 1e-3)
        return false;
    if (cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(slot, "keep_pure")) == s.wb_keep_pure) return false;
    cJSON* cm = cJSON_GetObjectItemCaseSensitive(slot, "cm");
    const bool has_cm = cJSON_IsArray(cm) && cJSON_GetArraySize(cm) == 9;
    const bool cm_on = has_cm && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(slot, "cm_on"));
    if (cm_on != s.cm_on) return false;
    if (cm_on)
        for (int i = 0; i < 9; ++i)
            if (std::fabs(cJSON_GetArrayItem(cm, i)->valuedouble - s.cm[i]) > 1e-3) return false;
    cJSON* b = cJSON_GetObjectItemCaseSensitive(slot, "brightness");
    if (cJSON_IsNumber(b) && std::fabs(b->valuedouble - s.brightness) > 1e-3) return false;
    // v0.68: the internal-colour part of the profile (an older slot = before it: off, gain 1)
    auto flag = [&](const char* k, bool now) {
        cJSON* v = cJSON_GetObjectItemCaseSensitive(slot, k);
        return (cJSON_IsBool(v) ? cJSON_IsTrue(v) : false) == now;
    };
    return num("trim_warm", s.trim_warm, 0.0, 1e-3) && num("trim_green", s.trim_green, 0.0, 1e-3) &&
           num("saturation", s.saturation, 1.0, 1e-3) && flag("hue_internal", s.hue_internal) &&
           flag("dark_white", s.dark_white) && num("internal_gain", s.internal_gain, 1.0, 1e-3) &&
           (!cJSON_IsBool(cJSON_GetObjectItemCaseSensitive(slot, "hue_fix")) || flag("hue_fix", s.hue_fix)) &&
           [&] {  // v0.69: the table (a slot without one = the default table)
               cJSON* ht = cJSON_GetObjectItemCaseSensitive(slot, "hue_table");
               const color_pipeline::Settings d;
               for (int i = 0; i < 36; ++i) {
                   const double want = cJSON_IsArray(ht) && cJSON_GetArraySize(ht) == 36
                                           ? cJSON_GetArrayItem(ht, i)->valuedouble : d.hue_table[i];
                   if (std::fabs(want - s.hue_table[i]) > 1e-3) return false;
               }
               return true;
           }();
}
}  // namespace

int App::active_slot() const {
    if (!impl_->platform.load) return 0;
    const std::string t = impl_->platform.load("wb_active");
    const int n = t.empty() ? 0 : std::atoi(t.c_str());
    return n >= 1 && n <= 3 ? n : 0;
}

void App::set_active_slot(int n) {
    if (impl_->platform.save) impl_->platform.save("wb_active", n >= 1 && n <= 3 ? std::to_string(n).c_str() : "");
}

// ---- v0.55: the companion's mailbox (user: «βαριέμαι να σηκώνομαι να πιάνω το κινητό») ----------------
std::string App::companion_json(const std::string& result_info) {
    std::lock_guard<std::mutex> lk(impl_->mail_mu);
    const Impl::Mailbox& m = impl_->mail;
    const double now = mono_s();
    std::string o = "{\"available\":true,\"seq\":" + std::to_string(m.seq) + ",\"cmd\":\"" + m.cmd + "\"";
    char b[64];
    snprintf(b, sizeof b, ",\"cmd_age_s\":%.1f", m.cmd_t < 0 ? -1.0 : now - m.cmd_t);
    o += b;
    o += ",\"arg\":" + std::to_string(m.arg);
    o += ",\"what\":\"" + m.what + "\"";
    o += ",\"ack\":" + std::to_string(m.ack);
    o += ",\"phone\":" + (m.phone.empty() ? std::string("null") : m.phone);
    snprintf(b, sizeof b, ",\"phone_age_s\":%.1f", m.phone_t < 0 ? -1.0 : now - m.phone_t);
    o += b;
    o += ",\"result\":" + (result_info.empty() ? std::string("null") : result_info) + "}";
    return o;
}

int App::post_companion(const std::string& body, std::string* reply) {
    auto fail = [&](int code, const char* err) {
        if (reply) *reply = std::string("{\"error\":\"") + err + "\"}";
        return code;
    };
    if (body.size() > 1024) return fail(413, "too_big");
    cJSON* in = cJSON_Parse(body.c_str());
    if (!cJSON_IsObject(in)) {
        if (in) cJSON_Delete(in);
        return fail(400, "invalid_json");
    }
    cJSON* jc = cJSON_GetObjectItemCaseSensitive(in, "cmd");
    cJSON* js = cJSON_GetObjectItemCaseSensitive(in, "status");
    cJSON* ja = cJSON_GetObjectItemCaseSensitive(in, "ack");
    cJSON* jsl = cJSON_GetObjectItemCaseSensitive(in, "slot");
    cJSON* jw = cJSON_GetObjectItemCaseSensitive(in, "what");
    std::string cmd, status, what;
    int arg = 0;
    if (jc) {
        cmd = cJSON_IsString(jc) ? jc->valuestring : "";
        // v0.60: also the correction from the run: try it on the strip, back, keep it in a slot
        if (cmd != "lock" && cmd != "start" && cmd != "stop" && cmd != "cancel" && cmd != "try" && cmd != "untry" &&
            cmd != "keep" && cmd != "cast") {
            cJSON_Delete(in);
            return fail(422, "cmd_lock_start_stop_cancel_try_untry_keep_cast");
        }
        // v0.61: «cast» needs what to show on the TV; «start» may say quick / full (one word from a fixed list)
        if (jw) {
            static const char* const kWhat[] = {"quick", "full", "white", "red", "yellow", "green", "blue", "grey50",
                                                "cyan", "magenta", "orange", "skin", "purple", "black", "fades"};
            what = cJSON_IsString(jw) ? jw->valuestring : "";
            bool known = false;
            for (const char* k : kWhat) known = known || what == k;
            if (!known || (cmd == "start" && what != "quick" && what != "full") || (cmd == "cast" && (what == "quick" || what == "full"))) {
                cJSON_Delete(in);
                return fail(422, "what");
            }
        }
        if (cmd == "cast" && what.empty()) {
            cJSON_Delete(in);
            return fail(422, "what");
        }
        if (cmd == "keep") {
            if (!cJSON_IsNumber(jsl) || jsl->valueint < 1 || jsl->valueint > 3) {
                cJSON_Delete(in);
                return fail(422, "slot_1_3");
            }
            arg = jsl->valueint;
        }
    }
    if (js) {
        if (!cJSON_IsObject(js)) {
            cJSON_Delete(in);
            return fail(422, "status_object");
        }
        status = print_and_delete(cJSON_Duplicate(js, 1));
        if (status.size() > 800) {  // v0.60: + placement, room light, fit (was 600)
            cJSON_Delete(in);
            return fail(422, "status_800");
        }
    }
    if (ja && !cJSON_IsNumber(ja)) {
        cJSON_Delete(in);
        return fail(422, "ack_number");
    }
    const unsigned ack = ja ? static_cast<unsigned>(std::max(0.0, ja->valuedouble)) : 0;
    const bool has_ack = ja != nullptr;
    cJSON_Delete(in);
    if (cmd.empty() && status.empty() && !has_ack) return fail(422, "cmd_or_status");
    {
        std::lock_guard<std::mutex> lk(impl_->mail_mu);
        Impl::Mailbox& m = impl_->mail;
        if (!cmd.empty()) {
            m.seq++;
            m.cmd = cmd;
            m.arg = arg;
            m.what = what;
            m.cmd_t = mono_s();
        }
        if (!status.empty()) {
            m.phone = status;
            m.phone_t = mono_s();
        }
        if (has_ack) m.ack = std::min(ack, m.seq);
    }
    if (!cmd.empty()) impl_->add_log("companion: " + cmd);
    if (reply) *reply = companion_json("");
    return 200;
}

std::string App::wb_slots_json(bool can_edit) {
    cJSON* o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "can_edit", can_edit);
    // v0.55: «Επαναφορά στη βαθμονόμηση» - the slot loaded (or saved from what is in force) last is the
    // reference; "modified" = what plays now differs from it (eye trim, brightness, a preview, ...)
    const int active = active_slot();
    cJSON_AddNumberToObject(o, "active", active);
    color_pipeline::Settings now;
    bool preview = false;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        now = impl_->strip;
        preview = impl_->strip_preview;
    }
    cJSON_AddBoolToObject(o, "preview", preview);
    cJSON* arr = cJSON_AddArrayToObject(o, "slots");
    for (int i = 0; i < 3; ++i) {
        cJSON* s = wb_slot_read(impl_->platform, i);
        cJSON* out = cJSON_CreateObject();
        cJSON_AddNumberToObject(out, "n", i + 1);
        if (!s) {
            cJSON_AddBoolToObject(out, "empty", true);
            if (i + 1 == active) cJSON_DeleteItemFromObject(o, "active"), cJSON_AddNumberToObject(o, "active", 0);
        } else {
            // v0.55: the colour profile around it (an older slot has none: shown as null)
            for (const char* k : {"brightness", "trim_warm", "trim_green", "saturation", "internal_gain"}) {
                cJSON* v = cJSON_GetObjectItemCaseSensitive(s, k);
                if (cJSON_IsNumber(v)) cJSON_AddNumberToObject(out, k, v->valuedouble);
                else cJSON_AddNullToObject(out, k);
            }
            for (const char* k : {"hue_internal", "dark_white", "hue_fix"}) {  // v0.68: null = an older slot (off)
                cJSON* v = cJSON_GetObjectItemCaseSensitive(s, k);
                if (cJSON_IsBool(v)) cJSON_AddBoolToObject(out, k, cJSON_IsTrue(v));
                else cJSON_AddNullToObject(out, k);
            }
            if (i + 1 == active) cJSON_AddBoolToObject(o, "modified", preview || !slot_matches(s, now));
            cJSON* nm = cJSON_GetObjectItemCaseSensitive(s, "name");
            cJSON_AddStringToObject(out, "name", cJSON_IsString(nm) ? nm->valuestring : "");
            cJSON_AddItemToObject(out, "wb", cJSON_Duplicate(cJSON_GetObjectItemCaseSensitive(s, "wb"), 1));
            cJSON_AddBoolToObject(out, "keep_pure", !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(s, "keep_pure")));
            // v0.53: a slot can carry the calibration's colour matrix too
            cJSON* cm = cJSON_GetObjectItemCaseSensitive(s, "cm");
            const bool has_cm = cJSON_IsArray(cm) && cJSON_GetArraySize(cm) == 9;
            cJSON_AddBoolToObject(out, "cm_on", has_cm && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "cm_on")));
            if (has_cm) cJSON_AddItemToObject(out, "cm", cJSON_Duplicate(cm, 1));
            cJSON_Delete(s);
        }
        cJSON_AddItemToArray(arr, out);
    }
    return print_and_delete(o);
}

int App::post_wb_slot(const std::string& body, int wled_led_count, std::string* reply, StripConfig* applied,
                      bool* strip_changed) {
    if (strip_changed) *strip_changed = false;
    auto fail = [&](int code, const char* err) {
        if (reply) *reply = std::string("{\"error\":\"") + err + "\"}";
        return code;
    };
    cJSON* in = body.empty() ? nullptr : cJSON_Parse(body.c_str());
    if (!cJSON_IsObject(in)) {
        if (in) cJSON_Delete(in);
        return fail(400, "invalid_json");
    }
    cJSON* jn = cJSON_GetObjectItemCaseSensitive(in, "slot");
    cJSON* ja = cJSON_GetObjectItemCaseSensitive(in, "action");
    cJSON* jm = cJSON_GetObjectItemCaseSensitive(in, "name");
    int n = cJSON_IsNumber(jn) ? jn->valueint : 0;
    const std::string act = cJSON_IsString(ja) ? ja->valuestring : "";
    std::string name = cJSON_IsString(jm) ? jm->valuestring : "";
    // v0.53: save may carry the values to store ({"wb_r","wb_g","wb_b","wb_keep_pure","cm_on","cm"}, missing =
    // as in force now) - the companion stores a correction it only previewed; copy takes slot «from» as it is
    cJSON* jv = cJSON_GetObjectItemCaseSensitive(in, "values");
    cJSON* jf = cJSON_GetObjectItemCaseSensitive(in, "from");
    const bool has_values = jv != nullptr;
    const bool values_ok = !has_values || (cJSON_IsObject(jv) && settings::validate_json(jv).empty());
    std::string values = has_values && cJSON_IsObject(jv) ? print_and_delete(cJSON_Duplicate(jv, 1)) : "";
    const int from = cJSON_IsNumber(jf) ? jf->valueint : 0;
    cJSON_Delete(in);
    if (act == "reset") n = 1;  // v0.55: the slot comes from the reference (below)
    if (n < 1 || n > 3) return fail(422, "slot_1_3");
    if (!impl_->platform.load || !impl_->platform.save) return fail(503, "no_storage");
    const char* key = kWbSlotKeys[n - 1];
    if (act == "save") {
        if (name.empty()) {
            if (cJSON* old = wb_slot_read(impl_->platform, n - 1)) {
                cJSON* nm = cJSON_GetObjectItemCaseSensitive(old, "name");
                if (cJSON_IsString(nm)) name = nm->valuestring;
                cJSON_Delete(old);
            }
            if (name.empty()) name = "Slot " + std::to_string(n);
        }
        if (!wb_slot_name_ok(name)) return fail(422, "name_1_24_plain");
        if (!values_ok) return fail(422, "values");
        color_pipeline::Settings s;
        {
            std::lock_guard<std::mutex> lk(impl_->state_mu);
            s = impl_->strip;
        }
        if (!values.empty()) {
            cJSON* v = cJSON_Parse(values.c_str());
            settings::merge_json(s, v);  // clamped like any change
            if (v) cJSON_Delete(v);
        }
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", name.c_str());
        const double wb[3] = {s.wb_r, s.wb_g, s.wb_b};
        cJSON_AddItemToObject(o, "wb", cJSON_CreateDoubleArray(wb, 3));
        cJSON_AddBoolToObject(o, "keep_pure", s.wb_keep_pure);
        cJSON_AddBoolToObject(o, "cm_on", s.cm_on);  // v0.53
        cJSON_AddItemToObject(o, "cm", cJSON_CreateDoubleArray(s.cm.data(), 9));
        cJSON_AddNumberToObject(o, "brightness", s.brightness);  // v0.55: the whole colour profile
        cJSON_AddNumberToObject(o, "trim_warm", s.trim_warm);
        cJSON_AddNumberToObject(o, "trim_green", s.trim_green);
        cJSON_AddNumberToObject(o, "saturation", s.saturation);
        // v0.68 (user 2026-11-29: «θέσεις που δε ξέρω αν αποθηκεύονται σωστά με τα καινούρια δεδομένα»): the
        // internal colours are part of the profile - a slot tuned with them is only right with them
        cJSON_AddBoolToObject(o, "hue_internal", s.hue_internal);
        cJSON_AddNumberToObject(o, "internal_gain", s.internal_gain);
        cJSON_AddBoolToObject(o, "dark_white", s.dark_white);
        cJSON_AddBoolToObject(o, "hue_fix", s.hue_fix);
        cJSON_AddItemToObject(o, "hue_table", cJSON_CreateDoubleArray(s.hue_table.data(), 36));  // v0.69
        char* t = cJSON_PrintUnformatted(o);
        cJSON_Delete(o);
        const bool ok = t && impl_->platform.save(key, t);
        if (t) cJSON_free(t);
        if (!ok) return fail(500, "save_failed");
        if (values.empty()) set_active_slot(n);  // what plays now is in this slot: the new reference
        AMBI_LOG("[app] white balance -> slot %d\n", n);
    } else if (act == "load" || act == "reset") {
        if (act == "reset") {  // v0.55: back to the reference slot, exactly
            n = active_slot();
            if (n < 1) return fail(409, "no_reference");
        }
        cJSON* s = wb_slot_read(impl_->platform, n - 1);
        if (!s) return fail(422, "slot_empty");
        cJSON* wb = cJSON_GetObjectItemCaseSensitive(s, "wb");
        cJSON* b = cJSON_CreateObject();
        cJSON_AddNumberToObject(b, "wb_r", cJSON_GetArrayItem(wb, 0)->valuedouble);
        cJSON_AddNumberToObject(b, "wb_g", cJSON_GetArrayItem(wb, 1)->valuedouble);
        cJSON_AddNumberToObject(b, "wb_b", cJSON_GetArrayItem(wb, 2)->valuedouble);
        cJSON_AddBoolToObject(b, "wb_keep_pure", !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(s, "keep_pure")));
        // v0.53: the slot's colour matrix (an older slot = without one: cm_on false)
        cJSON* cm = cJSON_GetObjectItemCaseSensitive(s, "cm");
        const bool has_cm = cJSON_IsArray(cm) && cJSON_GetArraySize(cm) == 9;
        cJSON_AddBoolToObject(b, "cm_on", has_cm && cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(s, "cm_on")));
        if (has_cm) cJSON_AddItemToObject(b, "cm", cJSON_Duplicate(cm, 1));
        // v0.55: the profile; an older slot: the eye trim / saturation off, the brightness as it is
        for (const char* k : {"brightness", "trim_warm", "trim_green", "saturation"}) {
            cJSON* v = cJSON_GetObjectItemCaseSensitive(s, k);
            if (cJSON_IsNumber(v)) cJSON_AddNumberToObject(b, k, v->valuedouble);
            else if (k[0] == 't') cJSON_AddNumberToObject(b, k, 0.0);
            else if (k[0] == 's') cJSON_AddNumberToObject(b, k, 1.0);
        }
        // v0.68: an older slot was made without the internal colours: load it that way (off, gain 1)
        {
            cJSON* v = cJSON_GetObjectItemCaseSensitive(s, "hue_internal");
            cJSON_AddBoolToObject(b, "hue_internal", cJSON_IsTrue(v));
            v = cJSON_GetObjectItemCaseSensitive(s, "dark_white");
            cJSON_AddBoolToObject(b, "dark_white", cJSON_IsTrue(v));
            v = cJSON_GetObjectItemCaseSensitive(s, "hue_fix");
            cJSON_AddBoolToObject(b, "hue_fix", cJSON_IsTrue(v));
            v = cJSON_GetObjectItemCaseSensitive(s, "internal_gain");
            cJSON_AddNumberToObject(b, "internal_gain", cJSON_IsNumber(v) ? v->valuedouble : 1.0);
            // v0.69: the slot's table, or the default one (a v0.68 slot was made with it)
            v = cJSON_GetObjectItemCaseSensitive(s, "hue_table");
            if (cJSON_IsArray(v) && cJSON_GetArraySize(v) == 36) {
                cJSON_AddItemToObject(b, "hue_table", cJSON_Duplicate(v, 1));
            } else {
                const color_pipeline::Settings d;
                cJSON_AddItemToObject(b, "hue_table", cJSON_CreateDoubleArray(d.hue_table.data(), 36));
            }
        }
        cJSON_Delete(s);
        const std::string sb = print_and_delete(b);
        std::string r;
        const int code = post_strip_settings(sb, wled_led_count, &r, applied);  // clamped as any page change
        if (code != 200) {
            if (reply) *reply = r;
            return code;
        }
        if (strip_changed) *strip_changed = true;
        set_active_slot(n);
        AMBI_LOG("[app] white balance <- slot %d\n", n);
    } else if (act == "clear") {
        if (!impl_->platform.save(key, "")) return fail(500, "save_failed");
        if (active_slot() == n) set_active_slot(0);
    } else if (act == "copy") {  // v0.53: slot «from» -> this slot, name and all
        if (from < 1 || from > 3 || from == n) return fail(422, "from_1_3");
        cJSON* src = wb_slot_read(impl_->platform, from - 1);
        if (!src) return fail(422, "slot_empty");
        const std::string t = print_and_delete(src);
        if (!impl_->platform.save(key, t.c_str())) return fail(500, "save_failed");
        AMBI_LOG("[app] slot %d -> slot %d\n", from, n);
    } else {
        return fail(422, "action_save_load_clear_copy_reset");
    }
    if (reply) *reply = wb_slots_json(true);
    return 200;
}

std::string App::page_state_json(const PageInfo& info) {
    const Status st = status(0.0);
    const double now = mono_s();
    color_pipeline::Settings s;
    std::vector<huestream::Channel> channels;
    int colorspace;
    std::string version;
    unsigned long bad;
    std::vector<color_pipeline::RGB8> leds;
    color_pipeline::RenderInfo ri;
    std::string phase;
    double ma, last_frame;
    bool driving;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        s = impl_->strip;
        channels = impl_->last_channels;
        colorspace = impl_->last_colorspace;
        version = impl_->last_version;
        bad = impl_->bad_frames;
        leds = impl_->renderer.leds();
        ri = impl_->renderer.info();
        phase = impl_->renderer.phase();
        ma = impl_->renderer.current_ma();
        last_frame = impl_->renderer.last_frame_time();
        driving = impl_->renderer.driving();
    }
    const bool demo_now = info.demo_showing && !st.live;
    const int nlamps = static_cast<int>(channels.size());

    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "schema", "ambilight-monitor/1");
    cJSON_AddBoolToObject(root, "demo", demo_now);
    {  // v0.76: the boot intro: seconds into it (negative = waiting for the TV's colours), absent = not playing
        const double it = intro_time();
        if (it != kIntroOff) {
            cJSON* io = cJSON_CreateObject();
            cJSON_AddNumberToObject(io, "t", std::round(it * 10.0) / 10.0);
            {  // v0.78: "white" = the power-on white before / after the colours; v0.80: the user's length
                std::lock_guard<std::mutex> lk(impl_->state_mu);
                cJSON_AddNumberToObject(io, "length", impl_->intro_len);
                cJSON_AddBoolToObject(io, "white", impl_->intro_white);
            }
            cJSON_AddItemToObject(root, "intro", io);
        }
    }
    cJSON_AddStringToObject(root, "platform", "esp32");
    // v0.37: JointSpace (the TV's own sides) when it is live
    std::vector<jointspace::Zone> jl, jt, jr;
    std::string js_status, js_error;
    double js_age = -1.0, js_fps = 0.0, cw = 0.0, cfresh = 1.0;
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        js_status = impl_->js_status;
        js_error = impl_->js_error;
        if (impl_->js_ok_time >= 0) js_age = now - impl_->js_ok_time;
        while (!impl_->js_times.empty() && now - impl_->js_times.front() > 5.0) impl_->js_times.pop_front();
        js_fps = impl_->js_times.size() / 5.0;
        cw = impl_->corner_weight;
        cfresh = impl_->corner_fresh_now;  // v0.61
        if (js_status == "live" && js_age >= 0 && js_age <= Impl::kJsMaxAgeS) {
            jl = impl_->js_left;
            jt = impl_->js_top;
            jr = impl_->js_right;
        } else if (js_status == "live") {
            js_status = "stale";
        }
    }
    auto zones = [](const std::vector<jointspace::Zone>& v) { return rgb_rows_raw(v); };  // v0.72
    cJSON* topo = cJSON_CreateObject();
    cJSON_AddNumberToObject(topo, "layers", 1);
    cJSON_AddNumberToObject(topo, "left", static_cast<double>(jl.size()));
    cJSON_AddNumberToObject(topo, "top", static_cast<double>(jt.size()));
    cJSON_AddNumberToObject(topo, "right", static_cast<double>(jr.size()));
    cJSON_AddNumberToObject(topo, "bottom", 0);
    cJSON_AddItemToObject(root, "topology", topo);
    cJSON* sides = cJSON_CreateObject();
    cJSON_AddItemToObject(sides, "left", zones(jl));
    cJSON_AddItemToObject(sides, "top", zones(jt));
    cJSON_AddItemToObject(sides, "right", zones(jr));
    cJSON_AddItemToObject(root, "sides", sides);

    // the Hue lamps: the last frame as received (only while it is live)
    const double age_s = last_frame >= 0 ? now - last_frame : -1.0;
    // v0.70: each lamp also «as the TV inside» (after hue_internal + the per-hue table, gain 1 = the JointSpace scale)
    bool map_fix = false;
    std::array<double, 36> map_table{};
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        map_fix = impl_->strip.hue_fix;
        map_table = impl_->strip.hue_table;
    }
    // v0.72: each lamp as one prebuilt text node (was ~20 cJSON nodes a lamp); lamps also while the strip
    // follows the TV's single lamp commands
    const bool lamps_now = st.live || st.rest;
    cJSON* bottom = cJSON_CreateArray();
    for (int i = 0; i < nlamps; ++i) {
        const huestream::Channel& ch = channels[static_cast<size_t>(i)];
        const std::string name = i < static_cast<int>(impl_->lamp_names.size()) ? impl_->lamp_names[static_cast<size_t>(i)]
                                                                                : "Lamp " + std::to_string(i + 1);
        std::string t;
        t.reserve(200);
        t += "{\"id\":\"" + std::to_string(i + 1) + "\",\"name\":\"";
        json_escape_into(t, name);
        t += '"';
        char b[96];
        if (lamps_now) {
            color_pipeline::RGB8 rgb;
            if (colorspace == 1) {
                const double x = ch.a / 65535.0, y = ch.b / 65535.0, bri = ch.c / 65535.0 * 254.0;
                rgb = color_pipeline::xy_bri_to_rgb(x, y, bri);
                const color_pipeline::RGB8 in = color_pipeline::hue_to_internal(
                    color_pipeline::srgb_to_led(rgb), ch.c / 65535.0, 1.0, map_fix ? map_table.data() : nullptr);
                std::snprintf(b, sizeof b, ",\"internal\":[%u,%u,%u],\"xy\":[%.5f,%.5f],\"bri8\":%.3f", in.r, in.g, in.b, x, y,
                              ch.c / 257.0);
                t += b;
            } else {
                rgb = {color_pipeline::rgb16_to_8(ch.a), color_pipeline::rgb16_to_8(ch.b), color_pipeline::rgb16_to_8(ch.c)};
                t += ",\"xy\":null,\"bri8\":null";
            }
            std::snprintf(b, sizeof b, ",\"rgb\":[%u,%u,%u],\"raw16\":[%u,%u,%u],\"age_ms\":%.1f}", rgb.r, rgb.g, rgb.b,
                          static_cast<unsigned>(ch.a), static_cast<unsigned>(ch.b), static_cast<unsigned>(ch.c),
                          age_s < 0 ? 0.0 : age_s * 1000.0);
            t += b;
        } else {
            t += ",\"rgb\":null,\"xy\":null,\"bri8\":null,\"raw16\":null,\"age_ms\":null}";
        }
        cJSON_AddItemToArray(bottom, cJSON_CreateRaw(t.c_str()));
    }
    cJSON_AddItemToObject(root, "bottom", bottom);
    // v0.65: the corner lamps against the TV's own bottom zones of the sides (the page shows it smoothed)
    if (st.live && colorspace == 1 && nlamps >= 5 && !jl.empty() && !jr.empty() &&
        static_cast<int>(channels.size()) >= nlamps) {
        cJSON* match = cJSON_CreateObject();
        bool hue_fix = false;  // v0.68: the match line uses the same per-hue table as the strip
        std::array<double, 36> table{};
        {
            std::lock_guard<std::mutex> lk(impl_->state_mu);
            hue_fix = impl_->strip.hue_fix;
            table = impl_->strip.hue_table;
        }
        auto one = [&](const char* key, const huestream::Channel& ch, const jointspace::Zone& z) {
            double d = 0.0, lvl = 0.0;
            if (color_pipeline::side_match(ch.a, ch.b, ch.c, {z.r, z.g, z.b}, d, lvl, hue_fix ? table.data() : nullptr)) {
                cJSON* m = cJSON_CreateObject();
                cJSON_AddNumberToObject(m, "d", std::round(d * 1000) / 1000);
                cJSON_AddNumberToObject(m, "lvl", std::round(lvl * 100) / 100);
                cJSON_AddItemToObject(match, key, m);
            } else {
                cJSON_AddNullToObject(match, key);
            }
        };
        one("left", channels[0], jl.front());
        one("right", channels[static_cast<size_t>(nlamps - 1)], jr.back());
        cJSON_AddItemToObject(root, "match", match);
    }

    cJSON* sources = cJSON_CreateObject();
    cJSON* js = cJSON_CreateObject();
    cJSON_AddStringToObject(js, "status", js_status.c_str());
    if (js_error.empty()) cJSON_AddNullToObject(js, "error");
    else cJSON_AddStringToObject(js, "error", js_error.c_str());
    if (js_age >= 0) cJSON_AddNumberToObject(js, "age_ms", js_age * 1000.0);
    else cJSON_AddNullToObject(js, "age_ms");
    cJSON_AddNumberToObject(js, "fps", js_fps);
    cJSON_AddItemToObject(sources, "jointspace", js);
    cJSON* hue = cJSON_CreateObject();
    const char* hue_status = demo_now ? "demo" : st.live ? "live" : st.rest ? "rest" : !st.stream_active ? "inactive" : last_frame < 0 ? "waiting" : "stale";
    cJSON_AddStringToObject(hue, "status", hue_status);
    if (age_s >= 0) cJSON_AddNumberToObject(hue, "age_ms", age_s * 1000.0);
    else cJSON_AddNullToObject(hue, "age_ms");
    cJSON_AddNumberToObject(hue, "fps", st.fps);
    cJSON_AddNumberToObject(hue, "frames", static_cast<double>(st.frames));
    cJSON_AddNumberToObject(hue, "bad_frames", static_cast<double>(bad));
    if (version.empty()) cJSON_AddNullToObject(hue, "version");
    else cJSON_AddStringToObject(hue, "version", version.c_str());
    if (colorspace < 0) cJSON_AddNullToObject(hue, "colorspace");
    else cJSON_AddNumberToObject(hue, "colorspace", colorspace);
    if (st.old_session) {  // v0.37: the page's "old session" banner (the bridge is nudging the TV to reconnect)
        cJSON* old = cJSON_CreateObject();
        std::string ip;
        unsigned long nudges;
        {
            std::lock_guard<std::mutex> lk(impl_->state_mu);
            ip = impl_->old_session_ip;
            nudges = impl_->nudges;
        }
        cJSON_AddStringToObject(old, "ip", ip.c_str());
        cJSON_AddNumberToObject(old, "packets", 0);
        cJSON_AddNumberToObject(old, "lamp_checks_failed", static_cast<double>(nudges));
        cJSON_AddItemToObject(hue, "old_session", old);
    } else {
        cJSON_AddNullToObject(hue, "old_session");
    }
    if (st.tv_locked) {
        cJSON* l = cJSON_CreateObject();
        cJSON_AddStringToObject(l, "reason", st.tv_lock_reason.c_str());
        cJSON_AddStringToObject(l, "detail", st.tv_lock_detail.c_str());
        cJSON_AddNumberToObject(l, "age_s", st.tv_lock_age_s);
        cJSON_AddBoolToObject(l, "confirmed", st.tv_lock_confirmed);
        cJSON_AddItemToObject(hue, "tv_dtls_lock", l);
    } else {
        cJSON_AddNullToObject(hue, "tv_dtls_lock");
    }
    if (st.handshake_latency_s < 0) cJSON_AddNullToObject(hue, "handshake_latency_s");
    else cJSON_AddNumberToObject(hue, "handshake_latency_s", st.handshake_latency_s);
    cJSON_AddItemToObject(sources, "hue", hue);
    cJSON_AddItemToObject(root, "sources", sources);

    // the strip: the TV's frame as computed (also while stopped: then it is not shown),
    // or WLED's demo pixels
    cJSON* output = cJSON_CreateObject();
    const bool show_tv = driving && !leds.empty() && !demo_now;
    const bool show_demo = demo_now && !info.demo_leds.empty();
    cJSON_AddBoolToObject(output, "available", show_tv || show_demo);
    if (show_tv || show_demo) {
        cJSON_AddItemToObject(output, "leds", show_tv ? rgb_rows_raw(leds) : rgb_rows_raw(info.demo_leds));  // v0.72: one text node
    } else {
        cJSON_AddNullToObject(output, "leds");
    }
    cJSON_AddStringToObject(output, "space", "led_pwm_linear");
    cJSON_AddNumberToObject(output, "estimated_ma", show_tv ? ma : show_demo ? info.demo_ma : 0.0);
    // v0.49.2: what the limiter works to (the port's limit minus the board's share), so the meter reaches 100 %
    cJSON_AddNumberToObject(output, "budget_ma", color_pipeline::effective_budget_ma(s));
    cJSON_AddNumberToObject(output, "port_budget_ma", s.current_budget_ma);
    cJSON_AddNumberToObject(output, "ma_per_led_full_white", s.ma_per_led_full_white);
    cJSON_AddNumberToObject(output, "used_anchors", ri.used_anchors);
    cJSON* lim = cJSON_CreateObject();
    cJSON_AddStringToObject(lim, "mode", show_tv && phase == "live" ? ri.limit_mode : "none");
    cJSON_AddNumberToObject(lim, "peak_emphasis", s.peak_emphasis);
    cJSON_AddNumberToObject(lim, "peak_scale", ri.peak_scale);
    cJSON_AddNumberToObject(lim, "min_scale", ri.min_scale);
    cJSON* pk = cJSON_CreateArray();
    if (show_tv)
        for (int p : ri.peak_leds) cJSON_AddItemToArray(pk, cJSON_CreateNumber(p));
    cJSON_AddItemToObject(lim, "peak_leds", pk);
    cJSON_AddNumberToObject(lim, "rise_ms", s.rise_ms);
    cJSON_AddNumberToObject(lim, "lamp_inset", s.lamp_inset);
    cJSON_AddStringToObject(lim, "blend_mode", color_pipeline::blend_mode_name(s.blend_mode));
    cJSON_AddStringToObject(lim, "corner_mode", color_pipeline::corner_mode_name(s.corner_mode));
    cJSON_AddNumberToObject(lim, "blend_softness", s.blend_softness);
    const int lc = nlamps > 0 ? nlamps : impl_->config.lamps;
    cJSON_AddNumberToObject(lim, "peak_drift_leds", color_pipeline::peak_drift_amplitude(s, lc));
    cJSON_AddNumberToObject(lim, "peak_offset_leds", std::round(ri.peak_offset_leds * 100) / 100);
    cJSON_AddNumberToObject(lim, "wear_strength", 0);
    cJSON_AddBoolToObject(lim, "wear_applied", false);
    cJSON_AddBoolToObject(lim, "peak_drift_auto", s.peak_drift_leds < 0.0);
    cJSON_AddStringToObject(lim, "peak_drift_shape", color_pipeline::drift_shape_name(s.peak_drift_shape));
    cJSON_AddBoolToObject(lim, "end_lamps", color_pipeline::end_lamps_active(s, lc));
    cJSON_AddStringToObject(lim, "strip_layout", color_pipeline::strip_layout_name(s.strip_layout));
    cJSON_AddNumberToObject(lim, "edge_leds", s.edge_leds);
    cJSON_AddNumberToObject(lim, "edge_strength", s.edge_strength);
    cJSON_AddStringToObject(lim, "edge_source",
                            color_pipeline::edge_source_name(color_pipeline::edge_source_resolved(s, lc)));
    cJSON_AddStringToObject(lim, "edge_source_setting", color_pipeline::edge_source_name(s.edge_source));
    cJSON_AddNumberToObject(lim, "corner_weight", std::round(cw * 100) / 100);
    cJSON_AddNumberToObject(lim, "corner_fresh", std::round(cfresh * 100) / 100);  // v0.61: age / scene-cut factor
    cJSON_AddStringToObject(lim, "output_phase", demo_now ? "live" : phase.c_str());
    cJSON_AddNumberToObject(lim, "wanted_ma", show_tv ? std::round(ri.wanted_ma) : 0.0);
    cJSON_AddNumberToObject(lim, "black_lamps", show_tv ? ri.black_lamps : 0);  // v0.62: lamps on the TV's «black»
    cJSON_AddNumberToObject(lim, "target_ma", show_tv ? ma : 0.0);
    cJSON_AddItemToObject(output, "limit", lim);
    cJSON_AddNullToObject(output, "compare_pe0");
    cJSON_AddStringToObject(output, "note", demo_now ? "WLED's demo effect: WLED's pixels and its own current estimate"
                                                     : "computed on the ESP (StreamRenderer), linear LED PWM values; estimate, not measured");
    cJSON* wled = cJSON_CreateObject();
    cJSON_AddBoolToObject(wled, "enabled", impl_->running.load());
    cJSON_AddStringToObject(wled, "target", info.output_target.c_str());
    cJSON_AddNumberToObject(wled, "fps", info.output_fps);
    cJSON_AddNumberToObject(wled, "frames", 0);
    cJSON_AddNumberToObject(wled, "errors", 0);
    cJSON_AddNullToObject(wled, "last_error");
    cJSON_AddItemToObject(output, "wled", wled);
    cJSON_AddItemToObject(root, "output", output);

    cJSON* ident = cJSON_CreateObject();
    cJSON_AddStringToObject(ident, "name", impl_->identity.name.c_str());
    cJSON_AddStringToObject(ident, "mac", impl_->identity.mac.c_str());
    cJSON_AddStringToObject(ident, "bridgeid", impl_->identity.bridgeid.c_str());
    cJSON_AddStringToObject(ident, "ip", impl_->identity.ip.c_str());
    cJSON_AddItemToObject(root, "identity", ident);
    cJSON_AddNumberToObject(root, "pairing_known_users", st.paired_users);
    cJSON_AddBoolToObject(root, "control_enabled", false);
    cJSON_AddStringToObject(root, "bridge_version", info.version.c_str());
    cJSON_AddBoolToObject(root, "restart_available", false);
    cJSON_AddStringToObject(root, "service", impl_->running ? "running" : "stopped");
    cJSON_AddBoolToObject(root, "service_controls", true);
    cJSON* link = cJSON_CreateObject();
    cJSON_AddBoolToObject(link, "required", true);
    cJSON_AddNumberToObject(link, "remaining_ms", static_cast<double>(st.link_remaining_ms));
    cJSON_AddBoolToObject(link, "tv_waiting", st.tv_wants_pair);
    cJSON_AddNullToObject(link, "refused_ago_ms");
    cJSON_AddNullToObject(link, "paired_ago_ms");
    cJSON_AddItemToObject(root, "link_button", link);

    const Demo d = demo();
    cJSON* dj = cJSON_CreateObject();
    cJSON_AddBoolToObject(dj, "on", d.on);
    cJSON_AddBoolToObject(dj, "showing", demo_now);
    cJSON_AddNumberToObject(dj, "fx", info.demo_fx >= 0 ? info.demo_fx : d.fx);
    cJSON_AddStringToObject(dj, "fx_name", info.demo_fx_name.c_str());
    cJSON_AddNumberToObject(dj, "bri_pct", d.bri_pct);
    cJSON_AddNumberToObject(dj, "speed", d.speed);
    cJSON_AddItemToObject(root, "esp_demo", dj);
    cJSON* dev = cJSON_CreateObject();
    cJSON_AddNumberToObject(dev, "wled_led_count", info.wled_led_count);
    cJSON_AddNumberToObject(dev, "free_heap", static_cast<double>(info.free_heap));
    cJSON_AddBoolToObject(dev, "can_edit", info.can_edit);
    cJSON_AddNumberToObject(dev, "loop_count", static_cast<double>(info.loop_count));
    cJSON_AddNumberToObject(dev, "heap_total", static_cast<double>(info.heap_total));
    cJSON_AddNumberToObject(dev, "heap_min", static_cast<double>(info.heap_min));
    cJSON_AddNumberToObject(dev, "heap_max_block", static_cast<double>(info.heap_max_block));
    cJSON_AddNumberToObject(dev, "app_size", static_cast<double>(info.app_size));
    cJSON_AddNumberToObject(dev, "app_slot", static_cast<double>(info.app_slot));
    cJSON_AddNumberToObject(dev, "flash_size", static_cast<double>(info.flash_size));
    cJSON_AddNumberToObject(dev, "fs_used", static_cast<double>(info.fs_used));
    cJSON_AddNumberToObject(dev, "fs_total", static_cast<double>(info.fs_total));
    const ambi_dtls::Stats ds = ambi_dtls::stats();
    cJSON_AddNumberToObject(dev, "dtls_accept_turns", static_cast<double>(ds.accept_turns));
    cJSON_AddNumberToObject(dev, "dtls_select_errors", static_cast<double>(ds.select_errors));
    cJSON_AddNumberToObject(dev, "dtls_peek_errors", static_cast<double>(ds.peek_errors));
    cJSON_AddNumberToObject(dev, "dtls_fd", ds.fd);
    cJSON_AddItemToObject(root, "device", dev);
    return print_and_delete(root);
}


// ---- v0.37: JointSpace ------------------------------------------------------------

// v0.47: memory guard for the JointSpace TLS connection (see Platform::heap)
namespace {
constexpr size_t kJsMinFree = 80000;   // to open a connection: free heap ...
// v0.49: was 45000 - but a TLS connection allocates ~17 KB pieces (2 x 16 KB record buffers + small
// ones), and after a low-heap moment the heap stayed fragmented (90-100 KB free, largest block
// 41 KB): JointSpace never came back (v0.48 on the device, 2026-11-20).
constexpr size_t kJsMinBlock = 20000;  // ... and the largest block
// v0.57 (2026-11-25: 4 panics with JointSpace on, a Wi-Fi buffer could not be had at 19.7 KB free; min free 3.9-6.6 KB
// within a minute of a boot with the page open): close it earlier, and also when no 12 KB block is left
constexpr size_t kJsDropFree = 30000;  // while connected: below this, close it (frees ~45 KB)
constexpr size_t kJsDropBlock = 12000;
constexpr double kJsSettleS = 4.0;     // after the Hue stream starts (its DTLS handshake first)
constexpr double kJsLowMemPauseS = 30.0;
}  // namespace

void App::run_jointspace() {
    Impl* m = impl_;
    m->load_js();
    jointspace::Client client;
    bool connected = false;  // a connection is (probably) open: close it when the TV stops streaming
    double stream_since = -1.0, lowmem_until = -1.0;
    auto heap_ok = [m](size_t min_free, size_t min_block) {
        if (!m->platform.heap) return true;
        size_t f = 0, b = 0;
        m->platform.heap(&f, &b);
        return f >= min_free && b >= min_block;
    };
    auto heap_low = [m]() {
        if (!m->platform.heap) return false;
        size_t f = 0, b = 0;
        m->platform.heap(&f, &b);
        return f < kJsDropFree || b < kJsDropBlock;
    };
    auto heap_free = [m]() -> long {
        if (!m->platform.heap) return -1;
        size_t f = 0, b = 0;
        m->platform.heap(&f, &b);
        return static_cast<long>(f);
    };
    int failures = 0;
    std::string prev;
    auto set_status = [m](const char* status, const std::string& error) {
        std::lock_guard<std::mutex> lk(m->state_mu);
        m->js_status = status;
        m->js_error = error;
    };
    while (!m->stop) {
        // v0.63: a failed allocation in this task (std::string / vector growth while the heap is tight) must
        // not end in abort(): drop the connection, back off, count it as low memory
        try {
        // v0.45: a pairing asked for from the page (one step at a time; polling pauses meanwhile)
        int cmd = 0;
        std::string pair_ip, pair_pin;
        jointspace::PairState pair_st;
        {
            std::lock_guard<std::mutex> lk(m->js_mu);
            cmd = m->js_pair_cmd;
            m->js_pair_cmd = 0;
            pair_ip = m->js_pair_ip;
            pair_pin = m->js_pair_pin;
            pair_st = m->js_pair;
            if (m->js_pair_state == "waiting_pin" && m->js_pair_deadline > 0 && mono_s() > m->js_pair_deadline) {
                m->js_pair_state = "failed";
                m->js_pair_error = "pin_timeout";
            }
        }
        if (cmd) {
            if (connected) {
                client.reset();
                connected = false;
            }
            std::string err;
            if (!heap_ok(kJsMinFree, kJsMinBlock)) {  // v0.47
                std::lock_guard<std::mutex> lk(m->js_mu);
                m->js_pair_state = "failed";
                m->js_pair_error = "low_memory";
                m->js_pair_time = mono_s();
                continue;
            }
            if (cmd == 1) {
                jointspace::PairState st;
                const bool ok = jointspace::pair_request(pair_ip, "AmbiBottom", st, err);
                std::lock_guard<std::mutex> lk(m->js_mu);
                m->js_pair_time = mono_s();
                if (ok) {
                    m->js_pair = st;
                    m->js_pair_state = "waiting_pin";
                    m->js_pair_error.clear();
                    m->js_pair_deadline = mono_s() + (st.timeout_s > 0 ? st.timeout_s : 60);
                } else {
                    m->js_pair_state = "failed";
                    m->js_pair_error = err;
                }
            } else {
                const bool ok = jointspace::pair_grant(pair_ip, pair_st, pair_pin, err);
                bool saved = true;
                if (ok && m->platform.save)
                    saved = m->platform.save("js_user", pair_st.device_id) && m->platform.save("js_pass", pair_st.auth_key) &&
                            m->platform.save("js_ip", pair_ip);
                std::lock_guard<std::mutex> lk(m->js_mu);
                m->js_pair_time = mono_s();
                m->js_pair_pin.clear();
                if (ok) {
                    m->js_user = pair_st.device_id;
                    m->js_pass = pair_st.auth_key;
                    m->js_ip = pair_ip;
                    m->js_pair = jointspace::PairState();
                    m->js_pair_state = saved ? "done" : "failed";
                    m->js_pair_error = saved ? "" : "save_failed";
                } else {
                    // a wrong PIN can be typed again while the TV still waits
                    m->js_pair_state = (err == "invalid_pin" && mono_s() < m->js_pair_deadline) ? "waiting_pin" : "failed";
                    m->js_pair_error = err;
                }
            }
            m->add_log(std::string("JointSpace pairing: ") + (cmd == 1 ? "request" : "PIN") + " -> " + (err.empty() ? "ok" : err));
            continue;
        }
        std::string user, pass, ip;
        {
            std::lock_guard<std::mutex> lk(m->js_mu);
            user = m->js_user;
            pass = m->js_pass;
            ip = m->js_ip;
        }
        bool streaming;
        {
            std::lock_guard<std::mutex> lk(m->state_mu);
            if (ip.empty()) ip = m->tv_ip_seen;
            const double last = m->renderer.last_frame_time();
            streaming = m->stream_active || (last >= 0 && mono_s() - last < 10.0);
        }
        if (ip.empty()) ip = m->config.tv_ip;
        if (!streaming) stream_since = -1.0;
        else if (stream_since < 0) stream_since = mono_s();
        const std::string key = ip + "\n" + user + "\n" + pass;
        if (key != prev) {
            prev = key;
            failures = 0;
        }
        int delay_ms = 300;  // the Linux bridge's --js-interval 0.3
        if (!m->js_on) {  // v0.48: switched off on the page
            if (connected) {
                client.reset();
                connected = false;
            }
            set_status("off", "");
            delay_ms = 1000;
        } else if (user.empty() || pass.empty()) {
            set_status("not_configured", "");
            delay_ms = 1000;
        } else if (!streaming || ip.empty() || m->js_paused) {
            // only while the TV streams Hue: no connection held (≈45 KB of heap) otherwise.
            // v0.42: also not while a firmware update is being received (it needs the heap)
            if (connected) {
                client.reset();
                connected = false;
                AMBI_LOG(m->js_paused ? "[js] firmware update: JointSpace connection closed\n"
                                      : "[js] TV not streaming: JointSpace connection closed\n");
            }
            set_status(m->js_paused ? "paused" : "inactive", ip.empty() ? "no_tv_address" : "");
            delay_ms = 500;
        } else if (connected && heap_low()) {
            // v0.47: the heap is running out: give back the connection's ~45 KB, pause a while
            client.reset();
            connected = false;
            lowmem_until = mono_s() + kJsLowMemPauseS;
            set_status("unavailable", "low_memory");
            {
                std::lock_guard<std::mutex> lk(m->state_mu);
                m->js_lowmem++;
            }
            AMBI_LOG("[js] low memory: JointSpace connection closed for %.0f s\n", kJsLowMemPauseS);
            delay_ms = 1000;
        } else if (!connected && (mono_s() - stream_since < kJsSettleS || mono_s() < lowmem_until ||
                                  !heap_ok(kJsMinFree, kJsMinBlock))) {
            // v0.47: not yet - the Hue stream's handshake first, then only with enough memory
            if (mono_s() - stream_since >= kJsSettleS) set_status("unavailable", "low_memory");
            delay_ms = 1000;
        } else {
            jointspace::Sides sides;
            std::string err;
            const double t0 = mono_s();
            const bool was_connected = connected;
            const long free_before = was_connected ? -1 : heap_free();
            const bool ok = client.fetch(ip, user, pass, sides, err, 3000);
            connected = true;
            const double now = mono_s();
            const long free_after = heap_free();
            if (ok) {
                failures = 0;
                std::lock_guard<std::mutex> lk(m->state_mu);
                if (!was_connected && free_before >= 0 && free_after >= 0) m->js_cost = free_before - free_after;  // v0.57
                m->js_free_live = free_after;
                m->js_left = std::move(sides.left);
                m->js_top = std::move(sides.top);
                m->js_right = std::move(sides.right);
                m->js_ok_time = now;
                m->js_fail_streak = 0;  // v0.44
                m->js_status = "live";
                m->js_error.clear();
                m->js_times.push_back(now);
                while (!m->js_times.empty() && now - m->js_times.front() > 5.0) m->js_times.pop_front();
            } else {
                failures = std::min(failures + 1, 4);
                delay_ms = std::max(delay_ms, static_cast<int>(std::min(5000.0, 500.0 * (1 << failures))));
                if (err == "authentication_failed") delay_ms = 10000;  // do not hammer a TV that says no
                if (failures == 1) AMBI_LOG("[js] %s: %s\n", ip.c_str(), err.c_str());
                set_status("unavailable", err);
                {
                    std::lock_guard<std::mutex> lk(m->state_mu);  // v0.44: diagnostics
                    m->js_fail++;
                    m->js_fail_streak++;
                }
            }
            delay_ms = std::max(0, delay_ms - static_cast<int>((now - t0) * 1000.0));
        }
        m->js_conn = connected;  // v0.48
        for (int waited = 0; waited < delay_ms && !m->stop; waited += 50) {
            {
                std::lock_guard<std::mutex> lk(m->js_mu);
                if (m->js_pair_cmd) break;  // v0.45: a pairing step waits: at once
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
            } catch (const std::bad_alloc&) {
            client.reset();
            connected = false;
            lowmem_until = mono_s() + kJsLowMemPauseS;
            {
                std::lock_guard<std::mutex> lk(m->state_mu);
                ++m->js_lowmem;
            }
            set_status("unavailable", "low_memory");
            AMBI_LOG("[js] an allocation failed: JointSpace connection closed for %.0f s\n", kJsLowMemPauseS);
            std::this_thread::sleep_for(std::chrono::milliseconds(1000));
        }
    }
}

int App::js_pair_start(const std::string& body, std::string* reply) {
    impl_->load_js();
    std::string ip;
    {
        cJSON* j = cJSON_Parse(body.c_str());
        const cJSON* v = j ? cJSON_GetObjectItemCaseSensitive(j, "tv_ip") : nullptr;
        if (cJSON_IsString(v) && v->valuestring) ip = v->valuestring;
        if (j) cJSON_Delete(j);
    }
    if (ip.empty()) {
        std::lock_guard<std::mutex> lk(impl_->js_mu);
        ip = impl_->js_ip;
    }
    if (ip.empty()) {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        ip = impl_->tv_ip_seen;
    }
    if (ip.empty()) ip = impl_->config.tv_ip;
    if (ip.empty() || ip.size() > 45 || ip.find_first_not_of("0123456789.") != std::string::npos) {
        *reply = "{\"error\":\"tv_address_unknown\"}";
        return 409;
    }
    {
        std::lock_guard<std::mutex> lk(impl_->js_mu);
        impl_->js_pair_ip = ip;
        impl_->js_pair_cmd = 1;
        impl_->js_pair_state = "requesting";
        impl_->js_pair_error.clear();
        impl_->js_pair_deadline = -1.0;
    }
    note("JointSpace pairing started with " + ip + " (the TV shows a PIN)");
    *reply = js_pair_json();
    return 200;
}

int App::js_pair_pin(const std::string& body, std::string* reply) {
    std::string pin;
    {
        cJSON* j = cJSON_Parse(body.c_str());
        const cJSON* v = j ? cJSON_GetObjectItemCaseSensitive(j, "pin") : nullptr;
        if (cJSON_IsString(v) && v->valuestring) pin = v->valuestring;
        if (j) cJSON_Delete(j);
    }
    if (pin.empty() || pin.size() > 8 || pin.find_first_not_of("0123456789") != std::string::npos) {
        *reply = "{\"error\":\"pin_digits\"}";
        return 422;
    }
    {
        std::lock_guard<std::mutex> lk(impl_->js_mu);
        if (impl_->js_pair_state != "waiting_pin") {
            *reply = "{\"error\":\"no_pairing_waiting\"}";
            return 409;
        }
        impl_->js_pair_pin = pin;
        impl_->js_pair_cmd = 2;
        impl_->js_pair_state = "granting";
    }
    *reply = js_pair_json();
    return 200;
}

bool App::js_connected() const { return impl_->js_conn; }

std::string App::js_pair_json() {
    std::lock_guard<std::mutex> lk(impl_->js_mu);
    const double now = mono_s();
    cJSON* o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "state", impl_->js_pair_state.c_str());
    cJSON_AddStringToObject(o, "error", impl_->js_pair_error.c_str());
    cJSON_AddStringToObject(o, "tv_ip", impl_->js_pair_ip.c_str());
    cJSON_AddNumberToObject(o, "timeout_s",
                            impl_->js_pair_deadline > 0 ? std::max(0.0, std::round(impl_->js_pair_deadline - now)) : 0.0);
    cJSON_AddNumberToObject(o, "age_s", impl_->js_pair_time < 0 ? -1.0 : std::round(now - impl_->js_pair_time));
    return print_and_delete(o);
}

std::string App::jointspace_settings_json(bool can_edit) {
    impl_->load_js();
    std::string user, pass, ip, seen;
    {
        std::lock_guard<std::mutex> lk(impl_->js_mu);
        user = impl_->js_user;
        pass = impl_->js_pass;
        ip = impl_->js_ip;
    }
    {
        std::lock_guard<std::mutex> lk(impl_->state_mu);
        seen = impl_->tv_ip_seen;
    }
    cJSON* o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "available", true);
    cJSON_AddBoolToObject(o, "can_edit", can_edit);
    cJSON_AddBoolToObject(o, "configured", !user.empty() && !pass.empty());
    cJSON_AddBoolToObject(o, "persisted", !user.empty() && !pass.empty());
    cJSON_AddBoolToObject(o, "load_error", false);
    cJSON_AddBoolToObject(o, "enabled", impl_->js_on.load());  // v0.48
    // the address only (never the user name or password)
    cJSON_AddStringToObject(o, "tv_ip", !ip.empty() ? ip.c_str() : seen.c_str());
    cJSON_AddStringToObject(o, "tv_ip_from", !ip.empty() ? "saved" : !seen.empty() ? "hue_stream" : "none");
    return print_and_delete(o);
}

int App::post_jointspace_settings(const std::string& body, std::string* reply) {
    cJSON* in = cJSON_Parse(body.c_str());
    if (!cJSON_IsObject(in)) {
        if (in) cJSON_Delete(in);
        if (reply) *reply = "{\"error\":\"invalid_json\"}";
        return 400;
    }
    auto str = [in](const char* k, std::string* out) {
        cJSON* v = cJSON_GetObjectItemCaseSensitive(in, k);
        if (!cJSON_IsString(v) || !v->valuestring) return false;
        *out = v->valuestring;
        return true;
    };
    std::string user, pass, ip;
    const bool has_user = str("username", &user), has_pass = str("password", &pass), has_ip = str("tv_ip", &ip);
    const cJSON* en = cJSON_GetObjectItemCaseSensitive(in, "enabled");  // v0.48
    const bool has_en = cJSON_IsBool(en), en_v = cJSON_IsTrue(en);
    cJSON_Delete(in);
    auto field_ok = [](const std::string& v) {
        if (v.empty() || v.size() > 512) return false;
        for (char c : v)
            if (c == '\0' || c == '\r' || c == '\n') return false;
        return true;
    };
    if ((has_user || has_pass) && !(has_user && has_pass && field_ok(user) && field_ok(pass))) {
        if (reply) *reply = "{\"error\":\"invalid_credentials\"}";
        return 422;
    }
    if (has_ip && !ip.empty()) {
        for (char c : ip)
            if (!(std::isdigit(static_cast<unsigned char>(c)) || c == '.') || ip.size() > 15) {
                if (reply) *reply = "{\"error\":\"invalid_address\"}";
                return 422;
            }
    }
    impl_->load_js();
    {
        std::lock_guard<std::mutex> lk(impl_->js_mu);
        if (has_user) {
            impl_->js_user = user;
            impl_->js_pass = pass;
        }
        if (has_ip) impl_->js_ip = ip;
    }
    bool saved = true;
    if (impl_->platform.save) {
        if (has_user) saved = impl_->platform.save("js_user", user) && impl_->platform.save("js_pass", pass) && saved;
        if (has_ip) saved = impl_->platform.save("js_ip", ip) && saved;
        if (has_en) saved = impl_->platform.save("js_on", en_v ? "1" : "0") && saved;
    }
    if (has_en) {
        impl_->js_on = en_v;
        note(en_v ? "JointSpace on" : "JointSpace off (no connection to the TV's API)");
    }
    AMBI_LOG("[js] JointSpace settings changed from the page (credentials %s, address %s)\n", has_user ? "new" : "kept",
             has_ip ? (ip.empty() ? "auto" : ip.c_str()) : "kept");
    if (reply) {
        std::string r = jointspace_settings_json(true);
        if (!r.empty() && r.back() == '}') r.insert(r.size() - 1, saved ? ",\"saved\":true" : ",\"saved\":false");
        *reply = r;
    }
    return 200;
}

void App::note(const std::string& text) { impl_->add_log(text); }

std::string App::strip_stats_json(bool can_edit) {
    std::string t = impl_->stats->to_json_text(impl_->epoch());
    if (!t.empty() && t.back() == '}') {
        t.pop_back();
        t += can_edit ? ",\"can_edit\":true}" : ",\"can_edit\":false}";
    }
    return t;
}

void App::strip_stats_reset() {
    impl_->stats->reset_since(impl_->epoch());
    note("wear log: \"since reset\" totals cleared from the page");
}

void App::strip_stats_install() {
    impl_->stats->reset_install(impl_->epoch());
    note("wear log: strip marked as mounted now (\"since install\" started)");
}

bool App::save_stats_if_due() { return impl_->stats->save_if_due(impl_->epoch()); }

std::string App::log_json() {
    cJSON* arr = cJSON_CreateArray();
    {
        std::lock_guard<std::mutex> lk(impl_->log_mu);
        for (const auto& l : impl_->log) {
            cJSON* o = cJSON_CreateObject();
            cJSON_AddNumberToObject(o, "t", std::round(l.t * 10) / 10);
            cJSON_AddStringToObject(o, "e", l.text.c_str());
            if (l.n > 1) {
                cJSON_AddNumberToObject(o, "n", l.n);
                cJSON_AddNumberToObject(o, "last", std::round(l.last * 10) / 10);
            }
            cJSON_AddItemToArray(arr, o);
        }
    }
    return print_and_delete(arr);
}

}  // namespace ambi_bottom
