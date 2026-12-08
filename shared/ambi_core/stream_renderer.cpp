#include "stream_renderer.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>

namespace color_pipeline {

bool StreamRenderer::on_frame(huestream::Frame frame, const Settings& s, double now_s, const Corners* corners,
                              const std::vector<double>* wear) {
    if (frame.channels.empty()) return false;
    std::sort(frame.channels.begin(), frame.channels.end(), [](const huestream::Channel& a, const huestream::Channel& b) {
        return std::atoi(a.lamp_id.c_str()) < std::atoi(b.lamp_id.c_str());
    });
    std::vector<RGB8> lamps;
    lamps.reserve(frame.channels.size());
    int black_lamps = 0;
    // v0.67 (ramp test 2026-11-29: «δεν μπορούσε να φτάσει τη φωτεινότητα ... ένα αναβόσβημα και έγινε κίτρινο»):
    // with black_mode «led» a lamp is not black / not black but has a WEIGHT: 1 at the TV's floor, falling to 0
    // over kFloorSpan of bri above it while the xy is still the floor's (the TV glides out of black that way).
    // The pipeline gets the lamp × (1 - weight), and the weights - rendered along the strip like colours - blend
    // every LED toward black_led_*: no jump, the same black in a partly black frame, the same at any Ambilight.
    const bool led_black = s.black_mode == kBlackLed && frame.colorspace == 1;
    std::vector<double> floor_w;
    if (led_black) {
        const double dt = floor_t_ < 0 ? 0.0 : std::max(0.0, now_s - floor_t_);
        floor_t_ = now_s;
        floor_min_ = std::min(6554.0, floor_min_ + 20.0 * dt);
        for (const auto& ch : frame.channels)
            if (ch.c > 0 && std::abs(int(ch.a) - 20176) <= 330 && std::abs(int(ch.b) - 21194) <= 330)
                floor_min_ = std::min(floor_min_, double(ch.c));
    }
    constexpr double kFloorSpan = 1500.0;
    for (const auto& ch : frame.channels) {
        if (led_black) {
            // both fade: bri above the floor, and the xy gliding away from the floor's (1 within 300, 0 beyond 900)
            const int dxy = std::max(std::abs(int(ch.a) - 20176), std::abs(int(ch.b) - 21194));
            const double w_xy = std::max(0.0, std::min(1.0, (900.0 - dxy) / 600.0));
            const double w_bri = std::max(0.0, std::min(1.0, 1.0 - (ch.c - floor_min_ - 150.0) / kFloorSpan));
            const double w = ch.c > 0 ? w_xy * w_bri : 0.0;
            floor_w.push_back(w);
            if (w >= 1.0) ++black_lamps;
            const double x = ch.a / 65535.0, y = ch.b / 65535.0, bri = ch.c / 65535.0 * 254.0;
            RGB8 lamp = srgb_to_led(xy_bri_to_rgb(x, y, bri));
            if (s.hue_internal) lamp = hue_to_internal(lamp, ch.c / 65535.0, s.internal_gain, s.hue_fix ? s.hue_table.data() : nullptr);
            const double k = 1.0 - w;
            lamps.push_back({static_cast<uint8_t>(std::lround(lamp.r * k)), static_cast<uint8_t>(std::lround(lamp.g * k)),
                             static_cast<uint8_t>(std::lround(lamp.b * k))});
            continue;
        }
        if (frame.colorspace == 1 && is_tv_black_floor(ch.a, ch.b, ch.c)) {  // v0.62: the TV's «black»
            ++black_lamps;
            const int bm = s.black_mode == kBlackAuto ? (s.hue_internal ? kBlackTv : kBlackColour) : s.black_mode;  // v0.65
            if (bm == kBlackOff) {
                lamps.push_back({0, 0, 0});
                continue;
            }
            if (bm == kBlackColour) {
                lamps.push_back({static_cast<uint8_t>(s.black_r), static_cast<uint8_t>(s.black_g), static_cast<uint8_t>(s.black_b)});
                continue;
            }
        }
        if (frame.colorspace == 1) {
            const double x = ch.a / 65535.0, y = ch.b / 65535.0, bri = ch.c / 65535.0 * 254.0;
            const RGB8 lamp = srgb_to_led(xy_bri_to_rgb(x, y, bri));  // display sRGB -> linear LED level
            lamps.push_back(s.hue_internal ? hue_to_internal(lamp, ch.c / 65535.0, s.internal_gain,
                                                             s.hue_fix ? s.hue_table.data() : nullptr)
                                           : lamp);  // v0.64, gain v0.67, fix v0.68, table v0.69
        } else {
            lamps.push_back({rgb16_to_8(ch.a), rgb16_to_8(ch.b), rgb16_to_8(ch.c)});  // already levels
        }
    }
    if (!started_) {
        started_ = true;
        start_ = now_s;
    }
    // Back after a gap: rise from what the strip shows now, one frame step.
    if (have_frame_ && phase_ != "live" && phase_ != "hold") last_out_ = now_s - 0.040;
    if (!have_frame_) last_out_ = now_s - 0.040;
    if (force_restart_) {  // v0.42: Start - soft start from black
        force_restart_ = false;
        last_out_ = now_s - 10.0;
    }
    lamp_count_ = static_cast<int>(lamps.size());
    target_ = render_strip(lamps, s, &info_, corners, now_s - start_, wear);
    info_.black_lamps = black_lamps;
    // v0.67: blend toward black_led_* by the floor weights, spread along the strip the way colours are (a neutral
    // copy of the settings: no colour stage, no dither, grey lamps of 32 × weight - small, so no limit acts)
    if (led_black && std::any_of(floor_w.begin(), floor_w.end(), [](double w) { return w > 0.0; })) {
        Settings n = s;
        n.cm_on = false;
        n.brightness = 1.0;
        n.wb_r = n.wb_g = n.wb_b = 1.0;
        n.saturation = 1.0;
        n.trim_warm = n.trim_green = 0.0;
        n.dither = false;
        n.dark_white = false;
        n.peak_emphasis = 0.0;
        std::vector<RGB8> wl;
        for (double w : floor_w) {
            const uint8_t v = static_cast<uint8_t>(std::lround(w * 32.0));
            wl.push_back({v, v, v});
        }
        const std::vector<RGB8> wled = render_strip(wl, n, nullptr, nullptr, 0.0, nullptr);
        const double bl[3] = {s.black_led_r, s.black_led_g, s.black_led_b};
        for (size_t i = 0; i < target_.size() && i < wled.size(); ++i) {
            const double w = std::max(0.0, std::min(1.0, wled[i].g / 32.0));
            if (w <= 0.0) continue;
            const int li = static_cast<int>(i);
            const double v[3] = {w * bl[0] + (1.0 - w) * target_[i].r, w * bl[1] + (1.0 - w) * target_[i].g,
                                 w * bl[2] + (1.0 - w) * target_[i].b};
            // always dithered: black_led_* are decimals by definition (as in v0.66)
            target_[i] = {dither_level(v[0], li, 0), dither_level(v[1], li, 1), dither_level(v[2], li, 2)};
        }
    }
    const double dt_ms = (now_s - last_out_) * 1000.0;
    {
        const std::vector<RGB8> shown = out_;
        out_ = rise_from_shown(rise_, shown, target_, dt_ms, s.rise_ms, s.fade_in_ms);  // v0.33: also ramps the first frame and after a pause
        if (rise_.remaining_ms <= 0.0) out_ = smooth_small_changes(shown, out_, dt_ms, s);  // v0.44 (not during the soft start)
        out_ = fade_to_dark(dark_, shown, out_, dt_ms, s.fade_out_ms);  // v0.42: picture went dark -> soft fade
    }
    ma_ = estimate_current_ma(out_, s);
    last_out_ = now_s;
    last_frame_ = now_s;
    have_frame_ = true;
    phase_ = "live";
    ++frames_;
    return true;
}

void StreamRenderer::skip_hold(double now_s, const Settings& s) {
    if (!have_frame_ || (phase_ != "live" && phase_ != "hold")) return;
    last_frame_ = std::min(last_frame_, now_s - std::max(0.0, s.loss_hold_ms) / 1000.0);
}

void StreamRenderer::restart_from_black() {
    for (auto& c : out_) c = RGB8{0, 0, 0};
    dark_.active = false;
    force_restart_ = true;
}

bool StreamRenderer::tick(const Settings& s, double now_s) {
    if (!have_frame_ || out_.empty()) return false;
    const double gap_s = now_s - last_frame_;
    if (phase_ == "live") {
        if (gap_s < live_gap_s) return false;
        held_ = out_;
        phase_ = "hold";
        last_repeat_ = now_s - repeat_s;  // show the held frame once right away
    }
    if (phase_ == "stopped") return false;
    const LossOutput lo = stream_loss_output(s, gap_s * 1000.0);
    const std::string phase = !lo.send ? "stopped" : lo.factor >= 1.0 ? "hold" : lo.factor > 0.0 ? "fade" : "black";
    const bool changed = phase != phase_;
    phase_ = phase;
    if (phase == "stopped") return changed;  // the caller lets go of the strip
    if (phase != "fade" && !changed && now_s - last_repeat_ < repeat_s) return false;
    out_ = fit_budget(scale_frame(held_, lo.factor), s);  // v0.33: the held frame obeys the budget of now
    ma_ = estimate_current_ma(out_, s);
    last_out_ = now_s;
    last_repeat_ = now_s;
    return true;
}

}  // namespace color_pipeline
