#pragma once

// ============================================================================
// The fields of a definition, described once -- and its text read, written and
// changed from that description.
// ============================================================================
//
// What a component says of its fields with GWS_REFLECT_FIELD, a definition says
// here: a list beside the struct, one entry for each value.
//
//   inline const def::Fields& weapon_fields() {
//       static const def::Fields f = def::describe<WeaponDef>("weapon", {
//           def::field<&WeaponDef::reload_time>("reload", "reload").unit("s").range(0, 30),
//           def::field<&WeaponDef::ammo_item>("ammo", "ammunition item").names("item"),
//           ...
//
// The first word is the one its line begins with in the file, the second its name in
// the form. Entries one after another with the same first word are the values of one
// line, in that order. From this come the reader (read_blocks), the writer (block_text),
// the form (editor/src/definition_form.cpp) and the question which names it uses
// (for_each_name). A new field is one more entry.
//
// Reading takes what it knows and leaves the rest alone. A changed definition is not
// written anew: change_block() puts the changed lines into the text that is there, so
// comments, the order of the lines and what this version does not know stay.
//
// The files themselves are gameplay_definitions.h.

#include <glm/glm.hpp>

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <initializer_list>
#include <set>
#include <sstream>
#include <string>
#include <type_traits>
#include <utility>
#include <vector>

namespace schizo::def {

struct Fields;
struct Field;

/// One of the words a value can be, and what the form calls it.
struct Choice { const char* word; const char* label; };
using Choices = std::vector<Choice>;

/// A field that holds several things of a kind: each has a line of its own, unless one_line.
struct List {
    std::size_t (*size)(const void* list) = nullptr;
    void* (*at)(void* list, std::size_t i) = nullptr;
    void* (*insert)(void* list, std::size_t i) = nullptr;          // a new one there
    void  (*erase)(void* list, std::size_t i) = nullptr;
    void  (*swap)(void* list, std::size_t a, std::size_t b) = nullptr;
    const Fields& (*of)() = nullptr;                               // null: words
    std::vector<const char*> words;                                // that begin a line of it; the word can say what it is:
    std::vector<const char*> labels;                               //   (what the form calls them)
    int  (*word_of)(const void* one) = nullptr;                    //   which of them this one has,
    void (*begin)(void* one, int word) = nullptr;                  //   and what that makes of a new one
    bool (*valid)(const void* one) = nullptr;                      // else its line is not read
    bool (*open)(const void* one) = nullptr;                       // the lines after it are about it
    bool one_line = false;                                         // all words of the list on one line
    bool encloses = false;                                         // once one is open, no line is about the outer thing
    bool parts    = false;                                         // its fields are on its own line, each after its word
};

struct Field {
    enum class Type : std::uint8_t { Number, Whole, Switch, Word, Text, Choice, Vector, Color, Colors, Struct, List };

    const char* line = "";             // the word its line begins with; "": right behind the word of the thing itself
    const char* name = "";             // in the form
    Type        type = Type::Number;
    std::size_t bytes = 0;             // of a choice
    void* (*at)(void* thing) = nullptr;

    // ---- for the form ----
    const char* unit_text = "";
    const char* hint_text = "";
    const char* section = nullptr;     // the heading it is under
    const char* names_a = nullptr;     // what kind of thing it names: a word of definition_types(), or image, model, prefab, clip ...
    const char* none_text = nullptr;   // what it says when it names nothing
    const char* zero_text = nullptr;   // ... when it is 0
    float       low = 0.0f, high = 0.0f, step = 0.0f;
    bool        is_color = false;
    const char* rated_as = nullptr;    // a rating of this name sets it (Fields::worked_out)
    bool        hidden = false;        // another spelling, or worked out from others
    bool (*shown)(const void* thing) = nullptr;            // worth showing now; one that is set is shown anyway

    // ---- for the text ----
    std::vector<def::Choice> choices;                      // words; for a Word only suggestions
    int         unknown = 0;                               // what any other word means
    const char* second_word = nullptr;                     // the line can begin with this one, too
    const char* special_word = nullptr;                    // instead of a number ...
    int         special = 0;                               // ... this one
    bool        on = true;                                 // what a switch is when its word is there
    const char* switch_word = nullptr;                     // a switch at the end of a line: this word
    enum class LeftOut : std::uint8_t { Kept, Value, AsBefore } left_out_is = LeftOut::Kept;
    float       left_out_value = 0.0f;
    bool        must = false;                              // read into the value at once: what is no number makes it 0
    bool        may = false;                               // the opposite, for the first of a line
    bool        needed = false;                            // without it the line does not count
    bool        always = false;                            // written even when it says nothing new
    bool        with_line = false;                         // written whenever its line is
    bool        whole = false;                             // a vector: all three or none
    bool        follow = false;                            // a vector: what is left out is as the first
    bool        clamped = false;                           // read, it is put into its range
    float       least = -1e30f;                            // read, it is at least this
    bool        skipped_when_empty = false;                // the next value may come in its place
    bool        kept_when_empty = false;                   // a line without a text changes nothing
    bool        comment_ends = false;                      // a # ends the line
    bool (*here)(const void* thing, int word) = nullptr;   // the line has it at all
    void (*also)(void* thing) = nullptr;                   // what the line does besides
    std::string (*get)(const void* thing) = nullptr;       // a word or text that is kept as something else
    void (*set)(void* thing, const std::string& s) = nullptr;
    std::vector<glm::vec4> (*get_colors)(const void* thing) = nullptr;
    void (*add_color)(void* thing, const float* rgba, int n) = nullptr;      // n: how many of the four were there
    void (*set_colors)(void* thing, const std::vector<glm::vec4>& all) = nullptr;
    const Fields& (*of)() = nullptr;                       // a struct
    def::List   list;

