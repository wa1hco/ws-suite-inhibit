#ifndef CW_MORSE_TABLE_HPP
#define CW_MORSE_TABLE_HPP

#include <array>
#include <string>
#include <unordered_map>
#include <vector>

namespace Cw {

struct MorseSymbol {
    std::string representation;
    std::vector<float> weights;
};

const std::vector<MorseSymbol>& get_morse_table();

const std::unordered_map<std::string, std::string>& get_encode_map();
const std::unordered_map<std::string, std::string>& get_decode_map();

inline std::string encode_char(char c) {
    std::string s(1, std::toupper(c));
    auto it = get_encode_map().find(s);
    if (it != get_encode_map().end()) return it->second;
    return "";
}

// Letters outside ASCII, as UTF-8 (the Tx text is a QString::toStdString()):
// returns the Morse code and the number of bytes the letter takes, or 0.
// N6NU, 2026-11-12 (OH2GQC: A/O-umlaut and A-ring could not be sent).
inline size_t encode_utf8_letter(const std::string& text, size_t i, std::string& morse) {
    if (i + 1 >= text.size() || static_cast<unsigned char>(text[i]) != 0xC3) return 0;
    switch (static_cast<unsigned char>(text[i + 1])) {
    case 0x84: case 0xA4: morse = ".-.-";  return 2;   // Ä ä
    case 0x96: case 0xB6: morse = "---.";  return 2;   // Ö ö
    case 0x85: case 0xA5: morse = ".--.-"; return 2;   // Å å
    case 0x9C: case 0xBC: morse = "..--";  return 2;   // Ü ü
    case 0x9F:            morse = "...--.."; return 2; // ß (German Morse; Uwe, 2026-11-15)
    default: return 0;
    }
}

inline std::string encode_string(const std::string& text) {
    std::string result;
    for (size_t i = 0; i < text.size(); ++i) {
        std::string letter;
        if (size_t const bytes = encode_utf8_letter(text, i, letter)) {
            if (!result.empty()) result += " ";
            result += letter;
            i += bytes - 1;
            continue;
        }
        if (text[i] == '<') {
            size_t end = text.find('>', i);
            if (end != std::string::npos) {
                std::string prosign = text.substr(i, end - i + 1);
                auto it = get_encode_map().find(prosign);
                if (it != get_encode_map().end()) {
                    if (!result.empty()) result += " ";
                    result += it->second;
                    i = end;
                    continue;
                }
            }
        }
        std::string morse = encode_char(text[i]);
        if (!morse.empty()) {
            if (!result.empty()) result += " ";
            result += morse;
        }
    }
    return result;
}

inline std::string decode_morse(const std::string& morse_pattern) {
    auto it = get_decode_map().find(morse_pattern);
    if (it != get_decode_map().end()) return it->second;
    return "?";
}

} // namespace Cw

#endif // CW_MORSE_TABLE_HPP