// TornadoXP weather radio - warning text -> what the voice reads (port of voicetest/nwr_script.py).
//
// Drops the coded parts (WMO header, UGC and VTEC lines, LAT...LON, TIME...MOT...LOC, tag block, $$), keeps the
// readable body, and spells out what a voice would trip on: times with time zones, state abbreviations, mph,
// "...HEADLINE..." blocks, "..." line ends, ALL CAPS words, short codes ("RDU" -> "R D U").
#include "nwr_radio.h"

#include <cctype>
#include <map>
#include <regex>
#include <set>

namespace nwr {

namespace {
const std::map<std::string, std::string> kZones = {
    {"CDT", "Central Daylight Time"}, {"CST", "Central Standard Time"}, {"EDT", "Eastern Daylight Time"},
    {"EST", "Eastern Standard Time"}, {"MDT", "Mountain Daylight Time"}, {"MST", "Mountain Standard Time"},
    {"PDT", "Pacific Daylight Time"}, {"PST", "Pacific Standard Time"}};
const std::map<std::string, std::string> kStates = {
    {"AL", "Alabama"}, {"AR", "Arkansas"}, {"IA", "Iowa"}, {"IL", "Illinois"}, {"IN", "Indiana"}, {"KS", "Kansas"},
    {"KY", "Kentucky"}, {"LA", "Louisiana"}, {"MI", "Michigan"}, {"MN", "Minnesota"}, {"MO", "Missouri"},
    {"MS", "Mississippi"}, {"ND", "North Dakota"}, {"OK", "Oklahoma"}, {"SD", "South Dakota"},  // no NE: "moving NE" is a direction
    {"TN", "Tennessee"}, {"TX", "Texas"}, {"WI", "Wisconsin"}, {"GA", "Georgia"}, {"OH", "Ohio"}, {"CO", "Colorado"},
    {"NC", "North Carolina"}, {"SC", "South Carolina"}, {"VA", "Virginia"}, {"FL", "Florida"}, {"PA", "Pennsylvania"},
    {"NY", "New York"}, {"MD", "Maryland"}, {"WV", "West Virginia"}, {"NM", "New Mexico"}, {"WY", "Wyoming"},
    {"MT", "Montana"}};
const std::set<std::string> kKeepCaps = {"NOAA", "US", "I"};
// short ALL CAPS words that are words, not codes to spell out
const std::set<std::string> kShortWords = {
    "NOW", "THE", "AND", "FOR", "ARE", "YOU", "NOT", "ALL", "OUT", "OFF", "GET", "MAY", "CAN", "HAS", "WAS", "ITS",
    "IN",  "ON",  "AT",  "TO",  "OF",  "OR",  "BE",  "IS",  "IT",  "AN",  "AS",  "BY",  "IF",  "NO",  "DO",  "GO",
    "UP",  "SO",  "WE",  "MPH", "BIG", "TOP", "WAY", "NEW", "ONE", "TWO", "SIX", "TEN"};

// regex replace with a function per match
template <class F>
std::string ReplaceFn(const std::string& s, const std::regex& re, F f) {
    std::string out;
    size_t last = 0;
    for (auto it = std::sregex_iterator(s.begin(), s.end(), re); it != std::sregex_iterator(); ++it) {
        out.append(s, last, size_t(it->position()) - last);
        out += f(*it);
        last = size_t(it->position() + it->length());
    }
    out.append(s, last, std::string::npos);
    return out;
}

std::string Lower(std::string s) {
    for (char& c : s) c = char(std::tolower(static_cast<unsigned char>(c)));
    return s;
}
std::string Capitalize(const std::string& s) {  // Python str.capitalize
    std::string r = Lower(s);
    if (!r.empty()) r[0] = char(std::toupper(static_cast<unsigned char>(r[0])));
    return r;
}
std::string Collapse(const std::string& s) { return std::regex_replace(s, std::regex(R"(\s+)"), " "); }
std::string Trim(const std::string& s) {
    const size_t a = s.find_first_not_of(" \t\n"), b = s.find_last_not_of(" \t\n");
    return a == std::string::npos ? std::string() : s.substr(a, b - a + 1);
}
std::string Replace(std::string s, const std::string& a, const std::string& b) {
    for (size_t p = s.find(a); p != std::string::npos; p = s.find(a, p + b.size())) s.replace(p, a.size(), b);
    return s;
}

// "1212 PM EDT" -> "12 12 P M, Eastern Daylight Time"; "100 PM" -> "1 P M"; "1205" -> "12 oh 5"
std::string SayTime(const std::smatch& m) {
    const std::string hhmm = m[1].str();
    const int h = std::stoi(hhmm.substr(0, hhmm.size() - 2)), mi = std::stoi(hhmm.substr(hhmm.size() - 2));
    std::string t = std::to_string(h);
    if (mi > 0) t += mi < 10 ? " oh " + std::to_string(mi) : " " + std::to_string(mi);
    auto z = kZones.find(m[3].str());
    return t + " " + m[2].str() + " M, " + (z != kZones.end() ? z->second : m[3].str());
}
std::string Upper(std::string s) {
    for (char& c : s) c = char(std::toupper(static_cast<unsigned char>(c)));
    return s;
}

// Products before about 2016 are ALL CAPS (El Reno 2013). Everything below expects the mixed case of today's
// products ("The National Weather Service" starts the body, "1212 PM EDT", "LAT...LON"); in caps none of it matched
// and the radio read the coded header too, and spelled short words out ("E L Reno", "S E E"). So an all-caps
// product is first turned into mixed case: lower case, with the markers and sentence starts put back.
std::string FromAllCaps(const std::string& t) {
    size_t letters = 0, lower = 0;
    for (char c : t)
        if (std::isalpha(static_cast<unsigned char>(c))) ++letters, lower += std::islower(static_cast<unsigned char>(c)) ? 1 : 0;
    if (letters < 100 || lower * 50 > letters) return t;  // mixed case already
    std::string s = Lower(t);
    s = std::regex_replace(s, std::regex(R"(national weather service)"), "National Weather Service");
    // the office line: "NATIONAL WEATHER SERVICE NORMAN OK" -> "National Weather Service Norman OK"
    s = ReplaceFn(s, std::regex(R"(\nNational Weather Service ([a-z][a-z /]*?)( [a-z]{2})?\n)"), [](const std::smatch& m) {
        std::string name = m[1].str();
        for (size_t i = 0; i < name.size(); ++i)
            if (i == 0 || name[i - 1] == ' ' || name[i - 1] == '/') name[i] = char(std::toupper(static_cast<unsigned char>(name[i])));
        return "\nNational Weather Service " + name + Upper(m[2].str()) + "\n";
    });
    s = ReplaceFn(s, std::regex(R"(\b(\d{3,4}) (am|pm) (cdt|cst|edt|est|mdt|mst|pdt|pst)\b)"),
                  [](const std::smatch& m) { return Upper(m[0].str()); });
    for (const char* k : {"lat...lon", "time...mot...loc", "precautionary/preparedness actions...", "hazard...", "source...",
                          "impact..."})
        s = Replace(s, k, Upper(k));
    // sentence starts: the text's first letter, after a full stop, a blank line or a bullet
    // (no "^" in the pattern: this regex library also matches it after every line break, capitalising mid-sentence)
    s = ReplaceFn(s, std::regex(R"(([.!?][ \t]+|\n[ \t]*\n[ \t]*|\n\* |\n\.\.\.)([a-z]))"),
                  [](const std::smatch& m) { return m[1].str() + Upper(m[2].str()); });
    const size_t first = s.find_first_of("abcdefghijklmnopqrstuvwxyz");
    if (first != std::string::npos && s.find_first_not_of(" \n", 0) == first) s[first] = char(std::toupper(static_cast<unsigned char>(s[first])));
    return s;
}
}  // namespace

std::string Script(const std::string& productText) {
    std::string text = Replace(Replace(productText, "\r", ""), "\xC2\xA0", " ");  // pasted web text: no-break spaces
    text = Replace(text, "\t", " ");
    text = std::regex_replace(text, std::regex(R"([ ]+\n)"), "\n");  // "        \n" blank lines end headlines too (2013)
    text = FromAllCaps(text);
    // office, from a "National Weather Service La Crosse WI" line
    std::string office;
    {
        static const std::regex re(R"(National Weather Service (.+?)( [A-Z]{2})?)");
        size_t p = 0;
        while (p <= text.size()) {
            const size_t e = text.find('\n', p);
            const std::string ln = Trim(text.substr(p, e == std::string::npos ? std::string::npos : e - p));
            std::smatch m;
            if (std::regex_match(ln, m, re)) {
                office = m[1].str();
                // "Chicago/Romeoville", "Quad Cities IA/IL": read as the first name
                office = std::regex_replace(office.substr(0, office.find('/')), std::regex(R"( [A-Z]{2}$)"), "");
                break;
            }
            if (e == std::string::npos) break;
            p = e + 1;
        }
    }
    std::string body = ReplaceFn(text, std::regex(R"(\b(\d{3,4}) (A|P)M (CDT|CST|EDT|EST|MDT|MST|PDT|PST)\b)"), SayTime);
    // offices on a time zone line: "915 PM CDT/815 PM MDT/" -> "..., Central Daylight Time, 8 15 P M, Mountain ..."
    body = std::regex_replace(body, std::regex(R"((Time)/(?=\s*\d))"), "$1, ");
    body = std::regex_replace(body, std::regex(R"((Time)/)"), "$1");
    // body: from the first "..." headline or "The National Weather Service" sentence, to the tag block
    size_t start = std::string::npos;
    for (size_t i : {body.find("\n..."), body.find("The National Weather Service")})
        if (i != std::string::npos && (start == std::string::npos || i < start)) start = i;
    body = body.substr(start == std::string::npos ? 0 : start);
    for (const char* stop : {"\n&&", "\nLAT...LON", "\n$$"}) {
        const size_t i = body.find(stop);
        if (i != std::string::npos) body = body.substr(0, i);
    }
    // phone numbers are never read (user 2026-12-05), with their lead-in: "...to the National Weather Service by
    // calling toll free at 1...8 6 6...2 1 5...4 3 2 4." -> "...to the National Weather Service."
    // Any format: 1-866-215-4324, (866) 215-4324, 866.215.4324, digits spaced or split by "..."
    {
        static const std::string sep = R"([\s.\-]+)";
        static const std::string phone = R"((?:\b1)" + sep + R"()?\(?\d(?: ?\d){2}\)?)" + sep + R"(\d(?: ?\d){2})" + sep +
                                         R"(\d(?: ?\d){3}\b)";
        // each number -> a marker; "by calling ... <number>" ending a sentence is trimmed off; any other sentence
        // with a number in it is dropped whole (removing just the number leaves "Or call now." -> "Or now.")
        static const std::regex num(phone);
        static const std::regex lead(R"(,?\s*(?:by\s+)?(?:calling|call|phone|dial)\s+(?:us\s+)?(?:toll[\s-]*free\s+)?(?:at\s+)?\x01(?=\s*\.))",
                                     std::regex::icase);
        static const std::regex sentence(R"([^.\x01]*\x01[^.]*\.?[ \t]*)");
        body = std::regex_replace(body, num, "\x01");
        body = std::regex_replace(body, lead, "");
        body = std::regex_replace(body, sentence, " ");
    }
    // "...A TORNADO WARNING REMAINS IN EFFECT UNTIL 345 PM CDT FOR CENTRAL\nWINONA...EASTERN BUFFALO..." blocks
    body = ReplaceFn("\n" + body, std::regex(R"(\n\.\.\.([\s\S]*?)\.\.\.\n\n)"), [](const std::smatch& m) {
        return "\n" + Capitalize(Trim(Replace(Collapse(m[1].str()), "...", ", "))) + ".\n\n";
    });
    body = Replace(body, "PRECAUTIONARY/PREPAREDNESS ACTIONS...", "");
    // "..." at a line end: after a lead-in word it runs on ("will be near...\n Winona"), before "* Until" it
    // continues the sentence, at a paragraph end it ends the sentence, inside a list it is a pause
    body = std::regex_replace(body, std::regex(R"(\b(for|near|include|includes)\.\.\.[ \t]*\n)", std::regex::icase), "$1 ");
    body = std::regex_replace(body, std::regex(R"(\.\.\.[ \t]*\n[ \t]*\n\* Until)"), ",\nuntil");
    body = std::regex_replace(body, std::regex(R"(\.\.\.[ \t]*\n[ \t]*\n)"), ".\n\n");
    body = std::regex_replace(body, std::regex(R"(\.\.\.[ \t]*\n)"), ",\n");
    body = std::regex_replace(body, std::regex(R"(\n\* )"), "\n");  // warning bullets
    body = ReplaceFn(body, std::regex(R"((HAZARD|SOURCE|IMPACT)\.\.\.)"),
                     [](const std::smatch& m) { return Capitalize(m[1].str()) + ": "; });
    body = Collapse(body);  // unwrap
    body = Replace(body, "...", ", ");
    body = std::regex_replace(body, std::regex(R"(\bmph\b)"), "miles per hour");
    // office names with a slash: "in Chicago/Romeoville has", "in Quad Cities IA/IL." -> "in Chicago has", "in Quad Cities."
    body = std::regex_replace(body, std::regex(R"(\b(National Weather Service in [^./]+?)(?: [A-Z]{2})?/[^.]*?(?=( has| is|\.)))"), "$1");
    body = std::regex_replace(body, std::regex(R"(\bweather\.gov/\w+)"), "weather dot gov");
    {
        std::string alt;
        for (const auto& kv : kStates) alt += (alt.empty() ? "" : "|") + kv.first;
        body = ReplaceFn(body, std::regex(R"(\b([A-Z][a-z]+(?: [A-Z][a-z]+)*) ()" + alt + R"()\b)"),
                         [](const std::smatch& m) { return m[1].str() + ", " + kStates.at(m[2].str()); });
    }
    // ALL CAPS words are read as words; short codes are spelled out
    body = ReplaceFn(body, std::regex(R"(\b[A-Z][A-Z]+\b)"), [](const std::smatch& m) {
        const std::string w = m[0].str();
        if (kKeepCaps.count(w)) return w;
        if (w.size() <= 3 && !kShortWords.count(w)) {  // "RDU" -> "R D U"
            std::string s;
            for (char c : w) s += (s.empty() ? "" : " ") + std::string(1, c);
            return s;
        }
        return Capitalize(w);
    });
    // "TAKE COVER NOW!" came out as "Take Cover Now!": title case and "!" give it an odd, flat-ended emphasis;
    // as a plain sentence the voice ends it with a normal fall. "!" elsewhere reads the same way: a full stop.
    body = std::regex_replace(body, std::regex(R"(\bTake Cover Now\b)", std::regex::icase), "Take cover now");
    body = std::regex_replace(body, std::regex(R"(!+)"), ".");
    body = std::regex_replace(body, std::regex(R"(\s+([,.]))"), "$1");
    body = Trim(Collapse(body));
    if (body.rfind("The National Weather Service", 0) == 0) return body;  // the product already says who issued it
    return "Here is a statement from the National Weather Service" + (office.empty() ? "" : " in " + office) + ". " + body;
}

}  // namespace nwr