    Field& unit(const char* s)              { unit_text = s; return *this; }
    Field& hint(const char* s)              { hint_text = s; return *this; }
    Field& range(float a, float b)          { low = a; high = b; return *this; }
    Field& drag(float s)                    { step = s; return *this; }
    Field& color()                          { is_color = true; return *this; }
    Field& names(const char* kind, const char* none = "(none)") { names_a = kind; none_text = none; return *this; }
    Field& zero(const char* s)              { zero_text = s; return *this; }
    Field& hide()                           { hidden = true; return *this; }
    Field& show_if(bool (*f)(const void*))  { shown = f; return *this; }
    Field& one_of(Choices c)                { choices = std::move(c); return *this; }
    Field& only(Choices c, int other = 0)   { type = Type::Choice; choices = std::move(c); unknown = other; return *this; }
    Field& rated(const char* s)             { rated_as = s; return *this; }
    Field& text()                           { type = Type::Text; return *this; }
    Field& called_too(const char* w)        { second_word = w; return *this; }
    Field& word_for(int v, const char* w)   { special = v; special_word = w; return *this; }
    Field& off()                            { on = false; return *this; }
    Field& by_word(const char* w)           { switch_word = w; return *this; }
    Field& left_out(float v)                { left_out_is = LeftOut::Value; left_out_value = v; return *this; }
    Field& as_before()                      { left_out_is = LeftOut::AsBefore; return *this; }
    Field& must_be()                        { must = true; return *this; }
    Field& may_be()                         { may = true; return *this; }
    Field& required()                       { needed = true; return *this; }
    Field& written()                        { always = true; return *this; }
    Field& written_with_it()                { with_line = true; return *this; }
    Field& all_three()                      { whole = true; return *this; }
    Field& as_first()                       { follow = true; return *this; }
    Field& keep_in(float a, float b)        { clamped = true; return range(a, b); }
    Field& at_least(float v)                { least = v; return *this; }
    Field& or_next()                        { skipped_when_empty = true; return *this; }
    Field& or_kept()                        { kept_when_empty = true; return *this; }
    Field& until_comment()                  { comment_ends = true; return *this; }
    Field& if_line(bool (*f)(const void*, int)) { here = f; return *this; }
    Field& then(void (*f)(void*))           { also = f; return *this; }
    Field& through(std::string (*g)(const void*), void (*s)(void*, const std::string&), Type t = Type::Word) {
        get = g; set = s; type = t; return *this;
    }
    Field& words(std::vector<const char*> w, int (*of_one)(const void*), void (*make)(void*, int)) {
        list.words = std::move(w); list.word_of = of_one; list.begin = make; return *this;
    }
    Field& word_labels(std::vector<const char*> l) { list.labels = std::move(l); return *this; }
    Field& only_if(bool (*f)(const void*))  { list.valid = f; return *this; }
    Field& opens(bool (*f)(const void*), bool encloses = false) { list.open = f; list.encloses = encloses; return *this; }
    Field& in_one_line()                    { list.one_line = true; return *this; }
    Field& in_parts()                       { list.parts = true; return *this; }
};

/// All there is to know of a struct that is written as text.
struct Fields {
    const char* word = "";                      // what its blocks begin with: `weapon rifle`
    std::vector<Field> all;                     // in the order they are written
    std::string* (*id)(void* thing) = nullptr;  // what stands behind that word
    void (*begin)(void* thing) = nullptr;       // the id is known, the rest not yet
    void (*finish)(void* thing) = nullptr;      // everything is read
    bool (*reads)(void* thing, const Field& first, std::istringstream& line) = nullptr;   // a line in a form of its own; true: it was
    bool (*worked_out)(const void* thing, const Field& f) = nullptr;   // from other values of it: nothing to set by hand
    void* (*make)() = nullptr;
    void* (*copy)(const void* thing) = nullptr;
    void  (*destroy)(void* thing) = nullptr;
    bool  (*same)(const void* a, const void* b) = nullptr;

    /// Which entry a line with this word is about: the first of its values. -1: none.
    int find(const std::string& w) const {
        if (w.empty()) return -1;
        for (std::size_t i = 0; i < all.size(); ++i) {
            const Field& f = all[i];
            if (w == f.line || (f.second_word && w == f.second_word)) return static_cast<int>(i);
            for (const char* other : f.list.words) if (w == other) return static_cast<int>(i);
        }
        return -1;
    }
    /// One past the last value of the line that begins with entry `first`.
    std::size_t line_end(std::size_t first) const {
        std::size_t n = first + 1;
        while (n < all.size() && std::strcmp(all[n].line, all[first].line) == 0) ++n;
        return n;
    }
};

/// A definition of any kind, kept as what it is.
class Value {
public:
    Value() = default;
    explicit Value(const Fields& f) : fields_(&f), thing_(f.make()) {}
    Value(const Value& o) : fields_(o.fields_), thing_(o.thing_ ? o.fields_->copy(o.thing_) : nullptr) {}
    Value(Value&& o) noexcept : fields_(o.fields_), thing_(std::exchange(o.thing_, nullptr)) {}
    Value& operator=(Value o) noexcept { std::swap(fields_, o.fields_); std::swap(thing_, o.thing_); return *this; }
    ~Value() { if (thing_) fields_->destroy(thing_); }

