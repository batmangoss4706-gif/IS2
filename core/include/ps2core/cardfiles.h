// What is on a memory card: the saves with their names and icons, moving them between cards, and card images and
// single saves (.psu) from elsewhere. A card is a folder (memcard.h), next to it perhaps a whole card as one file
// (rawcard.h) for games with a card driver of their own.
#pragma once
#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace ps2 {

struct CardSave {
    std::string folder;                         // its name on the card: "BASLUS-21355MC3"
    std::string title;                          // from icon.sys, in Shift-JIS; the second line starts at `line`
    uint32_t line = 0;
    std::string icon;                           // the file with its 3D icon
    uint64_t bytes = 0;
    int files = 0;
    int64_t modified = 0;                       // seconds since 1970
    bool raw = false;                           // it is in the card file, not in the folder
    std::string serial() const;                 // "SLUS-21355", as far as the folder's name tells
};

// One file or folder of a save, wherever it comes from.
struct SaveFile { std::string name; std::vector<uint8_t> data; int64_t modified = 0; };
struct WholeSave { std::string folder; int64_t modified = 0; std::vector<SaveFile> files; };

// The saves on a card (its folder on the host), the newest first.
std::vector<CardSave> listSaves(const std::string& card);
bool readSave(const std::string& card, const CardSave& save, WholeSave* out);
// Puts one on a card, in place of one with the same name.
bool writeSave(const std::string& card, const WholeSave& save, std::string* why);
bool removeSave(const std::string& card, const std::string& folder);

// .psu: a single save as other programs exchange them.
std::vector<uint8_t> toPsu(const WholeSave& save);
bool fromPsu(const std::vector<uint8_t>& file, WholeSave* out);
// A whole card in one file (8 MB and up, with or without the spare bytes): everything on it.
bool fromCardImage(const std::vector<uint8_t>& image, std::vector<WholeSave>* out);
// Either of them, whatever the file is.
bool savesInFile(const std::string& path, std::vector<WholeSave>* out, std::string* why);

// The 3D icon of a save.
struct SaveIcon {
    struct Vertex { float n[3], uv[2], rgb[3]; };
    int shapes = 0;                             // the same corners in several positions, gone through one after the other
    std::vector<Vertex> corners;                // three for each triangle
    std::vector<float> places;                  // shapes x corners x 3
    std::vector<uint32_t> texture;              // 128 x 128 RGBA, or empty
    float seconds = 0;                          // one time through the shapes
    // From icon.sys: three lights and what comes from everywhere.
    std::array<std::array<float, 3>, 3> direction{}, colour{};
    std::array<float, 3> ambient{};
};
bool parseIcon(const std::vector<uint8_t>& icn, const std::vector<uint8_t>& iconSys, SaveIcon* out);
// Draws it turned by `yaw` (radians), at `at` (0-1) of its movement: size x size RGBA, see-through around it.
std::vector<uint32_t> drawIcon(const SaveIcon& icon, int size, float yaw, float at);

} // namespace ps2
