// Where the models, pictures and sounds of a project come from, and under which licence.
//
// One text file of the project, config/credits.txt, with one line for a file or for a whole
// folder, so it goes to everybody with the project and Git can bring two versions together:
//
//   assets/models/trees/ | CC0 1.0 | Kenney, https://kenney.nl
//   assets/sky/noon.hdr | CC BY 4.0 | Jane Roe, https://example.org/noon
//   assets/models/hero.glb | Own work |
//
// The editor asks for it when a file is dropped on the window, the export writes CREDITS.txt from
// it and says what is missing. Standard library only; tested by tools/credits_check.
#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace gws::assets {

inline constexpr const char* kCreditsFile = "config/credits.txt";
inline constexpr const char* kOwnWork     = "Own work";

struct Licence {
    const char* name;
    const char* url;             // the whole text; "" = none
    bool        name_the_maker;  // it asks for the maker's name
    bool        not_for_sale;    // not in a game that earns money
};
/// The ones to choose from. Any other text is a licence as well.
const std::vector<Licence>& known_licences();
/// One of the above by its name (case does not matter); null for another text.
const Licence* known_licence(const std::string& name);

struct Credit {
    std::string path;      // from the project's folder, '/'; a folder ends with '/'
    std::string licence;
    std::string from;      // who made it, and where it was found
};

class Credits {
public:
    /// An empty one when the project has none yet.
    static Credits read(const std::filesystem::path& project);
    /// Writes only when it is different from what is there. False: it could not be written.
    bool write(const std::filesystem::path& project) const;

    static Credits from_text(const std::string& text);
    std::string    to_text() const;

    /// What is said for this file: its own line, or that of the nearest folder above it. Null: nothing.
    const Credit* of(const std::string& file) const;
    /// Nothing in licence and from takes the line away.
    void set(Credit c);
    /// A file or folder has another place now (`folder`: what is below it as well), or there is a
    /// copy of it. What was said for it is true there too. True when something changed.
    bool moved(const std::string& from, const std::string& to, bool folder);
    bool copied(const std::string& from, const std::string& to, bool folder);

    const std::vector<Credit>& all() const { return lines_; }

private:
    bool follow(const std::string& from, const std::string& to, bool folder, bool keep);
    std::vector<Credit>      lines_;    // in the order of their paths
    std::vector<std::string> other_;    // lines that are none (notes): kept
};

/// Files of these kinds come from somewhere: models, pictures, sounds, fonts.
bool has_a_maker(const std::string& file);

struct CreditReport {
    struct Used { Credit credit; int files = 0; };
    std::vector<Used>        used;          // said for at least one file; without own work
    std::vector<std::string> nothing_said;  // files
    std::vector<std::string> no_maker;      // files whose licence asks for a name, and there is none
    std::vector<std::string> not_for_sale;  // files
};
CreditReport credit_report(const Credits& c, const std::vector<std::string>& files);

/// CREDITS.txt of a finished game; empty when there is nobody to name.
std::string credits_text(const std::string& title, const CreditReport& r);
/// What the export says about the gaps, a sentence each.
std::vector<std::string> credit_warnings(const CreditReport& r);

/// For the Asset Browser: a file or folder of the project (absolute paths) was moved or copied.
void credits_follow(const std::filesystem::path& project, const std::filesystem::path& from,
                    const std::filesystem::path& to, bool copy);

}  // namespace gws::assets