    explicit operator bool() const { return thing_ != nullptr; }
    void*         get() { return thing_; }
    const void*   get() const { return thing_; }
    const Fields& fields() const { return *fields_; }
    bool operator==(const Value& o) const {
        return fields_ == o.fields_ && (thing_ == o.thing_ || (thing_ && o.thing_ && fields_->same(thing_, o.thing_)));
    }

private:
    const Fields* fields_ = nullptr;
    void*         thing_ = nullptr;
};

// ---- describing ----------------------------------------------------------------------------

namespace detail {
template <auto M> struct Member;
template <class C, class T, T C::*M> struct Member<M> { using Class = C; using Type = T; };

template <auto First, auto... Rest> void* reach(void* p) {
    auto& v = static_cast<typename Member<First>::Class*>(p)->*First;
    if constexpr (sizeof...(Rest) == 0) return &v;
    else                                return reach<Rest...>(&v);
}
template <auto First, auto... Rest> struct Last { using Type = typename Last<Rest...>::Type; };
template <auto M> struct Last<M> { using Type = typename Member<M>::Type; };

template <class T> struct IsVector : std::false_type {};
template <class E> struct IsVector<std::vector<E>> : std::true_type { using One = E; };

template <class E> List list_of() {
    using V = std::vector<E>;
    List l;
    l.size   = [](const void* v) { return static_cast<const V*>(v)->size(); };
    l.at     = [](void* v, std::size_t i) -> void* { return &(*static_cast<V*>(v))[i]; };
    l.insert = [](void* v, std::size_t i) -> void* { auto& x = *static_cast<V*>(v); return &*x.insert(x.begin() + static_cast<std::ptrdiff_t>(i), E{}); };
    l.erase  = [](void* v, std::size_t i) { auto& x = *static_cast<V*>(v); x.erase(x.begin() + static_cast<std::ptrdiff_t>(i)); };
    l.swap   = [](void* v, std::size_t a, std::size_t b) { std::swap((*static_cast<V*>(v))[a], (*static_cast<V*>(v))[b]); };
    return l;
}
}  // namespace detail

/// One value: a member, or a member of a member.
template <auto... Members> Field field(const char* line, const char* name) {
    using T = typename detail::Last<Members...>::Type;
    Field f;
    f.line = line;
    f.name = name;
    f.at   = &detail::reach<Members...>;
    f.bytes = sizeof(T);
    if constexpr (std::is_same_v<T, bool>)             f.type = Field::Type::Switch;
    else if constexpr (std::is_enum_v<T>)              f.type = Field::Type::Choice;
    else if constexpr (std::is_same_v<T, int>)         f.type = Field::Type::Whole;
    else if constexpr (std::is_same_v<T, float>)       f.type = Field::Type::Number;
    else if constexpr (std::is_same_v<T, std::string>) f.type = Field::Type::Word;
    else if constexpr (std::is_same_v<T, glm::vec3>)   f.type = Field::Type::Vector;
    else if constexpr (std::is_same_v<T, glm::vec4>)   f.type = Field::Type::Color;
    else if constexpr (detail::IsVector<T>::value) {
        f.type = Field::Type::List;
        f.list = detail::list_of<typename detail::IsVector<T>::One>();
    } else static_assert(!sizeof(T), "no text for a member of this type");
    return f;
}
/// Several things of a kind that has fields itself.
template <auto... Members> Field list(const char* line, const char* name, const Fields& (*of)()) {
    Field f = field<Members...>(line, name);
    f.list.of = of;
    return f;
}
/// A member that is a struct: its values are on the same line.
template <auto... Members> Field part(const char* line, const char* name, const Fields& (*of)()) {
    Field f;
    f.line = line;
    f.name = name;
    f.type = Field::Type::Struct;
    f.at   = &detail::reach<Members...>;
    f.of   = of;
    return f;
}
/// The entries under one heading of the form.
inline std::vector<Field> under(const char* heading, std::vector<Field> fields) {
    for (Field& f : fields) f.section = heading;
    return fields;
}

template <class T> Fields describe(const char* word, std::initializer_list<std::vector<Field>> parts) {
    Fields f;
    f.word = word;
    for (const auto& p : parts) f.all.insert(f.all.end(), p.begin(), p.end());
    for (std::size_t i = 0; i < f.all.size(); ++i)
        if ((i == 0 || std::strcmp(f.all[i].line, f.all[i - 1].line) != 0) && !f.all[i].may) f.all[i].must = true;
    if constexpr (requires(T t) { t.id; }) f.id = [](void* p) { return &static_cast<T*>(p)->id; };
    // A thing without a name is called as its id.
    if constexpr (requires(T t) { t.id; t.name; }) f.begin = [](void* p) { auto& t = *static_cast<T*>(p); t.name = t.id; };
    f.make    = []() -> void* { return new T{}; };
    f.copy    = [](const void* p) -> void* { return new T(*static_cast<const T*>(p)); };
    f.destroy = [](void* p) { delete static_cast<T*>(p); };
    f.same    = [](const void* a, const void* b) { return *static_cast<const T*>(a) == *static_cast<const T*>(b); };
    return f;
}
template <class T> Fields describe(const char* word, std::vector<Field> fields) { return describe<T>(word, {std::move(fields)}); }

// ---- small things ----------------------------------------------------------------------------

/// Shortest text that reads back as the same float: 30, and 3e+01 only where 30 has no room.
inline std::string num(float v) {
    std::string best;
    for (int prec = 1; prec <= 9; ++prec) {
        char t[32];
        std::snprintf(t, sizeof t, "%.*g", prec, static_cast<double>(v));
        if (prec < 9 && std::strtof(t, nullptr) != v) continue;
        if (!std::strchr(t, 'e')) return t;
        if (best.empty()) best = t;
    }
    return best;
}
inline std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}
inline std::string first_word(const std::string& line) {
    std::string w;
    std::istringstream(line) >> w;
    return w;
}
/// Where the comment at the end of a line begins (with the spaces before it), else its end.
/// The first word is never one.
inline std::size_t comment_at(const std::string& line) {
    std::size_t i = 0;
    const auto space = [&](std::size_t n) { return std::isspace(static_cast<unsigned char>(line[n])) != 0; };
    while (i < line.size() && space(i)) ++i;
    while (i < line.size() && !space(i)) ++i;
    while (i < line.size()) {
        const std::size_t gap = i;
        while (i < line.size() && space(i)) ++i;
        if (i == line.size() || line[i] == '#') return gap;
        while (i < line.size() && !space(i)) ++i;
    }
    return i;
}
inline int get_choice(const Field& f, const void* p) {
    if (f.bytes == 1) return *static_cast<const std::uint8_t*>(p);
    std::int32_t v = 0;
    std::memcpy(&v, p, sizeof v);
    return v;
}
inline void set_choice(const Field& f, void* p, int v) {
    if (f.bytes == 1) *static_cast<std::uint8_t*>(p) = static_cast<std::uint8_t>(v);
    else { const std::int32_t x = v; std::memcpy(p, &x, sizeof x); }
}
inline const void* at(const Field& f, const void* thing) { return f.at(const_cast<void*>(thing)); }

/// The word or text of a field.
inline std::string get_string(const Field& f, const void* thing) {
    return f.get ? f.get(thing) : *static_cast<const std::string*>(at(f, thing));
}
inline void set_string(const Field& f, void* thing, const std::string& s) {
    if (f.set) f.set(thing, s);
    else       *static_cast<std::string*>(f.at(thing)) = s;
}

// ---- reading ---------------------------------------------------------------------------------

namespace detail {
/// Where values come from: the rest of a line, or the words of one that holds words with
/// their values (an effect's layer). There, what is no value is the next such word.
struct Source {
    std::istringstream* line = nullptr;
    const std::vector<std::string>* words = nullptr;
    std::size_t next = 0;

