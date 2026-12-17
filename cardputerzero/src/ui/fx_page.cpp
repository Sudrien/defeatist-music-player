/* SPDX-License-Identifier: MIT */
#include "fx_page.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

#include "tr.h"

namespace ui {

using engine::Effects;

/* The Tab5's fonts have a glyph of their own for three halves. */
static std::string written(const char* label) { return std::strcmp(label, "\uE000") ? label : "1½"; }

static std::string value(int which, int v) {
    const auto n = [](unsigned x, const char* unit) { return std::to_string(x) + " " + unit; };
    const auto hz = [&](unsigned x) { return x ? n(x, "Hz") : std::string(_("off")); };
    switch (which) {
    case Effects::Bass: case Effects::Treble: return "×" + written(fx_tone_label[v]);
    case Effects::Voice: case Effects::Width: return "×" + written(fx_vox_label[v]);
    case Effects::Echo:    return v ? fx_echo_label[v] : _("off");
    case Effects::Time:    return n(fx_echo_ms[v], "ms");
    case Effects::LowCut:  return hz(fx_lcut_hz[v]);
    case Effects::HighCut: return hz(fx_hcut_hz[v]);
    case Effects::Dust:    return v ? n(fx_dust_cps[v], "/s") : std::string(_("off"));
    default:               return v ? std::string((which == Effects::Wow ? fx_wow_label : fx_fltr_label)[v]) + " %" : std::string(_("off"));
    }
}

std::vector<Row> FxPage::rows(bool live) const {
    const bool turned = fx_.played() != fx_.cut();
    std::vector<Row> v;
    const auto speed = [live](int at) { return live ? Row::Plain : Row::between(at, 0, VARISPEED_RPMS - 1); };
    v.push_back({_("Played at"), live ? _("not for a station") : varispeed_rpm_label[fx_.played()], turned && !live, false, speed(fx_.played())});
    v.push_back({_("Made for"), live ? "" : varispeed_rpm_label[fx_.cut()], turned && !live, false, speed(fx_.cut())});
    const char* const names[Effects::Count] = {_("Bass"), _("Treble"), _("Voice"), _("Echo"), _("Echo time"), _("Low cut"),
                                               _("High cut"), _("Dust"), _("Width"), _("Wow"), _("Flutter")};
    for (int i = 0; i < Effects::Count; i++) {
        const int at = fx_.get(i);
        v.push_back({names[i], value(i, at), i == Effects::Time ? fx_.get(Effects::Echo) != 0 : at != Effects::kFlat[static_cast<size_t>(i)], false,
                     Row::between(at, 0, Effects::steps(i) - 1)});
    }
    v.push_back({_("All off"), "", false});
    return v;
}

std::string FxPage::title() const {
    char b[32];
    std::snprintf(b, sizeof b, "fx  ×%.2f", fx_.step() / 65536.0);
    return fx_.played() == fx_.cut() ? "fx" : b;
}

void FxPage::change(int row, int by, bool live) {
    if (live && row < First) return;
    if (row == Played) fx_.set_speed(fx_.played() + by, fx_.cut());
    else if (row == Cut) fx_.set_speed(fx_.played(), fx_.cut() + by);
    else if (const int i = row - First; i < Effects::Count) fx_.set(i, fx_.get(i) + by);
}

void FxPage::flat(int row) {
    const int i = row - First;
    const bool all = i >= Effects::Count;
    if (all || i < 0) fx_.set_speed(1, 1);
    for (int k = 0; k < Effects::Count; k++) if (all || k == i) fx_.set(k, Effects::kFlat[static_cast<size_t>(k)]);
}

} // namespace ui
