/* SPDX-License-Identifier: MIT */
#include "rtl.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <utility>
#include <vector>

namespace ui {
namespace {

/* A letter's first joined form, and how many there are: 4 (alone, last,
 * first, middle), 2 (alone, last: nothing joins on after it) or 1. */
struct Letter { uint16_t code, form; uint8_t forms; };
constexpr Letter kLetters[] = {
    {0x621, 0xFE80, 1}, {0x622, 0xFE81, 2}, {0x623, 0xFE83, 2}, {0x624, 0xFE85, 2}, {0x625, 0xFE87, 2}, {0x626, 0xFE89, 4},
    {0x627, 0xFE8D, 2}, {0x628, 0xFE8F, 4}, {0x629, 0xFE93, 2}, {0x62A, 0xFE95, 4}, {0x62B, 0xFE99, 4}, {0x62C, 0xFE9D, 4},
    {0x62D, 0xFEA1, 4}, {0x62E, 0xFEA5, 4}, {0x62F, 0xFEA9, 2}, {0x630, 0xFEAB, 2}, {0x631, 0xFEAD, 2}, {0x632, 0xFEAF, 2},
    {0x633, 0xFEB1, 4}, {0x634, 0xFEB5, 4}, {0x635, 0xFEB9, 4}, {0x636, 0xFEBD, 4}, {0x637, 0xFEC1, 4}, {0x638, 0xFEC5, 4},
    {0x639, 0xFEC9, 4}, {0x63A, 0xFECD, 4}, {0x641, 0xFED1, 4}, {0x642, 0xFED5, 4}, {0x643, 0xFED9, 4}, {0x644, 0xFEDD, 4},
    {0x645, 0xFEE1, 4}, {0x646, 0xFEE5, 4}, {0x647, 0xFEE9, 4}, {0x648, 0xFEED, 2}, {0x649, 0xFEEF, 2}, {0x64A, 0xFEF1, 4},
    /* Persian's, and Urdu's */
    {0x679, 0xFB66, 4}, {0x67E, 0xFB56, 4}, {0x686, 0xFB7A, 4}, {0x688, 0xFB88, 2}, {0x691, 0xFB8C, 2}, {0x698, 0xFB8A, 2},
    {0x6A9, 0xFB8E, 4}, {0x6AF, 0xFB92, 4}, {0x6BA, 0xFB9E, 2}, {0x6BE, 0xFBAA, 4},
    {0x6C0, 0xFEE9, 2},      /* he with a hamza over it, which the font has not: without */
    {0x6C1, 0xFBA6, 4}, {0x6CC, 0xFBFC, 4}, {0x6D2, 0xFBAE, 2}, {0x6D3, 0xFBB0, 2},
};
constexpr char32_t kTatweel = 0x640, kNonJoiner = 0x200C, kJoiner = 0x200D, kLam = 0x644;

const Letter* letter(char32_t c) {
    const auto it = std::lower_bound(std::begin(kLetters), std::end(kLetters), c, [](const Letter& l, char32_t x) { return l.code < x; });
    return it != std::end(kLetters) && it->code == c ? it : nullptr;
}

bool joins_before(char32_t c) {      /* on to what came before it */
    const Letter* l = letter(c);
    return c == kTatweel || c == kJoiner || (l && l->forms > 1);
}

bool joins_after(char32_t c) {
    const Letter* l = letter(c);
    return c == kTatweel || c == kJoiner || (l && l->forms == 4);
}

bool vowel_sign(char32_t c) {
    if (c >= 0x591 && c <= 0x5C7) return c != 0x5BE && c != 0x5C0 && c != 0x5C3 && c != 0x5C6;      /* Hebrew's */
    return (c >= 0x610 && c <= 0x61A) || (c >= 0x64B && c <= 0x65F) || c == 0x670 || (c >= 0x6D6 && c <= 0x6ED && c != 0x6DD && c != 0x6DE && c != 0x6E5 && c != 0x6E6 && c != 0x6E9);
}

bool invisible(char32_t c) {
    return (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2066 && c <= 0x2069) || c == 0x61C;
}

bool digit(char32_t c) { return (c >= 0x660 && c <= 0x669) || (c >= 0x6F0 && c <= 0x6F9); }
bool in_number(char32_t c) { return c == '.' || c == ',' || c == ':' || c == '/' || c == 0x66B || c == 0x66C; }

bool rtl(char32_t c) {
    return (c >= 0x590 && c <= 0x6FF && !digit(c)) || (c >= 0xFB1D && c <= 0xFDFF) || (c >= 0xFE70 && c <= 0xFEFE);
}

/* As far as a title needs it: a byte that is not UTF-8 is passed over. */
std::vector<char32_t> decode(const std::string& t) {
    std::vector<char32_t> v;
    v.reserve(t.size());
    for (size_t i = 0; i < t.size();) {
        const auto b = static_cast<unsigned char>(t[i++]);
        const int more = b < 0x80 ? 0 : b >= 0xC2 && b < 0xE0 ? 1 : b >= 0xE0 && b < 0xF0 ? 2 : b >= 0xF0 && b < 0xF5 ? 3 : -1;
        if (more < 0) continue;
        char32_t c = more ? b & (0x3F >> more) : b;
        int got = 0;
        while (got < more && i < t.size() && (static_cast<unsigned char>(t[i]) & 0xC0) == 0x80) {
            c = c << 6 | (static_cast<unsigned char>(t[i++]) & 0x3F);
            got++;
        }
        if (got == more) v.push_back(c);
    }
    return v;
}

void encode(std::string& out, char32_t c) {
    const auto put = [&](char32_t b) { out += static_cast<char>(b); };
    if (c < 0x80) return put(c);
    if (c < 0x800) return put(0xC0 | c >> 6), put(0x80 | (c & 0x3F));
    if (c < 0x10000) return put(0xE0 | c >> 12), put(0x80 | (c >> 6 & 0x3F)), put(0x80 | (c & 0x3F));
    put(0xF0 | c >> 18), put(0x80 | (c >> 12 & 0x3F)), put(0x80 | (c >> 6 & 0x3F)), put(0x80 | (c & 0x3F));
}

/* A letter and a hamza or madda apart, as a Mac writes a file's name. */
char32_t composed(char32_t c, char32_t mark) {
    if (c == 0x627) return mark == 0x653 ? 0x622 : mark == 0x654 ? 0x623 : mark == 0x655 ? 0x625 : 0;
    if (mark != 0x654) return 0;
    return c == 0x648 ? 0x624 : c == 0x64A ? 0x626 : 0;
}

/* Lam and an alef are one glyph. */
char32_t lam_with(char32_t alef) {
    return alef == 0x622 ? 0xFEF5 : alef == 0x623 ? 0xFEF7 : alef == 0x625 ? 0xFEF9 : alef == 0x627 ? 0xFEFB : 0;
}

enum class Dir : uint8_t { Left, Right, Number, None };      /* Left: from the left */

/* Arabic's own digits; Persian's go by what is before them, as 0-9 do. */
bool arabic(char32_t c) { return c >= 0x660 && c <= 0x669; }

/* The : in a number of those digits, or its point. */
bool inside_number(const std::vector<char32_t>& t, size_t i) {
    return in_number(t[i]) && i && i + 1 < t.size() && digit(t[i - 1]) && digit(t[i + 1]);
}

/* What has no direction to LVGL either (lv_bidi_letter_is_neutral). Its other
 * punctuation and the symbols are letters from the left to it. */
Dir dir_of(char32_t c) {
    if (rtl(c)) return Dir::Right;
    if (digit(c) || (c >= '0' && c <= '9')) return Dir::Number;
    if (c == kJoiner || c == kNonJoiner) return Dir::None;
    if (c < 0x80 && !((c | 0x20) >= 'a' && (c | 0x20) <= 'z') && c != '*' && c != '+' && c != '^' && c != '_' && c != '~') return Dir::None;
    return Dir::Left;
}

char32_t closer(char32_t c) { return c == '(' ? ')' : c == '[' ? ']' : c == '{' ? '}' : 0; }

/* Each character's direction, by Unicode's UAX #9 as far as a line without
 * embeddings needs it: W4, W7, N0, N1 and N2. */
std::vector<Dir> directions(const std::vector<char32_t>& t, Dir base) {
    const size_t n = t.size();
    std::vector<Dir> d(n);
    for (size_t i = 0; i < n; i++) d[i] = dir_of(t[i]);
    Dir strong = base;
    for (size_t i = 0; i < n; i++) {
        if (d[i] == Dir::None && in_number(t[i]) && i && i + 1 < n && d[i - 1] != Dir::None && d[i + 1] == Dir::Number &&
            dir_of(t[i - 1]) == Dir::Number && digit(t[i - 1]) == digit(t[i + 1])) d[i] = Dir::Number;
        if (d[i] == Dir::Left || d[i] == Dir::Right) strong = d[i];
        else if (d[i] == Dir::Number && strong == Dir::Left && !arabic(t[i]) && !(inside_number(t, i) && arabic(t[i - 1]))) d[i] = Dir::Left;
    }
    /* A number counts as right to left for what is beside it. */
    const auto beside = [&](size_t i) { return d[i] == Dir::Number ? Dir::Right : d[i]; };
    std::vector<size_t> open;
    std::vector<std::pair<size_t, size_t>> pairs;
    for (size_t i = 0; i < n; i++) {
        if (closer(t[i])) open.push_back(i);
        else if (t[i] == ')' || t[i] == ']' || t[i] == '}') {
            for (size_t k = open.size(); k > 0; k--) {
                if (closer(t[open[k - 1]]) != t[i]) continue;
                pairs.emplace_back(open[k - 1], i);
                open.resize(k - 1);
                break;
            }
        }
    }
    std::sort(pairs.begin(), pairs.end());
    for (const auto& [a, b] : pairs) {
        bool same = false, other = false;
        for (size_t i = a + 1; i < b; i++) {
            const Dir x = beside(i);
            if (x == Dir::None) continue;
            (x == base ? same : other) = true;
        }
        if (!same && !other) continue;
        Dir to = base;
        if (!same) {
            size_t i = a;
            while (i > 0 && d[i - 1] == Dir::None) i--;
            if (i > 0) to = beside(i - 1);
        }
        d[a] = d[b] = to;
    }
    for (size_t i = 0; i < n; i++) {
        if (d[i] != Dir::None) continue;
        size_t end = i;
        while (end < n && d[end] == Dir::None) end++;
        const Dir before = i ? beside(i - 1) : base, after = end < n ? beside(end) : base;
        std::fill(d.begin() + static_cast<std::ptrdiff_t>(i), d.begin() + static_cast<std::ptrdiff_t>(end), before == after ? before : base);
        i = end - 1;
    }
    return d;
}

/* LVGL works directions out less well: a bracket after a word that goes the
 * other way is lost. So where the direction changes at something that has
 * none of its own, a mark that is not drawn says so: U+061C, or U+200E. */
std::vector<char32_t> marked(const std::vector<char32_t>& t, Dir base) {
    const std::vector<Dir> d = directions(t, base);
    std::vector<char32_t> v;
    Dir run = base;
    for (size_t i = 0; i < t.size(); i++) {
        const bool turned = digit(t[i]) || inside_number(t, i);      /* by LVGL, always */
        const bool number = d[i] == Dir::Number && !turned;
        const Dir to = turned ? Dir::Right : number ? (base == Dir::Right ? Dir::Left : Dir::Right) : d[i];
        if (to != run && !turned && (number || dir_of(t[i]) != to)) v.push_back(to == Dir::Right ? 0x61C : 0x200E);
        run = to;
        if (number && to == Dir::Right) {      /* 12:30 is turned into 30:12, as 12 and 30 are kept */
            size_t end = i;
            while (end < t.size() && d[end] == Dir::Number && !digit(t[end])) end++;
            for (size_t stop = end; stop > i;) {
                size_t from = stop;
                while (from > i && t[from - 1] != ':' && t[from - 1] != '/') from--;
                for (size_t k = from; k < stop; k++) v.push_back(t[k]);
                if (from == i) break;
                v.push_back(t[from - 1]);
                stop = from - 1;
            }
            i = end - 1;
            continue;
        }
        v.push_back(t[i]);
    }
    return v;
}

/* Most text: no byte begins one of these letters. */
bool plain(const std::string& t) {
    return std::none_of(t.begin(), t.end(), [](char c) {
        const auto b = static_cast<unsigned char>(c);
        return (b >= 0xD6 && b <= 0xDB) || b == 0xEF;
    });
}

} // namespace

bool right_to_left(const std::string& t) {
    if (plain(t)) return false;
    for (const char32_t c : decode(t)) {
        if (rtl(c)) return true;
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= 0xC0 && !digit(c) && !invisible(c) && !(c >= 0x2000 && c < 0x2C00) &&
            !(c >= 0xE000 && c < 0xF900))) return false;      /* not punctuation, nor the symbols */
    }
    return false;
}