    bool number(float& v, bool must) {
        if (words) {
            if (next >= words->size() || (*words)[next].empty()) return false;
            char* end = nullptr;
            const float x = std::strtof((*words)[next].c_str(), &end);
            if (*end != '\0') return false;
            v = x;
            ++next;
            return true;
        }
        if (must) return static_cast<bool>(*line >> v);
        float x = 0.0f;
        if (!(*line >> x)) return false;
        v = x;
        return true;
    }
    bool whole(int& v, bool must) {
        if (words) {
            float x = 0.0f;
            if (!number(x, false)) return false;
            v = static_cast<int>(x);
            return true;
        }
        if (must) return static_cast<bool>(*line >> v);
        int x = 0;
        if (!(*line >> x)) return false;
        v = x;
        return true;
    }
    bool word(std::string& s) {
        if (!words) return static_cast<bool>(*line >> s);
        if (next >= words->size()) return false;
        s = (*words)[next++];
        return true;
    }
};

inline bool read_values(const Fields& F, std::size_t first, std::size_t end, void* thing, Source& in, int word);

/// `before`: the value before it in the line was there. False: the line does not count.
inline bool read_field(const Fields& F, std::size_t i, void* thing, Source& in, int word, bool& before) {
    const Field& f = F.all[i];
    // (Among words with their values, one that cannot follow is not left out.)
    const bool left_out = f.left_out_is == Field::LeftOut::Value && (!in.words || before || f.must);
    void* p = f.at ? f.at(thing) : nullptr;
    bool ok = false;
    switch (f.type) {
        case Field::Type::Number: {
            float& v = *static_cast<float*>(p);
            ok = in.number(v, f.must);
            if (!ok && left_out) v = f.left_out_value;
            if (ok || f.must) v = std::max(v, f.least);
            if ((ok || f.must) && f.clamped) v = std::clamp(v, f.low, f.high);
            if (!ok && f.left_out_is == Field::LeftOut::AsBefore && before) v = *static_cast<const float*>(F.all[i - 1].at(thing));
            break;
        }
        case Field::Type::Whole: {
            int& v = *static_cast<int*>(p);
            if (f.special_word) {
                std::string w;
                ok = in.word(w);
                if (w == f.special_word) v = f.special;
                else                     std::istringstream(w) >> v;
                break;
            }
            ok = in.whole(v, f.must);
            if (!ok && left_out) v = static_cast<int>(f.left_out_value);
            if ((ok || f.must) && static_cast<float>(v) < f.least) v = static_cast<int>(f.least);
            break;
        }
        case Field::Type::Switch: {
            ok = true;
            if (!f.switch_word) { *static_cast<bool*>(p) = f.on; break; }
            if (in.words) {
                if (in.next < in.words->size() && (*in.words)[in.next] == f.switch_word) { ++in.next; *static_cast<bool*>(p) = f.on; }
            } else if (std::string w; in.word(w)) {
                *static_cast<bool*>(p) = (w == f.switch_word) == f.on;
            }
            break;
        }
        case Field::Type::Word: {
            std::string w = f.set || left_out ? std::string() : *static_cast<std::string*>(p);
            ok = in.word(w);
            if (ok || left_out) set_string(f, thing, w);
            if (f.needed && (!ok || w.empty())) return false;
            break;
        }
        case Field::Type::Text: {
            std::string rest;
            std::getline(*in.line, rest);
            rest = trim(rest);
            ok = !rest.empty();
            if (ok || !f.kept_when_empty) set_string(f, thing, rest);
            break;
        }
        case Field::Type::Choice: {
            std::string w;
            ok = in.word(w);
            if (!ok && in.words) break;
            int v = f.unknown;
            bool known = false;
            for (std::size_t c = 0; c < f.choices.size() && !known; ++c)
                if (w == f.choices[c].word) { v = static_cast<int>(c); known = true; }
            if (f.needed && !known) return false;
            set_choice(f, p, v);
            break;
        }
        case Field::Type::Vector: {
            glm::vec3& v = *static_cast<glm::vec3*>(p);
            glm::vec3 got = v;
            int n = 0;
            while (n < 3 && in.number(got[n], f.must)) ++n;
            ok = n > 0;
            if (!f.whole) v = got;
            else if (n == 3) v = got;
            if (f.follow) for (int c = std::max(1, n); c < 3; ++c) v[c] = v.x;
            break;
        }
        case Field::Type::Color: {
            glm::vec4& v = *static_cast<glm::vec4*>(p);
            int n = 0;
            while (n < 4 && in.number(v[n], f.must)) ++n;
            ok = n > 0;
            break;
        }
        case Field::Type::Colors: {
            float c[4];
            int n = 0;
            while (n < 4 && in.number(c[n], false)) ++n;
            f.add_color(thing, c, n);
            ok = true;
            break;
        }
        case Field::Type::Struct: {
            const Fields& S = f.of();
            return read_values(S, 0, S.all.size(), p, in, word);
        }
        case Field::Type::List: break;
    }
    before = ok;
    if (f.also) f.also(thing);
    return ok || !f.needed;
}

inline bool read_values(const Fields& F, std::size_t first, std::size_t end, void* thing, Source& in, int word) {
    bool before = false;
    for (std::size_t i = first; i < end; ++i) {
        if (F.all[i].here && !F.all[i].here(thing, word)) continue;
        if (!read_field(F, i, thing, in, word, before)) return false;
    }
    return true;
}
/// The values right behind the word of a thing: entries without a word of their own.
inline std::size_t head_end(const Fields& F) {
    std::size_t n = 0;
    while (n < F.all.size() && F.all[n].line[0] == '\0') ++n;
    return n;
}
inline int word_index(const List& l, const std::string& word) {
    for (std::size_t i = 0; i < l.words.size(); ++i) if (word == l.words[i]) return static_cast<int>(i);
    return 0;
}
}  // namespace detail

// ---- a block as its lines ---------------------------------------------------------------------

/// A line of a block, or one word with its values of a line that has several.
struct Row {
    std::string indent, text, after;   // after: the comment behind it, and the end of the line
    int  group = -1;                   // which entry of its Fields it is about; -1: a comment, or nothing we know
    std::vector<Row> inside;           // what belongs to it
    bool parts = false;                // inside is on the same line
};
struct Block {
    Row head;                          // `weapon rifle`, with the lines of the block inside
    std::string end;                   // the line that ends it, as written
};

