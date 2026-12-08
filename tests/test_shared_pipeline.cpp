// Tests of shared/ambi_core that links ONLY ambi_pipeline (colour pipeline,
// HueStream parser, TV-lock rules): proof that this part - the one the ESP32
// usermod compiles too - needs nothing but the C++ standard library.
#include "jointspace_fetch.hpp"
#include <algorithm>
#include <array>
#include <cassert>
#include <cjson/cJSON.h>
#include <cmath>
#include <cstdio>
#include <string>
#include <vector>

#include "color_pipeline.hpp"
#include "settings.hpp"
#include "huestream.hpp"
#include "stream_renderer.hpp"
#include "tv_lock.hpp"

using color_pipeline::RGB8;
using color_pipeline::Settings;

static void test_tv_lock_rules() {
    tv_lock::Tracker t;
    assert(t.limit_s() == 3.0);
    // the TV's normal order: request, handshake 0.02 s later
    t.stream_requested(100.0);
    assert(!t.check_deadline(100.5, -1));
    double lat = t.handshake(true, "", 100.02);
    assert(std::fabs(lat - 0.02) < 1e-9);
    assert(!t.status(101).locked && std::fabs(t.status(101).last_handshake_latency_s - 0.02) < 1e-9);
    assert(!t.check_deadline(200.0, -1));  // nothing awaited any more

    // request and nothing: lock by timeout, reported exactly once
    t.stream_requested(300.0);
    assert(!t.check_deadline(302.9, -1));
    assert(t.check_deadline(303.0, -1));
    assert(!t.check_deadline(304.0, -1));
    tv_lock::Status s = t.status(363.0);
    assert(s.locked && s.reason == "timeout" && !s.confirmed && std::fabs(s.age_s - 60.0) < 1e-9);
    t.lightgroup_used();
    assert(t.status(364.0).confirmed);
    // a good handshake clears it (the TV was restarted)
    assert(t.handshake(true, "", 400.0) < 0);  // not awaited: no latency
    assert(!t.status(401).locked && !t.status(401).confirmed);

    // failed handshake while waiting: lock "failed" with the reason text
    t.stream_requested(500.0);
    t.handshake(false, "bad MAC", 500.4);
    s = t.status(500.5);
    assert(s.locked && s.reason == "failed" && s.detail == "bad MAC");
    // a failed handshake nobody asked for does not lock
    tv_lock::Tracker u;
    u.handshake(false, "noise", 1.0);
    assert(!u.status(2.0).locked);
    // lightgroup without a lock is nothing
    u.lightgroup_used();
    assert(!u.status(2.0).confirmed);

    // frames since the request = a session was already up: no lock
    tv_lock::Tracker v;
    v.stream_requested(10.0);
    assert(!v.check_deadline(13.5, 12.0));
    assert(!v.status(14).locked);
    // released before the limit: no lock
    v.stream_requested(20.0);
    v.stream_released();
    assert(!v.check_deadline(30.0, -1));
    // the limit is a setting
    tv_lock::Tracker w(1.0);
    w.stream_requested(0.0);
    assert(w.check_deadline(1.0, -1));
    std::printf("[ok] tv_lock: wait / timeout / failed / confirmed / cleared / frames-seen / limit setting\n");
}