std::string for_screen(const std::string& t) {
    if (plain(t)) return t;
    std::vector<char32_t> in;
    bool any = false;
    for (const char32_t c : decode(t)) {
        any |= rtl(c) || digit(c);
        if (!in.empty()) {
            if (const char32_t one = composed(in.back(), c)) {
                in.back() = one;
                continue;
            }
        }
        if (!vowel_sign(c)) in.push_back(c);
    }
    if (!any) return t;
    in.erase(std::remove_if(in.begin(), in.end(), [](char32_t c) { return invisible(c) && c != kJoiner && c != kNonJoiner; }), in.end());
    in = marked(in, right_to_left(t) ? Dir::Right : Dir::Left);

    std::vector<char32_t> out;
    for (size_t i = 0; i < in.size(); i++) {
        const char32_t c = in[i];
        const bool before = i && joins_after(in[i - 1]) && joins_before(c);
        if (digit(c)) {
            size_t end = i + 1;
            while (end < in.size() && (digit(in[end]) || inside_number(in, end))) end++;
            for (size_t k = end; k > i; k--) out.push_back(in[k - 1]);
            i = end - 1;
        } else if (const char32_t both = c == kLam && i + 1 < in.size() ? lam_with(in[i + 1]) : 0) {
            out.push_back(both + (before ? 1 : 0));
            i++;
        } else if (const Letter* l = letter(c)) {
            const bool after = i + 1 < in.size() && joins_after(c) && joins_before(in[i + 1]);
            out.push_back(l->form + (before ? 1u : 0u) + (after ? 2u : 0u));
        } else if (c != kJoiner && c != kNonJoiner) {
            out.push_back(c);
        }
    }
    std::string s;
    for (const char32_t c : out) encode(s, c);
    return s;
}

} // namespace ui