namespace detail {
inline Row row_of(const std::string& line, bool to_the_end) {
    Row r;
    std::size_t a = 0;
    while (a < line.size() && std::isspace(static_cast<unsigned char>(line[a])) && line[a] != '\r' && line[a] != '\n') ++a;
    std::size_t b = to_the_end ? line.find_last_not_of(" \t\r\n") + 1 : comment_at(line);
    b = std::max(a, b);
    r.indent = line.substr(0, a);
    r.text   = line.substr(a, b - a);
    r.after  = line.substr(b);
    return r;
}
inline bool is_text_line(const Fields& F, int group) {
    if (group < 0 || F.all[static_cast<std::size_t>(group)].comment_ends) return false;
    if (const auto& of = F.all[static_cast<std::size_t>(group)].list.of)
        for (const Field& f : of().all) if (f.line[0] == '\0' && f.type == Field::Type::Text) return true;
    for (std::size_t i = static_cast<std::size_t>(group), n = F.line_end(i); i < n; ++i)
        if (F.all[i].type == Field::Type::Text) return true;
    return false;
}
inline bool is_comment(const Row& r) { return r.text.empty() || r.text[0] == '#'; }

/// The lines of a block, each with those that belong to it.
inline std::vector<Row> rows_of_lines(const Fields& F, const std::vector<std::string>& lines) {
    std::vector<Row> out;
    int open = -1;                     // the line that the next ones are about
    const Field* list = nullptr;
    auto close = [&] {                 // comments above the next one are the next one's
        if (open < 0) return;
        std::vector<Row>& in = out[static_cast<std::size_t>(open)].inside;
        std::size_t n = in.size();
        while (n > 0 && is_comment(in[n - 1])) --n;
        out.insert(out.end(), std::make_move_iterator(in.begin() + static_cast<std::ptrdiff_t>(n)), std::make_move_iterator(in.end()));
        in.resize(n);
        open = -1;
    };
    for (const std::string& line : lines) {
        const std::string word = first_word(line);
        int  group = word.empty() || word[0] == '#' ? -1 : F.find(word);
        bool is_new = group >= 0 && F.all[static_cast<std::size_t>(group)].list.open, has_lines = false;
        if (is_new) {                  // whether it is one, and has lines of its own, its first one says
            const Field& f = F.all[static_cast<std::size_t>(group)];
            const Fields& One = f.list.of();
            const int w = word_index(f.list, word);
            Value probe(One);
            if (f.list.begin) f.list.begin(probe.get(), w);
            std::istringstream head(f.comment_ends ? line.substr(0, comment_at(line)) : line);
            std::string first;
            head >> first;
            Source in;
            in.line = &head;
            if (!read_values(One, 0, head_end(One), probe.get(), in, w)) { is_new = false; group = -1; }
            else has_lines = f.list.open(probe.get());
        }
        if (open >= 0 && !is_new && (group < 0 || list->list.encloses)) {
            const Fields& In = list->list.of();
            const int g = word.empty() || word[0] == '#' ? -1 : In.find(word);
            Row r = row_of(line, is_text_line(In, g));
            r.group = g;
            out[static_cast<std::size_t>(open)].inside.push_back(std::move(r));
            continue;
        }
        Row r = row_of(line, is_text_line(F, group));
        r.group = group;
        if (is_new) {
            close();
            list = &F.all[static_cast<std::size_t>(group)];
            out.push_back(std::move(r));
            if (has_lines) open = static_cast<int>(out.size()) - 1;
        } else if (open >= 0) {
            out.insert(out.begin() + open, std::move(r));      // about the whole thing: above it
            ++open;
        } else {
            out.push_back(std::move(r));
        }
    }
    close();
    return out;
}

inline std::vector<std::string> words_of(const std::string& text, bool until_comment) {
    std::vector<std::string> out;
    std::istringstream in(text);
    for (std::string w; in >> w;) {
        if (until_comment && w[0] == '#') break;
        out.push_back(std::move(w));
    }
    return out;
}

inline void read_rows(const Fields& F, std::vector<Row>& rows, void* thing);

/// A line like an effect's layer: a name, then words with their values. Each becomes
/// a row inside this one. The name may be missing; then the first or second of the
/// words has to come first.
inline void read_parts(const Fields& F, Row& row, void* thing) {
    const std::vector<std::string> words = words_of(row.text, true);
    const std::string line = row.text;
    std::vector<std::size_t> ends;     // where each word ends; before the first: 0
    for (std::size_t i = 0, at = 0; i < words.size(); ++i) ends.push_back(at = line.find(words[i], at) + words[i].size());
    Source in;
    in.words = &words;
    in.next  = 1;
    row.parts = true;
    if (const int heads = static_cast<int>(head_end(F)); heads > 0 && words.size() > 1) {
        float x = 0.0f;
        const int g = F.find(words[1]);
        if (!Source(in).number(x, false) && g != heads && g != heads + 1) {
            set_string(F.all[0], thing, words[1]);
            in.next = 2;
        }
    }
    row.text = line.substr(0, ends[in.next - 1]);
    while (in.next < words.size()) {
        const std::size_t from = in.next++;
        Row r;
        r.group = F.find(words[from]);
        if (r.group >= 0) {
            const std::size_t g = static_cast<std::size_t>(r.group);
            if (!read_values(F, g, F.line_end(g), thing, in, 0)) r.group = -1;
        }
        const std::size_t begin = line.find(words[from], ends[from - 1]);
        r.indent = line.substr(ends[from - 1], begin - ends[from - 1]);
        r.text   = line.substr(begin, ends[in.next - 1] - begin);
        row.inside.push_back(std::move(r));
    }
}

/// Reads one line into the thing. False: it does not count.
inline bool read_row(const Fields& F, Row& row, void* thing) {
    const std::size_t g = static_cast<std::size_t>(row.group);
    const Field& f = F.all[g];
    // (Only some lines end at a #. In the others it is a word, and has always been.)
    std::istringstream line(f.comment_ends ? row.text : row.text + row.after);
    std::string word;
    line >> word;
    Source in;
    in.line = &line;
    if (F.reads && F.reads(thing, f, line)) return true;
    if (f.type != Field::Type::List) return read_values(F, g, F.line_end(g), thing, in, 0);

    void* list = f.at(thing);
    const List& l = f.list;
    if (!l.of) {
        std::vector<std::string> words = words_of(row.text, true);
        words.erase(words.begin());
        if (!l.one_line) {
            words.resize(1);
            if (!(line >> words[0])) return false;
        }
        for (const std::string& w : words) *static_cast<std::string*>(l.insert(list, l.size(list))) = w;
        return true;
    }
    const Fields& One = l.of();
    const std::size_t n = l.size(list);
    void* one = l.insert(list, n);
    const int w = word_index(l, word);
    if (l.begin) l.begin(one, w);
    bool ok = true;
    if (l.parts) read_parts(One, row, one);
    else         ok = read_values(One, 0, head_end(One), one, in, w);
    if (ok && l.valid) ok = l.valid(one);
    if (!ok) { l.erase(list, n); return false; }
    if (!l.parts) read_rows(One, row.inside, one);
    if (One.finish) One.finish(one);
    return true;
}
inline void read_rows(const Fields& F, std::vector<Row>& rows, void* thing) {
    for (Row& r : rows)
        if (r.group >= 0 && !read_row(F, r, thing)) r.group = -1;
}

inline Value read_block(const Fields& F, const std::vector<std::string>& lines, Block* as_text = nullptr) {
    Value v(F);
    std::istringstream first(lines.front());
    std::string word;
    first >> word >> *F.id(v.get());
    if (F.id(v.get())->empty()) return {};
    if (F.begin) F.begin(v.get());
    const bool ended = lines.size() > 1 && first_word(lines.back()) == "end";
    Row head = row_of(lines.front(), false);
    head.inside = rows_of_lines(F, {lines.begin() + 1, lines.end() - (ended ? 1 : 0)});
    read_rows(F, head.inside, v.get());
    if (F.finish) F.finish(v.get());
    if (as_text) *as_text = {std::move(head), ended ? lines.back() : std::string()};
    return v;
}

/// An `effect` or `moveset` line stands in other blocks, too, where it only names one.
inline bool is_line_elsewhere(const std::string& word) { return word == "effect" || word == "moveset"; }
inline bool begins_any_block(const std::string& word) {
    for (const char* w : {"item", "weapon", "ability", "skill", "status", "perk", "enemy", "loot", "gamemode", "quest", "recipe", "shop", "building", "vehicle", "race_track", "faction", "board", "dialogue", "behavior"}) if (word == w) return true;
    return false;
}

/// Calls `fn` with the lines of each block of this kind, each line with its end. A block
/// ends at `end`, or where the next one begins.
template <class Fn> void for_each_block(const Fields& F, const std::string& text, Fn&& fn) {
    const std::string mine = F.word;
    std::vector<std::string> block;
    bool other = false;                // inside a block of another kind
    auto flush = [&] { if (!block.empty()) fn(block); block.clear(); };
    for (std::size_t at = 0, next; at < text.size(); at = next) {
        next = text.find('\n', at);
        next = next == std::string::npos ? text.size() : next + 1;
        std::string line = text.substr(at, next - at);
        const std::string word = first_word(line);
        if (word == mine && !(other && is_line_elsewhere(mine))) {
            flush();
            block.push_back(std::move(line));
        } else if (begins_any_block(word) || (word == "effect" && mine == "moveset")) {
            flush();
            other = mine != "effect" || (word != "status" && word != "perk");   // those two have no `effect` line
        } else if (block.empty()) {
            if (word == "end") other = false;
        } else {
            block.push_back(std::move(line));
            if (word == "end") flush();
        }
    }
    flush();
}
}  // namespace detail