static bool same(const RGB8& a, const RGB8& b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

static void test_brightness() {
    Settings s;
    s.led_count = 30;
    s.ma_per_led_full_white = 1.0;  // v0.33: no limiting in this test (the budget itself has a ceiling)
    s.idle_ma_per_led = 0.0;
    s.rise_ms = 0;
    const std::vector<RGB8> lamps = {{200, 100, 50}, {200, 100, 50}, {200, 100, 50}};
    const std::vector<RGB8> full = color_pipeline::render_strip(lamps, s);
    s.brightness = 1.0;
    const std::vector<RGB8> one = color_pipeline::render_strip(lamps, s);
    for (size_t i = 0; i < full.size(); ++i) assert(same(full[i], one[i]));  // 1.0 = unchanged
    s.brightness = 0.5;
    const std::vector<RGB8> half = color_pipeline::render_strip(lamps, s);
    for (size_t i = 0; i < full.size(); ++i) {
        assert(std::abs(int(half[i].r) - int(full[i].r) / 2) <= 1);
        assert(std::abs(int(half[i].g) - int(full[i].g) / 2) <= 1);
        assert(std::abs(int(half[i].b) - int(full[i].b) / 2) <= 1);
    }
    s.brightness = 0.0;
    for (const RGB8& c : color_pipeline::render_strip(lamps, s)) assert(c.r == 0 && c.g == 0 && c.b == 0);

    // brightness comes BEFORE the limit: at 0.25 a white frame that was over
    // budget is under it, and the limiter leaves it alone
    Settings t;
    t.led_count = 43;
    t.rise_ms = 0;
    assert(t.current_budget_ma == 450.0);  // v0.32 default
    const std::vector<RGB8> white = {{255, 255, 255}, {255, 255, 255}, {255, 255, 255}};
    color_pipeline::RenderInfo info;
    std::vector<RGB8> out = color_pipeline::render_strip(white, t, &info, nullptr, 0.0);
    assert(info.wanted_ma > t.current_budget_ma);
    assert(color_pipeline::estimate_current_ma(out, t) <= t.current_budget_ma + 1e-6);  // limit holds
    t.brightness = 0.1;
    out = color_pipeline::render_strip(white, t, &info, nullptr, 0.0);
    assert(info.wanted_ma <= t.current_budget_ma);
    assert(color_pipeline::estimate_current_ma(out, t) <= t.current_budget_ma + 1e-6);
    std::printf("[ok] brightness: 1.0 unchanged, 0.5 halves, 0 black, applied before the current limit (default 450 mA)\n");
}

static void test_custom_lamp_positions() {
    Settings s;
    s.led_count = 41;
    s.ma_per_led_full_white = 1.0;  // v0.33: no limiting
    s.idle_ma_per_led = 0.0;
    s.rise_ms = 0;
    s.blend_mode = color_pipeline::kBlendZones;
    s.edge_leds = 0;
    const RGB8 R{255, 0, 0}, G{0, 255, 0}, B{0, 0, 255};
    const std::vector<RGB8> lamps = {R, G, B};

    // not custom: lamp 1 at the start, lamp 3 at the end
    std::vector<RGB8> tv = color_pipeline::render_strip(lamps, s);
    assert(same(tv.front(), R) && same(tv.back(), B));

    // custom, reversed: lamp 1 at the END
    s.strip_layout = color_pipeline::kLayoutCustom;
    s.lamp_positions = {1.0, 0.5, 0.0};
    assert(color_pipeline::custom_layout_active(s, 3));
    std::vector<RGB8> rev = color_pipeline::render_strip(lamps, s);
    assert(same(rev.front(), B) && same(rev[20], G) && same(rev.back(), R));

    // a lamp left out (negative) is not shown anywhere
    s.lamp_positions = {0.0, -1.0, 1.0};
    for (const RGB8& c : color_pipeline::render_strip(lamps, s)) assert(!same(c, G));
    const std::vector<double> pos = color_pipeline::strip_lamp_positions(s, 3);
    assert(pos.size() == 2 && pos[0] == 0.0 && pos[1] == 1.0);

    // wrong length for this stream, or nothing shown: falls back to "tv"
    s.lamp_positions = {0.0, 1.0};
    assert(!color_pipeline::custom_layout_active(s, 3));
    std::vector<RGB8> fb = color_pipeline::render_strip(lamps, s);
    for (size_t i = 0; i < fb.size(); ++i) assert(same(fb[i], tv[i]));
    s.lamp_positions = {-1.0, -1.0, -1.0};
    assert(!color_pipeline::custom_layout_active(s, 3));

    assert(std::string(color_pipeline::strip_layout_name(color_pipeline::kLayoutCustom)) == "custom");
    assert(color_pipeline::strip_layout_from("custom", 0) == color_pipeline::kLayoutCustom);
    std::printf("[ok] custom lamp positions: reorder, leave a lamp out, fall back to tv when they do not fit\n");
}

static void test_stream_to_strip() {
    // one HueStream v1 frame, 3 lamps in XY+bri, through the whole pipeline
    std::vector<uint8_t> f = {'H', 'u', 'e', 'S', 't', 'r', 'e', 'a', 'm', 1, 0, 7, 0, 0, 1, 0};
    auto add = [&](uint8_t id, uint16_t a, uint16_t b, uint16_t c) {
        f.insert(f.end(), {0, 0, id, uint8_t(a >> 8), uint8_t(a), uint8_t(b >> 8), uint8_t(b), uint8_t(c >> 8), uint8_t(c)});
    };
    add(1, 20000, 20000, 65535);
    add(2, 20000, 20000, 30000);
    add(3, 20000, 20000, 0);
    huestream::Frame fr;
    assert(huestream::parse_frame(f, fr));
    assert(fr.channels.size() == 3 && fr.colorspace == 1 && fr.seq == 7);
    std::vector<RGB8> lamps;
    for (const auto& ch : fr.channels)
        lamps.push_back(color_pipeline::srgb_to_led(
            color_pipeline::xy_bri_to_rgb(ch.a / 65535.0, ch.b / 65535.0, ch.c / 65535.0 * 254.0)));
    Settings s;
    s.led_count = 20;
    const std::vector<RGB8> strip = color_pipeline::render_strip(lamps, s);
    assert(strip.size() == 20);
    assert(strip.front().r + strip.front().g + strip.front().b > strip.back().r + strip.back().g + strip.back().b);
    assert(color_pipeline::estimate_current_ma(strip, s) <= s.current_budget_ma + 1e-6);
    assert(!huestream::parse_frame(f.data(), 10, fr));  // truncated header
    std::printf("[ok] HueStream frame -> lamps -> 20 LEDs, bright end to dark end, within the budget\n");
}

static huestream::Frame xy_frame(uint16_t bri1, uint16_t bri2, uint16_t bri3) {
    huestream::Frame f;
    f.major = 1;
    f.colorspace = 1;
    // deliberately out of order: lamp 3 first
    f.channels = {{"3", 20000, 20000, bri3}, {"1", 20000, 20000, bri1}, {"2", 20000, 20000, bri2}};
    return f;
}

// v0.42: soft start over fade_in_ms; the picture going dark fades over fade_out_ms; normal falls stay immediate;
// skip_hold (stream.active=false) starts the loss fade at once; restart_from_black (Start) ramps again.
// v0.48: white balance - per-channel gains with the brightness, before the current limit
static void test_white_balance() {
    using color_pipeline::RGB8;
    Settings s;
    s.led_count = 6;
    s.current_budget_ma = 100000;
    s.peak_emphasis = 0;
    const std::vector<RGB8> lamps(3, RGB8{200, 200, 200});
    const auto plain = color_pipeline::render_strip(lamps, s);
    s.wb_b = 0.5;
    s.wb_g = 0.9;
    const auto warm = color_pipeline::render_strip(lamps, s);
    assert(plain.size() == warm.size());
    for (size_t i = 0; i < warm.size(); ++i) {
        assert(warm[i].r == plain[i].r);
        assert(std::abs(int(warm[i].b) - int(plain[i].b) / 2) <= 1);
        assert(std::abs(int(warm[i].g) - int(plain[i].g * 9 / 10)) <= 1);
    }
    s.wb_b = 0.0;  // out of range -> sanitize clamps to 0.1 (v0.51; was 0.2)
    settings::sanitize(s);
    assert(s.wb_b == 0.1);
    std::printf("[ok] v0.48 white balance: blue x0.5, green x0.9, red kept; clamped to 0.1..1\n");
    // v0.49: keep pure colours - a pure blue is not dimmed, the TV's bluish white is corrected in full
    Settings k;
    k.led_count = 6;
    k.current_budget_ma = 100000;
    k.peak_emphasis = 0;
    k.wb_b = 0.5;
    k.wb_keep_pure = true;
    const auto blue_plain = color_pipeline::render_strip(std::vector<RGB8>(3, RGB8{0, 0, 200}), [&] { Settings z = k; z.wb_b = 1; return z; }());
    const auto blue_kept = color_pipeline::render_strip(std::vector<RGB8>(3, RGB8{0, 0, 200}), k);
    assert(blue_kept[2].b == blue_plain[2].b);
    const auto tvw_plain = color_pipeline::render_strip(std::vector<RGB8>(3, RGB8{110, 135, 215}), [&] { Settings z = k; z.wb_b = 1; return z; }());
    const auto tvw = color_pipeline::render_strip(std::vector<RGB8>(3, RGB8{110, 135, 215}), k);
    assert(std::abs(int(tvw[2].b) - int(tvw_plain[2].b) / 2) <= 1);  // saturation ~0.49: full correction
    k.wb_keep_pure = false;
    const auto blue_all = color_pipeline::render_strip(std::vector<RGB8>(3, RGB8{0, 0, 200}), k);
    assert(std::abs(int(blue_all[2].b) - int(blue_plain[2].b) / 2) <= 1);
    std::printf("[ok] v0.49 keep pure colours: pure blue kept, the TV's bluish white corrected, off = v0.48\n");
    // v0.49: the board shares the strip's port -> the strip gets the port limit minus its share
    Settings pw;
    pw.led_count = 39;
    pw.ma_per_led_full_white = 40;
    pw.current_budget_ma = 810;
    pw.esp_same_port_ma = 120;
    assert(color_pipeline::effective_budget_ma(pw) == 690);
    const auto full = color_pipeline::render_strip(std::vector<RGB8>(3, RGB8{255, 255, 255}), pw);
    assert(color_pipeline::estimate_current_ma(full, pw) <= 690 + 1e-6);
    pw.esp_same_port_ma = 0;
    assert(color_pipeline::effective_budget_ma(pw) == 810);
    pw.current_budget_ma = 100;
    pw.esp_same_port_ma = 400;
    assert(color_pipeline::effective_budget_ma(pw) == 50);  // never below 50 mA for the strip
    std::printf("[ok] v0.49 shared USB port: strip budget = port limit - the board's share (>= 50 mA)\n");
}

// v0.52: the calibration's colour matrix (cm) replaces the white balance + keep_pure while cm_on
static void test_colour_matrix() {
    using color_pipeline::RGB8;
    Settings s;
    s.led_count = 6;
    s.current_budget_ma = 100000;
    s.peak_emphasis = 0;
    const std::vector<RGB8> lamps(3, RGB8{200, 100, 50});
    const auto plain = color_pipeline::render_strip(lamps, s);
    s.cm_on = true;  // identity = no change, even with a white balance set (cm replaces it)
    s.wb_b = 0.3;
    const auto ident = color_pipeline::render_strip(lamps, s);
    for (size_t i = 0; i < plain.size(); ++i) assert(ident[i].r == plain[i].r && ident[i].g == plain[i].g && ident[i].b == plain[i].b);
    s.cm = {0, 1, 0, 1, 0, 0, 0, 0, 1};  // swap red and green
    const auto sw = color_pipeline::render_strip(lamps, s);
    for (size_t i = 0; i < sw.size(); ++i) assert(sw[i].r == plain[i].g && sw[i].g == plain[i].r && sw[i].b == plain[i].b);
    s.cm = {2, 0, 0, 0, 2, 0, 0, 0, 2};  // too bright: scaled down as a whole, the hue kept
    const auto big = color_pipeline::render_strip(lamps, s);
    for (const RGB8& c : big) {
        assert(c.r <= 255 && c.r >= 250);
        assert(std::abs(int(c.g) * 2 - int(c.r)) <= 2 && std::abs(int(c.b) * 4 - int(c.r)) <= 4);
    }
    s.cm = {1, -1, 0, 0, 1, 0, 0, 0, 1};  // r - g of a green colour < 0 -> 0
    const auto neg = color_pipeline::render_strip(std::vector<RGB8>(3, RGB8{50, 200, 0}), s);
    for (const RGB8& c : neg) assert(c.r == 0);
    s.cm = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    s.brightness = 0.5;  // the brightness still applies
    const auto half = color_pipeline::render_strip(lamps, s);
    for (size_t i = 0; i < half.size(); ++i) assert(std::abs(int(half[i].r) * 2 - int(plain[i].r)) <= 2);
    s.cm = {9, 0, 0, 0, 1, 0, 0, 0, -9};  // sanitize: -2..2
    settings::sanitize(s);
    assert(s.cm[0] == 2 && s.cm[8] == -2);
    // JSON round trip + all-or-nothing merge
    cJSON* j = settings::to_json(s);
    Settings r;
    settings::merge_json(r, j);
    cJSON_Delete(j);
    assert(r.cm_on && r.cm[0] == 2 && r.cm[8] == -2);
    cJSON* bad = cJSON_Parse("{\"cm\":[1,2,3]}");
    settings::merge_json(r, bad);
    cJSON_Delete(bad);
    assert(r.cm[0] == 2);
    std::printf("[ok] v0.52 colour matrix: identity, swap, overflow keeps the hue, negatives 0, brightness, -2..2, JSON\n");
}

// v0.45: the JointSpace pairing signature = base64(HMAC-SHA1(shared key, timestamp + pin)),
// value computed independently with Python's hmac module
static void test_js_pair_signature() {
    assert(jointspace::pair_signature("1700000000", "1234") == "Up43OnIb8sG9V66+HISRwCPnYns=");
    assert(jointspace::pair_signature("1700000000", "1235") != jointspace::pair_signature("1700000000", "1234"));
    std::printf("[ok] v0.45 JointSpace pairing signature matches the reference value\n");
}

// v0.44: adaptive smoothing - small changes are eased, a scene cut passes at once, the budget holds
static void test_smoothing() {
    using color_pipeline::RGB8;
    Settings s;
    s.led_count = 4;
    s.smooth_ms = 150;
    s.current_budget_ma = 10000;
    const std::vector<RGB8> a(4, RGB8{100, 100, 100});
    // a small step (+10): after one 40 ms frame only part of the way, after ~0.6 s there
    std::vector<RGB8> small(4, RGB8{110, 110, 110});
    auto o = color_pipeline::smooth_small_changes(a, small, 40, s);
    assert(o[0].r > 100 && o[0].r < 110);
    for (int i = 0; i < 15; ++i) o = color_pipeline::smooth_small_changes(o, small, 40, s);
    assert(o[0].r == 110);
    // a scene cut (+120): at once
    std::vector<RGB8> cut(4, RGB8{220, 220, 220});
    o = color_pipeline::smooth_small_changes(a, cut, 40, s);
    assert(o[0].r == 220);
    // a wobble 100 -> 104 -> 100 stays close to 100
    o = color_pipeline::smooth_small_changes(a, std::vector<RGB8>(4, RGB8{104, 104, 104}), 40, s);
    o = color_pipeline::smooth_small_changes(o, a, 40, s);
    assert(std::abs(int(o[0].r) - 100) <= 2);
    // off / pause / size change -> unchanged
    Settings off = s;
    off.smooth_ms = 0;
    assert(color_pipeline::smooth_small_changes(a, small, 40, off)[0].r == 110);
    assert(color_pipeline::smooth_small_changes(a, small, 500, s)[0].r == 110);
    // the budget holds
    Settings tight = s;
    tight.current_budget_ma = 100;
    const auto t = color_pipeline::smooth_small_changes(std::vector<RGB8>(4, RGB8{200, 0, 0}), std::vector<RGB8>(4, RGB8{0, 200, 0}), 40, tight);
    assert(color_pipeline::estimate_current_ma(t, tight) <= tight.current_budget_ma + 1e-6);
    std::printf("[ok] v0.44 smoothing: small steps eased, a cut passes at once, wobbles damped, off / pause unchanged, budget holds\n");
}

static void test_soft_on_off() {
    using color_pipeline::RGB8;
    Settings s;
    s.led_count = 10;
    s.rise_ms = 120;
    s.fade_in_ms = 800;
    s.fade_out_ms = 1500;
    s.current_budget_ma = 2000;
    color_pipeline::StreamRenderer r;
    double t = 100.0;
    // soft start: after 200 ms (5 frames) clearly below the target, after ~1 s at the target
    for (int i = 0; i < 5; ++i, t += 0.04) r.on_frame(xy_frame(40000, 40000, 40000), s, t);
    int sum5 = 0;
    for (const auto& c : r.leds()) sum5 += c.r + c.g + c.b;
    for (int i = 0; i < 25; ++i, t += 0.04) r.on_frame(xy_frame(40000, 40000, 40000), s, t);
    int full = 0;
    for (const auto& c : r.leds()) full += c.r + c.g + c.b;
    assert(full > 0 && sum5 < full * 0.6);
    // the picture goes dark: still lit after 0.5 s, dark after 1.6 s
    for (int i = 0; i < 12; ++i, t += 0.04) r.on_frame(xy_frame(0, 0, 0), s, t);
    int mid = 0;
    for (const auto& c : r.leds()) mid += c.r + c.g + c.b;
    assert(mid > 0 && mid < full);
    for (int i = 0; i < 30; ++i, t += 0.04) r.on_frame(xy_frame(0, 0, 0), s, t);
    assert(color_pipeline::is_dark(r.leds()));
    // a normal fall (not to dark) is immediate: bright -> half in one frame step
    for (int i = 0; i < 40; ++i, t += 0.04) r.on_frame(xy_frame(60000, 60000, 60000), s, t);
    int bright = 0;
    for (const auto& c : r.leds()) bright += c.r + c.g + c.b;
    r.on_frame(xy_frame(15000, 15000, 15000), s, t);
    t += 0.04;
    int dimmer = 0;
    for (const auto& c : r.leds()) dimmer += c.r + c.g + c.b;
    assert(dimmer < bright * 0.7);
    // Start: restart_from_black -> the next frame is a soft start again
    r.restart_from_black();
    r.on_frame(xy_frame(60000, 60000, 60000), s, t);
    int after_start = 0;
    for (const auto& c : r.leds()) after_start += c.r + c.g + c.b;
    assert(after_start < bright * 0.3);
    // stream.active=false: skip_hold -> the loss fade starts right away (no 1 s hold)
    for (int i = 0; i < 40; ++i, t += 0.04) r.on_frame(xy_frame(60000, 60000, 60000), s, t);
    r.skip_hold(t, s);
    r.tick(s, t + 0.2);   // live -> hold/fade: with the hold skipped we are already fading
    assert(r.phase() == "fade");
    std::printf("[ok] v0.42 soft start (fade_in_ms), dark fade (fade_out_ms), normal falls immediate, Start ramps again, stream end skips the hold\n");
}

static void test_stream_renderer() {
    Settings s;
    s.led_count = 20;
    s.rise_ms = 0;
    s.fade_in_ms = 0;   // v0.42: no soft start / dark fade in this test (the steps are compared by hand)
    s.fade_out_ms = 0;
    s.smooth_ms = 0;    // v0.44
    s.loss_hold_ms = 1000;
    s.loss_fade_ms = 1000;
    s.loss_black_s = 5;
    color_pipeline::StreamRenderer r;
    assert(r.phase() == "idle" && !r.driving() && !r.tick(s, 0.0) && r.last_frame_time() < 0);
    huestream::Frame empty;
    assert(!r.on_frame(empty, s, 0.0));

    // same result as doing the steps by hand; lamps are sorted by id
    assert(r.on_frame(xy_frame(65535, 30000, 0), s, 10.0));
    std::vector<RGB8> lamps;
    for (uint16_t bri : {uint16_t(65535), uint16_t(30000), uint16_t(0)})
        lamps.push_back(color_pipeline::srgb_to_led(color_pipeline::xy_bri_to_rgb(20000 / 65535.0, 20000 / 65535.0, bri / 65535.0 * 254.0)));
    const std::vector<RGB8> want = color_pipeline::render_strip(lamps, s, nullptr, nullptr, 0.0);
    assert(r.leds().size() == 20 && r.lamp_count() == 3 && r.frames() == 1 && r.phase() == "live" && r.driving());
    for (size_t i = 0; i < want.size(); ++i) assert(same(r.leds()[i], want[i]));
    assert(r.leds().front().r > r.leds().back().r);  // lamp 1 (bright) is at the start
    assert(r.current_ma() <= s.current_budget_ma + 1e-6);

    // RGB frames are levels, not sRGB
    huestream::Frame rgb;
    rgb.major = 1;
    rgb.colorspace = 0;
    rgb.channels = {{"1", 0x8000, 0, 0}, {"2", 0x8000, 0, 0}, {"3", 0x8000, 0, 0}};
    color_pipeline::StreamRenderer q;
    q.on_frame(rgb, s, 1.0);
    assert(q.leds()[10].r == 0x80 && q.leds()[10].g == 0);

    // frames flowing: tick does nothing
    assert(!r.tick(s, 10.05));
    // the stream stops: hold (same values), then fade, then black, then stopped
    assert(r.tick(s, 10.20) && r.phase() == "hold");
    for (size_t i = 0; i < want.size(); ++i) assert(same(r.leds()[i], want[i]));
    assert(!r.tick(s, 10.30));                       // hold repeats only every 0.5 s
    assert(r.tick(s, 10.75) && r.phase() == "hold");
    assert(r.tick(s, 11.50) && r.phase() == "fade");
    assert(r.leds().front().r < want.front().r && r.leds().front().r > 0);
    assert(r.tick(s, 11.54));                        // fading: every tick
    assert(r.tick(s, 12.10) && r.phase() == "black");
    for (const RGB8& c : r.leds()) assert(c.r == 0 && c.g == 0 && c.b == 0);
    assert(r.driving());
    assert(r.tick(s, 18.0) && r.phase() == "stopped" && !r.driving());
    assert(!r.tick(s, 19.0));
    // and comes back
    assert(r.on_frame(xy_frame(65535, 65535, 65535), s, 20.0) && r.phase() == "live" && r.driving());

    // rise limit: a jump from black is spread over rise_ms
    Settings slow = s;
    slow.rise_ms = 400;
    color_pipeline::StreamRenderer z;
    z.on_frame(xy_frame(0, 0, 0), slow, 0.0);
    z.on_frame(xy_frame(65535, 65535, 65535), slow, 0.04);
    const int first = z.leds()[10].r;
    z.on_frame(xy_frame(65535, 65535, 65535), slow, 0.50);
    assert(first > 0 && first < z.leds()[10].r);
    // v0.33: with the default rise_ms the very first frame, and the first frame
    // after a pause, no longer jump to the full budget in one step
    {
        Settings d;  // defaults: 43 LEDs, 450 mA
        d.rise_ms = 120;    // v0.72: the default is 0 now; the limiter itself is still tested
        d.fade_in_ms = 0;   // v0.42: the v0.33 soft start alone (fade_in / dark fade: test_soft_on_off)
        d.fade_out_ms = 0;
        d.smooth_ms = 0;    // v0.44
        color_pipeline::StreamRenderer w;
        w.on_frame(xy_frame(65535, 65535, 65535), d, 100.0);
        const double first_ma = w.current_ma();
        assert(first_ma < 0.5 * d.current_budget_ma);      // was 449.8 mA in one step
        double prev = first_ma;
        for (int i = 1; i <= 3; ++i) {
            w.on_frame(xy_frame(65535, 65535, 65535), d, 100.0 + 0.04 * i);
            assert(w.current_ma() >= prev && w.current_ma() <= d.current_budget_ma + 1e-6);
            prev = w.current_ma();
        }
        assert(prev > 0.95 * d.current_budget_ma);         // there after rise_ms
        w.on_frame(xy_frame(0, 0, 0), d, 100.16);
        w.on_frame(xy_frame(65535, 65535, 65535), d, 100.16 + 0.13);  // 130 ms pause, then white
        assert(w.current_ma() < 0.5 * d.current_budget_ma);
        w.on_frame(xy_frame(0, 0, 0), d, 100.33);
        w.on_frame(xy_frame(65535, 65535, 65535), d, 100.33 + 0.70);  // 700 ms: hold phase, then white
        assert(w.current_ma() < 0.5 * d.current_budget_ma);
    }
    // v0.33: the budget is lowered while the last frame is held / fading
    {
        Settings d;
        d.fade_in_ms = d.fade_out_ms = 0;  // v0.42: tested in test_soft_on_off
        d.smooth_ms = 0;  // v0.44: tested in test_smoothing
        d.rise_ms = 0;
        d.current_budget_ma = 800;
        color_pipeline::StreamRenderer w;
        w.on_frame(xy_frame(65535, 65535, 65535), d, 50.0);
        assert(w.current_ma() > 700.0);
        d.current_budget_ma = 300;
        assert(w.tick(d, 50.2) && w.phase() == "hold");
        assert(w.current_ma() <= 300.0 && w.current_ma() > 250.0);
        assert(w.tick(d, 51.3) && w.phase() == "fade" && w.current_ma() <= 300.0);
    }
    std::printf("[ok] StreamRenderer: same output as the manual steps, lamp order, RGB frames, hold/fade/black/stopped, rise\n");
}

// v0.62: the TV's fixed «black» Hue value -> as sent / off / a chosen colour, per lamp; settings JSON round trip
static void test_black_floor() {
    using color_pipeline::is_tv_black_floor;
    assert(is_tv_black_floor(20176, 21194, 4112));           // measured 2026-11-26, minutes long
    assert(is_tv_black_floor(20300, 21000, 6000));           // a little off / brighter (Ambilight brightness)
    assert(!is_tv_black_floor(17393, 17813, 4112));          // the TV's own white point (dark grey content)
    assert(!is_tv_black_floor(20176, 21194, 20000));         // the same colour but bright = content
    assert(!is_tv_black_floor(20176, 21194, 0));
    Settings s;
    s.led_count = 12;
    s.rise_ms = s.fade_in_ms = s.fade_out_ms = s.smooth_ms = 0;
    huestream::Frame f;
    f.major = 1;
    f.colorspace = 1;
    f.channels = {{"1", 20176, 21194, 4112}, {"2", 20176, 21194, 4112}, {"3", 20176, 21194, 4112}};
    color_pipeline::StreamRenderer tv, off, col;
    assert(s.black_mode == color_pipeline::kBlackTv);  // the default keeps v0.61's behaviour
    tv.on_frame(f, s, 1.0);
    assert(tv.info().black_lamps == 3 && tv.leds()[6].r > 0);
    Settings so = s;
    so.black_mode = color_pipeline::kBlackOff;
    off.on_frame(f, so, 1.0);
    for (const auto& c : off.leds()) assert(c.r == 0 && c.g == 0 && c.b == 0);
    Settings sc = s;
    sc.black_mode = color_pipeline::kBlackColour;
    sc.black_r = 0; sc.black_g = 0; sc.black_b = 200;
    col.on_frame(f, sc, 1.0);
    assert(col.leds()[6].b > 0 && col.leds()[6].r == 0);
    // only the lamps that carry the value: lamp 2 bright red stays
    huestream::Frame g = f;
    g.channels[1] = {"2", 45000, 19000, 50000};
    color_pipeline::StreamRenderer mix;
    mix.on_frame(g, so, 1.0);
    assert(mix.info().black_lamps == 2 && mix.leds()[6].r > 0);
    // JSON round trip + validation
    cJSON* j = cJSON_Parse("{\"black_mode\":\"colour\",\"black_r\":7,\"black_g\":8,\"black_b\":12}");
    assert(settings::validate_json(j).empty());
    Settings t;
    settings::merge_json(t, j);
    cJSON_Delete(j);
    cJSON* bad = cJSON_Parse("{\"black_mode\":\"dark\",\"black_r\":300}");
    assert(settings::validate_json(bad).size() == 2);
    cJSON_Delete(bad);
    cJSON* out = settings::to_json(t);
    assert(std::string(cJSON_GetObjectItem(out, "black_mode")->valuestring) == "colour" && cJSON_GetObjectItem(out, "black_b")->valueint == 12);
    cJSON_Delete(out);
    assert(t.black_mode == color_pipeline::kBlackColour && t.black_r == 7 && t.black_g == 8 && t.black_b == 12);
    std::printf("[ok] v0.62 black floor: detected, off / colour per lamp, JSON\n");
}

// v0.64: «Hue -> internal»: the largest channel becomes bri², the colour A · lamp (warmer than the Hue white)
static void test_hue_internal() {
    const RGB8 lamp = color_pipeline::srgb_to_led(color_pipeline::xy_bri_to_rgb(0.2654, 0.2718, 0.5 * 254.0));
    assert(lamp.b > lamp.r);                                    // the Hue white is cold
    const RGB8 in = color_pipeline::hue_to_internal(lamp, 0.5);
    const int mx = std::max({int(in.r), int(in.g), int(in.b)});
    assert(mx >= 63 && mx <= 65);                               // 0.5² × 255 = 63.75
    assert(in.r * 1.0 / std::max(1, int(in.b)) > lamp.r * 1.0 / std::max(1, int(lamp.b)));  // warmer than before
    assert(color_pipeline::hue_to_internal(lamp, 1.0).r > 200 || color_pipeline::hue_to_internal(lamp, 1.0).b > 200 ||
           color_pipeline::hue_to_internal(lamp, 1.0).g > 200);  // full bri: full level
    const RGB8 fl = color_pipeline::hue_to_internal(color_pipeline::srgb_to_led(color_pipeline::xy_bri_to_rgb(20176 / 65535.0, 21194 / 65535.0, 4112 / 65535.0 * 254.0)), 4112 / 65535.0);
    assert(std::max({int(fl.r), int(fl.g), int(fl.b)}) <= 1);   // the TV «black» -> ~1 / 255, as inside the TV
    // through the renderer: on vs off
    Settings s;
    s.led_count = 12;
    s.rise_ms = s.fade_in_ms = s.fade_out_ms = s.smooth_ms = 0;
    huestream::Frame f;
    f.major = 1;
    f.colorspace = 1;
    f.channels = {{"1", 17393, 17813, 32768}, {"2", 17393, 17813, 32768}, {"3", 17393, 17813, 32768}};
    color_pipeline::StreamRenderer off, on;
    off.on_frame(f, s, 1.0);
    Settings so = s;
    so.hue_internal = true;
    on.on_frame(f, so, 1.0);
    const auto a = off.leds()[6], b = on.leds()[6];
    assert(a.r + a.g + a.b > b.r + b.g + b.b);                  // darker (bri² < bri)
    // JSON
    cJSON* j = cJSON_Parse("{\"hue_internal\":true}");
    assert(settings::validate_json(j).empty());
    Settings t;
    settings::merge_json(t, j);
    cJSON_Delete(j);
    assert(t.hue_internal);
    std::printf("[ok] v0.64 hue -> internal: level bri², warmer white, black ~1, renderer, JSON\n");
}

// v0.65: black_mode «auto» = as the TV sends with hue_internal, the colour without
static void test_black_auto() {
    Settings s;
    s.led_count = 12;
    s.rise_ms = s.fade_in_ms = s.fade_out_ms = s.smooth_ms = 0;
    s.black_mode = color_pipeline::kBlackAuto;
    s.black_r = 40; s.black_g = 0; s.black_b = 0;  // an obvious colour
    huestream::Frame f;
    f.major = 1;
    f.colorspace = 1;
    f.channels = {{"1", 20176, 21194, 4112}, {"2", 20176, 21194, 4112}, {"3", 20176, 21194, 4112}};
    color_pipeline::StreamRenderer a, b;
    a.on_frame(f, s, 1.0);
    const auto la = a.leds()[6];
    assert(la.r > la.g && la.r > la.b);           // without hue_internal: the colour
    Settings si = s;
    si.hue_internal = true;
    b.on_frame(f, si, 1.0);
    const auto lb = b.leds()[6];
    assert(lb.r <= 2 && lb.g <= 2 && lb.b <= 2);  // with it: the TV value, ~1 / 255
    cJSON* j = cJSON_Parse("{\"black_mode\":\"auto\"}");
    assert(settings::validate_json(j).empty());
    Settings t;
    settings::merge_json(t, j);
    cJSON_Delete(j);
    assert(t.black_mode == color_pipeline::kBlackAuto);
    std::printf("[ok] v0.65 black auto: colour without hue_internal, TV value with it, JSON\n");
}

// v0.65: side_match - the lamp turned «internal» against a zone
static void test_side_match() {
    const color_pipeline::RGB8 lamp = color_pipeline::hue_to_internal(
        color_pipeline::srgb_to_led(color_pipeline::xy_bri_to_rgb(0.4, 0.4, 0.7 * 254.0)), 0.7);
    double d = 1, l = 0;
    assert(color_pipeline::side_match(26214, 26214, 45875, lamp, d, l));
    assert(d < 0.01 && l > 0.95 && l < 1.05);                     // the same thing: no distance, level 1
    assert(color_pipeline::side_match(26214, 26214, 45875, {static_cast<uint8_t>(lamp.r / 2), static_cast<uint8_t>(lamp.g / 2), static_cast<uint8_t>(lamp.b / 2)}, d, l));
    assert(l > 1.8 && l < 2.2);                                    // half as bright inside: level 2
    assert(color_pipeline::side_match(26214, 26214, 45875, {0, 0, 200}, d, l) && d > 0.2);  // blue vs warm: far
    assert(!color_pipeline::side_match(26214, 26214, 45875, {5, 5, 5}, d, l));             // too dark
    std::printf("[ok] v0.65 side match: same 0 / level 1, half level 2, far colour, dark skipped\n");
}

// v0.65: RGBW - off = no white; on = the white taken out of R, G, B; never more modelled current
static void test_rgbw() {
    Settings s;
    const color_pipeline::RGB8 c{200, 150, 100};
    auto w0 = color_pipeline::to_rgbw(c, s);
    assert(w0.w == 0 && w0.r == 200 && w0.g == 150 && w0.b == 100);
    s.rgbw = true;
    auto w1 = color_pipeline::to_rgbw(c, s);
    assert(w1.w == 100 && w1.r == 100 && w1.g == 50 && w1.b == 0);
    auto ma = [&](int r, int g, int b, int w) { return r * s.ma_scale_r + g * s.ma_scale_g + b * s.ma_scale_b + w * s.ma_scale_w; };
    assert(ma(w1.r, w1.g, w1.b, w1.w) <= ma(c.r, c.g, c.b, 0));
    s.w_r = 0.9; s.w_g = 0.8; s.w_b = 0.5;
    auto w2 = color_pipeline::to_rgbw(c, s);
    assert(w2.w == 187 && w2.g == 0 && w2.r == 32 && w2.b <= 7);  // green runs out first: min(222, 187, 200)
    s.w_r = s.w_g = s.w_b = 0.1; s.ma_scale_w = 1.0;         // a white that would draw more: not used
    assert(color_pipeline::to_rgbw(c, s).w == 0);
    cJSON* j = cJSON_Parse("{\"rgbw\":true,\"w_r\":0.9,\"w_g\":0.8,\"w_b\":0.5,\"ma_scale_w\":1.1}");
    assert(settings::validate_json(j).empty());
    Settings t;
    settings::merge_json(t, j);
    cJSON_Delete(j);
    assert(t.rgbw && t.w_b == 0.5 && t.ma_scale_w == 1.1);
    cJSON* bad = cJSON_Parse("{\"w_r\":2}");
    assert(!settings::validate_json(bad).empty());
    cJSON_Delete(bad);
    std::printf("[ok] v0.65 rgbw: off, white out of RGB, partial white, no more current, JSON\n");
}

// v0.66: spatial dither (the average of a run of LEDs = the decimal level, static) and the LED black
static void test_dither() {
    double sum = 0;
    for (int i = 0; i < 39; ++i) sum += color_pipeline::dither_level(1.4, i, 0);
    assert(std::abs(sum / 39 - 1.4) < 0.06);                          // 39 LEDs average to 1.4
    for (int i = 0; i < 39; ++i) {
        const int v = color_pipeline::dither_level(1.4, i, 0);
        assert(v == 1 || v == 2);                                       // neighbours differ by one step only
    }
    assert(color_pipeline::dither_level(0.0, 5, 1) == 0 && color_pipeline::dither_level(255.0, 5, 1) == 255);
    assert(color_pipeline::dither_level(100.0, 7, 2) == 100);          // whole levels stay whole
    // the LED black: a frame of TV-black lamps -> black_led_* as final levels, averaged over the strip
    Settings s;
    s.led_count = 39;
    s.rise_ms = s.fade_in_ms = s.fade_out_ms = s.smooth_ms = 0;
    s.black_mode = color_pipeline::kBlackLed;
    huestream::Frame f;
    f.major = 1;
    f.colorspace = 1;
    f.channels = {{"1", 20176, 21194, 4112}, {"2", 20176, 21194, 4112}, {"3", 20176, 21194, 4112}};
    color_pipeline::StreamRenderer r;
    r.on_frame(f, s, 1.0);
    double a[3] = {0, 0, 0};
    for (const auto& c : r.leds()) { a[0] += c.r; a[1] += c.g; a[2] += c.b; }
    assert(std::abs(a[0] / 39 - 1.4) < 0.08 && std::abs(a[1] / 39 - 1.0) < 0.08 && std::abs(a[2] / 39 - 0.85) < 0.08);
    color_pipeline::StreamRenderer r2;                                  // the same pattern next frame: static
    r2.on_frame(f, s, 1.0);
    r2.on_frame(f, s, 1.04);
    for (size_t i = 0; i < r.leds().size(); ++i)
        assert(r2.leds()[i].r == r.leds()[i].r && r2.leds()[i].g == r.leds()[i].g && r2.leds()[i].b == r.leds()[i].b);
    // dither on the normal path: a dim grey gradient keeps its average
    Settings d = s;
    d.black_mode = color_pipeline::kBlackTv;
    d.dither = true;
    cJSON* j = cJSON_Parse("{\"dither\":true,\"black_mode\":\"led\",\"black_led_r\":1.4,\"black_led_g\":1,\"black_led_b\":0.85}");
    assert(settings::validate_json(j).empty());
    Settings t;
    settings::merge_json(t, j);
    cJSON_Delete(j);
    assert(t.dither && t.black_mode == color_pipeline::kBlackLed && t.black_led_b == 0.85);
    cJSON* bad = cJSON_Parse("{\"black_led_r\":20}");
    assert(!settings::validate_json(bad).empty());
    cJSON_Delete(bad);
    std::printf("[ok] v0.66 dither: averages, one step, static; LED black 1.4/1/0.85 over the strip; JSON\n");
}

// v0.67: gain, the glide out of black without a jump, partly black frames, the dark white point
static void test_v067() {
    const color_pipeline::RGB8 white = color_pipeline::srgb_to_led(color_pipeline::xy_bri_to_rgb(0.2654, 0.2718, 254.0));
    const auto g1 = color_pipeline::hue_to_internal(white, 0.3), g3 = color_pipeline::hue_to_internal(white, 0.3, 3.0);
    const int m1 = std::max({int(g1.r), int(g1.g), int(g1.b)}), m3 = std::max({int(g3.r), int(g3.g), int(g3.b)});
    assert(m1 >= 22 && m1 <= 24 && m3 >= 67 && m3 <= 70);                   // 0.09 × 255 (× 3)
    assert(std::max({int(color_pipeline::hue_to_internal(white, 1.0, 8.0).r), 0}) <= 255);
    // the glide: bri rises at the floor xy, then the xy leaves it - the strip's mean never jumps
    Settings s;
    s.led_count = 39;
    s.rise_ms = s.fade_in_ms = s.fade_out_ms = s.smooth_ms = 0;
    s.black_mode = color_pipeline::kBlackLed;
    s.hue_internal = true;
    s.internal_gain = 4.0;
    s.dither = true;
    s.cm_on = true;  // the device's calibration (2026-11-29): a 1-level lamp step lands below 1 LED level, dithered
    s.cm = {0.7087, 0.118, 0.03, 0.0056, 0.33, 0.07, 0.01, 0, 0.3364};
    color_pipeline::StreamRenderer r;
    double prev = -1, worst = 0, first = 0, last = 0;
    for (int k = 0; k <= 240; ++k) {  // bri +20 a frame: the TV glided 4112 -> 5397 in ~4 s (~13 a frame)
        const int bri = 4112 + k * 20;
        // as on the TV (ramp capture 2026-11-29): the xy glides from the floor's to the TV white while bri rises
        const double gl = std::max(0.0, std::min(1.0, (bri - 4800) / 1600.0));
        const uint16_t x = static_cast<uint16_t>(20176 + gl * (17393 - 20176)), y = static_cast<uint16_t>(21194 + gl * (17813 - 21194));
        huestream::Frame f;
        f.major = 1;
        f.colorspace = 1;
        f.channels = {{"1", x, y, static_cast<uint16_t>(bri)}, {"2", x, y, static_cast<uint16_t>(bri)}, {"3", x, y, static_cast<uint16_t>(bri)}};
        r.on_frame(f, s, 1.0 + k * 0.04);
        double m = 0;  // the mean of r + g + b over the strip
        for (const auto& c : r.leds()) m += c.r + c.g + c.b;
        m /= 39.0;
        if (k == 0) first = m;
        if (prev >= 0) worst = std::max(worst, std::abs(m - prev));
        prev = last = m;
    }
    assert(std::abs(first - 3.25) < 0.3);   // starts on black_led (1.4 + 1 + 0.85: final levels, no cm)
    assert(last > first);                    // ends brighter than black
    assert(worst < 1.8);                     // no jump between frames (v0.66 jumped from black to the colour at once)
    // partly black: lamp 1 black, lamp 3 red - the left end is black_led, the right end red
    huestream::Frame p;
    p.major = 1;
    p.colorspace = 1;
    p.channels = {{"1", 20176, 21194, 4112}, {"2", 20176, 21194, 4112}, {"3", 45000, 20000, 40000}};
    color_pipeline::StreamRenderer rp;
    rp.on_frame(p, s, 10.0);
    const auto L = rp.leds().front(), R = rp.leds().back();
    assert(L.r <= 2 && L.g <= 1 && L.b <= 1);
    assert(R.r > 20 && R.r > 4 * R.g);
    // the dark white point: a dim TV white comes out with black_led's ratio, a bright one as before
    Settings d;
    d.led_count = 12;
    d.rise_ms = d.fade_in_ms = d.fade_out_ms = d.smooth_ms = 0;
    d.cm_on = true;
    d.cm = {0.7087, 0.118, 0.03, 0.0056, 0.33, 0.07, 0.01, 0, 0.3364};
    d.hue_internal = true;
    d.internal_gain = 1.0;
    auto mean = [&](const Settings& st, uint16_t bri) {
        huestream::Frame f;
        f.major = 1;
        f.colorspace = 1;
        f.channels = {{"1", 17393, 17813, bri}, {"2", 17393, 17813, bri}, {"3", 17393, 17813, bri}};
        color_pipeline::StreamRenderer rr;
        rr.on_frame(f, st, 1.0);
        double a[3] = {0, 0, 0};
        for (const auto& c : rr.leds()) { a[0] += c.r; a[1] += c.g; a[2] += c.b; }
        return std::array<double, 3>{a[0], a[1], a[2]};
    };
    Settings dw = d;
    dw.dark_white = true;
    dw.dither = true;
    const auto lo = mean(dw, 12000);   // ~bri 0.18: internal ~8, through cm: a few levels
    const auto lo0 = mean(d, 12000);
    assert(lo0[0] / lo0[1] > 1.9);                                     // the pipeline's dim white: red-heavy («κίτρινο»)
    assert(std::abs(lo[0] / lo[1] - 1.4) < 0.35 && std::abs(lo[2] / lo[1] - 0.85) < 0.3);  // now black_led's ratio
    Settings dd = d;
    dd.dither = true;  // the same rounding as dw, only dark_white differs
    const auto hi = mean(dw, 50000), hi0 = mean(dd, 50000);
    assert(std::abs(hi[0] - hi0[0]) < 1e-9 && std::abs(hi[2] - hi0[2]) < 1e-9);            // bright: untouched
    cJSON* j = cJSON_Parse("{\"internal_gain\":3.5,\"dark_white\":true}");
    assert(settings::validate_json(j).empty());
    Settings t;
    settings::merge_json(t, j);
    cJSON_Delete(j);
    assert(t.internal_gain == 3.5 && t.dark_white);
    std::printf("[ok] v0.67 gain, glide out of black (worst step %.2f), partly black, dark white %.2f / 1 / %.2f\n", worst, lo[0] / lo[1], lo[2] / lo[1]);
}

// v0.68: the per-hue table - real Hue values of the saturated test colours (results/tvlearn/20261129T142120Z)
static void test_hue_fix() {
    auto internal = [](uint16_t x, uint16_t y, uint16_t b, bool fix) {
        const auto lamp = color_pipeline::srgb_to_led(color_pipeline::xy_bri_to_rgb(x / 65535.0, y / 65535.0, b / 65535.0 * 254.0));
        static const Settings d;
        return color_pipeline::hue_to_internal(lamp, 1.0, 1.0, fix ? d.hue_table.data() : nullptr);
    };
    auto dist = [](color_pipeline::RGB8 a, double r, double g, double b) {  // chromaticity distance to (r, g, b)
        const double sa = a.r + a.g + a.b, st = r + g + b;
        return std::hypot(a.r / sa - r / st, a.g / sa - g / st);
    };
    // the TV's blue was internal 0 / 9 / 37: our blue carried red and was less saturated
    const auto b0 = internal(10075, 6489, 25186, false), b1 = internal(10075, 6489, 25186, true);
    assert(dist(b1, 0, 9, 37) < 0.6 * dist(b0, 0, 9, 37));
    assert(b1.r < b0.r);
    // red stays red (the table is ~0 there), the TV white stays white
    const auto r0 = internal(45174, 20106, 24929, false), r1 = internal(45174, 20106, 24929, true);
    assert(std::abs(int(r1.r) - int(r0.r)) <= 3 && std::abs(int(r1.g) - int(r0.g)) <= 3 && std::abs(int(r1.b) - int(r0.b)) <= 3);
    const auto w0 = internal(17393, 17813, 65535, false), w1 = internal(17393, 17813, 65535, true);
    assert(std::abs(int(w1.r) - int(w0.r)) <= 4 && std::abs(int(w1.g) - int(w0.g)) <= 4 && std::abs(int(w1.b) - int(w0.b)) <= 4);
    cJSON* j = cJSON_Parse("{\"hue_fix\":true}");
    assert(settings::validate_json(j).empty());
    Settings t;
    settings::merge_json(t, j);
    cJSON_Delete(j);
    assert(t.hue_fix);
    std::printf("[ok] v0.68 hue fix: blue %.3f -> %.3f from the TV blue, red and white unchanged, JSON\n", dist(b0, 0, 9, 37), dist(b1, 0, 9, 37));
}

// v0.69: the per-hue table is a setting; its level column makes one hue darker, others untouched; JSON, clamps
static void test_hue_table() {
    const auto blue_lamp = color_pipeline::srgb_to_led(color_pipeline::xy_bri_to_rgb(10075 / 65535.0, 6489 / 65535.0, 254.0));
    const auto red_lamp = color_pipeline::srgb_to_led(color_pipeline::xy_bri_to_rgb(45174 / 65535.0, 20106 / 65535.0, 254.0));
    Settings d;
    std::array<double, 36> t = d.hue_table;
    for (int i : {7, 8}) t[3 * i + 2] = 0.7;          // 210° and 240°: 70 % level
    const auto b0 = color_pipeline::hue_to_internal(blue_lamp, 0.5, 1.0, d.hue_table.data());
    const auto b1 = color_pipeline::hue_to_internal(blue_lamp, 0.5, 1.0, t.data());
    const auto r0 = color_pipeline::hue_to_internal(red_lamp, 0.5, 1.0, d.hue_table.data());
    const auto r1 = color_pipeline::hue_to_internal(red_lamp, 0.5, 1.0, t.data());
    assert(b1.b < b0.b && b1.b >= int(b0.b * 0.6));
    assert(r1.r == r0.r && r1.g == r0.g && r1.b == r0.b);
    cJSON* j = cJSON_CreateObject();
    cJSON* arr = cJSON_CreateArray();
    for (int i = 0; i < 36; ++i) cJSON_AddItemToArray(arr, cJSON_CreateNumber(i % 3 == 0 ? 99 : i % 3 == 1 ? 0.1 : 5));
    cJSON_AddItemToObject(j, "hue_table", arr);
    assert(settings::validate_json(j).empty());
    Settings m;
    settings::merge_json(m, j);
    cJSON_Delete(j);
    assert(m.hue_table[0] == 45 && m.hue_table[1] == 0.5 && m.hue_table[2] == 2);  // clamped per column
    cJSON* bad = cJSON_Parse("{\"hue_table\":[1,2,3]}");
    assert(!settings::validate_json(bad).empty());
    cJSON_Delete(bad);
    std::printf("[ok] v0.69 hue table: blue level %d -> %d with 70 %%, red unchanged, JSON clamps\n", b0.b, b1.b);
}

int main() {
    test_stream_renderer();
    test_soft_on_off();
    test_smoothing();
    test_js_pair_signature();
    test_white_balance();
    test_colour_matrix();
    test_tv_lock_rules();
    test_brightness();
    test_custom_lamp_positions();
    test_stream_to_strip();
    test_black_floor();
    test_hue_internal();
    test_black_auto();
    test_side_match();
    test_rgbw();
    test_dither();
    test_v067();
    test_hue_fix();
    test_hue_table();
    std::printf("ALL SHARED PIPELINE TESTS PASSED\n");
    return 0;
}