/// All blocks of this kind in a text, in order. Other blocks are left alone.
template <class T> std::vector<T> read_blocks(const Fields& F, const std::string& text) {
    std::vector<T> out;
    detail::for_each_block(F, text, [&](const std::vector<std::string>& lines) {
        if (Value v = detail::read_block(F, lines)) out.push_back(std::move(*static_cast<T*>(v.get())));
    });
    return out;
}
/// The first block of this kind in a text; empty when none reads.
inline Value read_one(const Fields& F, const std::string& text) {
    Value out;
    detail::for_each_block(F, text, [&](const std::vector<std::string>& lines) { if (!out) out = detail::read_block(F, lines); });
    return out;
}

// ---- writing ---------------------------------------------------------------------------------

namespace detail {
inline std::string value_text(const Field& f, const void* thing) {
    const void* p = f.at ? at(f, thing) : nullptr;
    auto numbers = [](const float* v, int n) {
        std::string s;
        for (int i = 0; i < n; ++i) s += (i ? " " : "") + num(v[i]);
        return s;
    };
    switch (f.type) {
        case Field::Type::Number: return num(*static_cast<const float*>(p));
        case Field::Type::Whole: {
            const int v = *static_cast<const int*>(p);
            return f.special_word && v == f.special ? f.special_word : std::to_string(v);
        }
        case Field::Type::Switch: return *static_cast<const bool*>(p) == f.on && f.switch_word ? f.switch_word : "";
        case Field::Type::Word: {
            std::string s = get_string(f, thing);
            for (char& c : s) if (std::isspace(static_cast<unsigned char>(c))) c = '_';
            return s;
        }
        case Field::Type::Text: {
            std::string s = get_string(f, thing);
            for (char& c : s) if (c == '\n' || c == '\r') c = ' ';
            return trim(s);
        }
        case Field::Type::Choice: {
            const int v = get_choice(f, p);
            return v >= 0 && v < static_cast<int>(f.choices.size()) ? f.choices[static_cast<std::size_t>(v)].word : "";
        }
        case Field::Type::Vector: return numbers(&static_cast<const glm::vec3*>(p)->x, 3);
        case Field::Type::Color:  return numbers(&static_cast<const glm::vec4*>(p)->x, 4);
        default: return {};
    }
}
/// Would the value be another one if the line did not have it?
inline bool says_something(const Fields& F, std::size_t i, bool first, const void* thing, const void* fresh) {
    const Field& f = F.all[i];
    if (first) return value_text(f, thing) != value_text(f, fresh);
    if (f.left_out_is == Field::LeftOut::Value) return value_text(f, thing) != (f.type == Field::Type::Word ? std::string() : num(f.left_out_value));
    if (f.left_out_is == Field::LeftOut::AsBefore) return value_text(f, thing) != value_text(F.all[i - 1], thing);
    return value_text(f, thing) != value_text(f, fresh);
}

/// What a line says, without the spaces before it. Empty: there is nothing to say.
/// `forced`: say it all the same.
inline std::string line_text(const Fields& F, std::size_t first, std::size_t end, const char* word, int which,
                             const void* thing, const void* fresh, bool forced) {
    std::string out = word, more;
    bool any = false;
    for (std::size_t i = first; i < end; ++i) {
        const Field& f = F.all[i];
        if (f.here && !f.here(thing, which)) continue;
        if (f.type == Field::Type::Struct) {
            const Fields& S = f.of();
            const Value new_one(S);
            const std::string s = line_text(S, 0, S.all.size(), "", which, at(f, thing), new_one.get(), true);
            if (s.empty()) return {};
            out += more + s;
            more.clear();
            any = true;
            continue;
        }
        if (f.type == Field::Type::Switch && !f.switch_word) {       // the word itself says it
            const bool v = *static_cast<const bool*>(at(f, thing));
            if (v != f.on) return {};
            any = any || v != *static_cast<const bool*>(at(f, fresh)) || forced;
            continue;
        }
        const std::string v = value_text(f, thing);
        const bool says = says_something(F, i, i == first, thing, fresh);
        if (v.empty()) {
            if (f.needed) return {};
            if (f.type == Field::Type::Switch || f.skipped_when_empty) continue;
            if (f.type == Field::Type::Text && says) any = true;     // a line with nothing behind it
            break;
        }
        more += " " + v;
        if (says || f.always || f.needed || (f.with_line && any) || (forced && i == first)) {
            out += more;
            more.clear();
            any = true;
        }
    }
    return any ? out : std::string();
}

inline int which_word(const List& l, const void* one) { return l.word_of ? l.word_of(one) : 0; }

/// A new thing of this kind, as reading begins with it.
inline Value new_like(const Fields& F, const void* thing) {
    Value v(F);
    if (F.id) *F.id(v.get()) = *F.id(const_cast<void*>(thing));
    if (F.begin) F.begin(v.get());
    return v;
}

/// The lines of a thing. `there`: lines to write even when they say nothing new.
inline std::vector<Row> rows_of(const Fields& F, const void* thing, const void* fresh, const std::string& indent,
                                const std::string& line_end, const std::set<int>& there) {
    std::vector<Row> out;
    auto add = [&](std::string text, std::size_t g) -> Row& {
        Row r;
        r.indent = indent;
        r.text   = std::move(text);
        r.after  = line_end;
        r.group  = static_cast<int>(g);
        out.push_back(std::move(r));
        return out.back();
    };
    for (std::size_t g = head_end(F); g < F.all.size(); g = F.line_end(g)) {
        const Field& f = F.all[g];
        if (f.type == Field::Type::Colors) {
            for (const glm::vec4& c : f.get_colors(thing))
                add(std::string(f.line) + " " + num(c.r) + " " + num(c.g) + " " + num(c.b) + " " + num(c.a), g);
            continue;
        }
        if (f.type != Field::Type::List) {
            std::string s = line_text(F, g, F.line_end(g), f.line, 0, thing, fresh, there.count(static_cast<int>(g)) > 0);
            if (!s.empty()) add(std::move(s), g);
            continue;
        }
        const List& l = f.list;
        void* list = f.at(const_cast<void*>(thing));
        std::string all = f.line;
        for (std::size_t i = 0; i < l.size(list); ++i) {
            const void* one = l.at(list, i);
            if (!l.of) {
                const std::string& w = *static_cast<const std::string*>(one);
                if (w.empty()) continue;
                if (l.one_line) all += " " + w;
                else            add(std::string(f.line) + " " + w, g);
                continue;
            }
            const Fields& One = l.of();
            const int w = which_word(l, one);
            Value new_one(One);
            if (l.begin) l.begin(new_one.get(), w);
            std::string s = line_text(One, 0, head_end(One), l.words.empty() ? f.line : l.words[static_cast<std::size_t>(w)], w, one, new_one.get(), true);
            if (s.empty()) {
                if (One.all[0].needed) continue;
                s = l.words.empty() ? f.line : l.words[static_cast<std::size_t>(w)];
            }
            Row& r = add(std::move(s), g);
            std::set<int> first_part;
            if (l.parts && get_string(One.all[0], one).empty()) first_part.insert(static_cast<int>(head_end(One)));
            if (l.open && l.open(one)) {                       // what its own line has said already
                std::istringstream line(s);
                std::string begins;
                line >> begins;
                Source in;
                in.line = &line;
                read_values(One, 0, head_end(One), new_one.get(), in, w);
            }
            if (l.parts || (l.open && l.open(one)))
                r.inside = rows_of(One, one, new_one.get(), l.parts ? " " : indent + "  ", l.parts ? "" : line_end, first_part);
            r.parts = l.parts;
        }
        if (l.one_line && all != f.line) add(std::move(all), g);
    }
    return out;
}

inline void print(const Row& r, std::string& out) {
    out += r.indent + r.text;
    if (!r.parts) out += r.after;
    for (const Row& in : r.inside) print(in, out);
    if (r.parts) out += r.after;
}
inline bool says_the_same(const Row& a, const Row& b) {
    return a.text == b.text && std::equal(a.inside.begin(), a.inside.end(), b.inside.begin(), b.inside.end(), says_the_same);
}

/// `have`, the lines of `was` as they are written, made to say what `now` is. Lines that
/// say the same stay as they are; a changed one keeps its place and its comment.
inline std::vector<Row> changed_rows(const Fields& F, std::vector<Row> have, const void* was, const void* now, const void* fresh_was,
                                     const void* fresh_now, std::string indent, const std::string& line_end) {
    std::set<int> there;
    const bool parts = indent == " ";    // on one line, a new one stands behind one space
    for (const Row& r : have)
        if (r.group >= 0) {
            if (F.all[static_cast<std::size_t>(r.group)].type != Field::Type::List) there.insert(r.group);
            if (!parts) indent = r.indent;
        }
    const std::vector<Row> before = rows_of(F, was, fresh_was, indent, line_end, there), after = rows_of(F, now, fresh_now, indent, line_end, there);
    for (std::size_t g = head_end(F); g < F.all.size(); g = F.line_end(g)) {
        const Field& f = F.all[g];
        const int group = static_cast<int>(g);
        std::vector<std::size_t> places;
        std::vector<const Row*> a, b;
        for (std::size_t i = 0; i < have.size(); ++i) if (have[i].group == group) places.push_back(i);
        for (const Row& r : before) if (r.group == group) a.push_back(&r);
        for (const Row& r : after)  if (r.group == group) b.push_back(&r);
        if (std::equal(a.begin(), a.end(), b.begin(), b.end(), [](const Row* x, const Row* y) { return says_the_same(*x, *y); })) continue;

        std::vector<Row> put;
        const bool several = (f.type == Field::Type::List && !f.list.one_line) || f.type == Field::Type::Colors;
        const bool paired  = several && places.size() == a.size();
        std::vector<int> from(b.size(), -1);              // which line of before it was
        std::vector<char> used(a.size(), 0);
        if (paired) {
            for (std::size_t n = 0; n < b.size(); ++n) {      // the ones that say the same, wherever they are now
                auto take = [&](std::size_t i) { if (from[n] < 0 && !used[i] && says_the_same(*a[i], *b[n])) { from[n] = static_cast<int>(i); used[i] = 1; } };
                if (n < a.size()) take(n);
                for (std::size_t i = 0; i < a.size(); ++i) take(i);
            }
            std::size_t i = 0;                                // the others, in order
            for (std::size_t n = 0; n < b.size(); ++n) {
                while (i < a.size() && used[i]) ++i;
                if (from[n] >= 0 || i == a.size()) continue;
                from[n] = static_cast<int>(i);
                used[i] = 1;
            }
        }
        for (std::size_t n = 0; n < b.size(); ++n) {
            Row r = *b[n];
            const Row* old = from[n] >= 0 ? &have[places[static_cast<std::size_t>(from[n])]] : !several && !places.empty() ? &have[places.back()] : nullptr;
            if (old && from[n] >= 0 && says_the_same(*a[static_cast<std::size_t>(from[n])], *b[n])) { put.push_back(*old); continue; }
            if (old) {
                r.indent = old->indent;
                r.after  = old->after;
                if (f.list.of && from[n] >= 0) {
                    const Fields& One = f.list.of();
                    const void* x = f.list.at(f.at(const_cast<void*>(was)), static_cast<std::size_t>(from[n]));
                    const void* y = f.list.at(f.at(const_cast<void*>(now)), n);
                    Value fresh_x(One), fresh_y(One);
                    if (f.list.begin) { f.list.begin(fresh_x.get(), which_word(f.list, x)); f.list.begin(fresh_y.get(), which_word(f.list, y)); }
                    r.inside = changed_rows(One, old->inside, x, y, fresh_x.get(), fresh_y.get(), r.parts ? " " : r.indent + "  ", r.parts ? "" : line_end);
                }
            }
            put.push_back(std::move(r));
        }

        std::size_t place = 0;
        if (!places.empty()) place = places.front();
        else {                                                // behind the line that is written before it
            int best = -1;
            for (std::size_t i = 0; i < have.size(); ++i)
                if (have[i].group >= 0 && have[i].group < group && have[i].group >= best) { best = have[i].group; place = i + 1; }
            if (place > 0 && !have[place - 1].parts && !have[place - 1].after.ends_with('\n') && !line_end.empty()) have[place - 1].after += line_end;
        }
        std::vector<Row> out;
        std::size_t next = 0;
        for (std::size_t i = 0; i <= have.size(); ++i) {
            const bool mine = i < have.size() && have[i].group == group;
            const bool last = places.empty() ? i == place : i == places.back();
            if (mine && several && next < put.size()) out.push_back(std::move(put[next++]));
            if (last) while (next < put.size()) out.push_back(std::move(put[next++]));
            if (i < have.size() && !mine) out.push_back(std::move(have[i]));
        }
        have = std::move(out);
    }
    return have;
}

/// Comments behind a line go above it (a word that is missing there would be read from them).
inline void lift_comments(std::vector<Row>& rows, const std::string& line_end) {
    for (std::size_t i = 0; i < rows.size(); ++i) {
        if (!rows[i].parts) lift_comments(rows[i].inside, line_end);
        const std::string comment = trim(rows[i].after);
        if (rows[i].group < 0 || comment.empty()) continue;
        Row above;
        above.indent = rows[i].indent;
        above.text   = comment;
        above.after  = line_end;
        rows[i].after = line_end;
        rows.insert(rows.begin() + static_cast<std::ptrdiff_t>(i++), std::move(above));
    }
}
inline std::string print(const Block& b) {
    std::string s;
    print(b.head, s);
    return s + b.end;
}
}  // namespace detail

/// A block of its own for this thing.
inline std::string block_text(const Fields& F, const void* thing, const std::string& line_end = "\n") {
    const Value fresh = detail::new_like(F, thing);
    Block b;
    b.head.text   = std::string(F.word) + " " + *F.id(const_cast<void*>(thing));
    b.head.after  = line_end;
    b.head.inside = detail::rows_of(F, thing, fresh.get(), "  ", line_end, {});
    b.end = "end" + line_end;
    return detail::print(b);
}

/// The block `text`, which says `was`, changed to say `now`. What did not change stays as
/// it is written.
inline std::string change_block(const std::string& text, const Value& was, const Value& now) {
    if (was == now) return text;
    const Fields& F = now.fields();
    const std::string line_end = text.find("\r\n") != std::string::npos ? "\r\n" : "\n";
    std::vector<std::string> lines;
    detail::for_each_block(F, text, [&](const std::vector<std::string>& l) { if (lines.empty()) lines = l; });
    if (lines.empty()) return block_text(F, now.get(), line_end);
    Block b;
    if (!detail::read_block(F, lines, &b)) return block_text(F, now.get(), line_end);
    const auto right = [&](const std::string& s) { return read_one(F, s) == now; };

    const std::string old_id = *F.id(const_cast<void*>(was.get())), id = *F.id(const_cast<void*>(now.get()));
    if (id != old_id) b.head.text.replace(b.head.text.rfind(old_id), old_id.size(), id);
    if (b.end.empty()) {                                      // one that the next block ended
        if (!lines.back().ends_with('\n')) (b.head.inside.empty() ? b.head : b.head.inside.back()).after += line_end;
        b.end = "end" + line_end;
    }
    std::vector<Row> as_written = b.head.inside;
    const Value fresh_was = detail::new_like(F, was.get()), fresh_now = detail::new_like(F, now.get());
    b.head.inside = detail::changed_rows(F, std::move(b.head.inside), was.get(), now.get(), fresh_was.get(), fresh_now.get(), "  ", line_end);
    const std::string changed = detail::print(b);
    if (right(changed)) return changed;
    detail::lift_comments(b.head.inside, line_end);
    if (std::string s = detail::print(b); right(s)) return s;

    // Lines that only make sense in another order: written anew, with the comments and what is not known on top.
    std::vector<Row> kept;
    std::function<void(std::vector<Row>&)> keep = [&](std::vector<Row>& rows) {
        for (Row& r : rows) {
            if (r.group >= 0) { if (!r.parts) keep(r.inside); continue; }
            if (r.text.empty()) continue;
            if (!r.after.ends_with('\n')) r.after += line_end;
            kept.push_back(r);
        }
    };
    detail::lift_comments(as_written, line_end);
    keep(as_written);
    std::vector<Row> fresh = detail::rows_of(F, now.get(), fresh_now.get(), "  ", line_end, {});
    kept.insert(kept.end(), fresh.begin(), fresh.end());
    b.head.inside = std::move(kept);
    if (std::string s = detail::print(b); right(s)) return s;
    return changed;
}

// ---- names of other things --------------------------------------------------------------------

/// Calls `fn(field, name)` for every name a thing uses, also in what it holds.
template <class Fn> void for_each_name(const Fields& F, const void* thing, const Fn& fn, int word = 0) {
    for (const Field& f : F.all) {
        if (f.here && !f.here(thing, word)) continue;
        if (f.type == Field::Type::Struct) { for_each_name(f.of(), at(f, thing), fn, word); continue; }
        if (f.type == Field::Type::List) {
            void* list = f.at(const_cast<void*>(thing));
            for (std::size_t i = 0; i < f.list.size(list); ++i) {
                const void* one = f.list.at(list, i);
                if (f.list.of) for_each_name(f.list.of(), one, fn, detail::which_word(f.list, one));
                else if (f.names_a) fn(f, *static_cast<const std::string*>(one));
            }
            continue;
        }
        if (!f.names_a || (f.type != Field::Type::Word && f.type != Field::Type::Text)) continue;
        if (const std::string s = get_string(f, thing); !s.empty()) fn(f, s);
    }
}

}  // namespace schizo::def

namespace schizo::ecs {
/// Another number each time the definitions are read: what was taken from one before that
/// may be out of date.
inline std::uint32_t& definitions_version() { static std::uint32_t v = 1; return v; }
}  // namespace schizo::ecs
