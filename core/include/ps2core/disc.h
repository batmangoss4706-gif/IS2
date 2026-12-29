// Game disc access: a sector reader for disc images, and an ISO9660 file system on top.
//
// The image is streamed from storage a sector at a time, so a 4 GB DVD image
// never has to fit in the iPhone's memory.
#pragma once
#include <cstdint>
#include <memory>
#include <cstdio>
#include <string>
#include <vector>

namespace ps2 {

class ImageSource;

class Disc {
public:
    static constexpr uint32_t kSectorSize = 2048;   // user data per sector

    Disc();
    ~Disc();
    Disc(const Disc&) = delete;
    Disc& operator=(const Disc&) = delete;

    // Opens a .iso (2048-byte sectors), a raw .bin (2352-byte sectors), or one of these inside a
    // CSO, ZSO or CHD file or an uncompressed ZIP (see packed.h).
    bool open(const std::string& path, std::string* error);
    void close();
    bool isOpen() const { return file_ != nullptr; }

    // Reads `count` 2048-byte sectors starting at `lba` into `out`.
    bool readSectors(uint32_t lba, uint32_t count, uint8_t* out);
    // Reads that needed another try, reads that failed for good, and the last failing sector.
    struct ReadStats { uint64_t retried = 0, failed = 0; uint32_t lastFailedLba = 0; int lastErrno = 0; };
    ReadStats readStats;

    // Recordings, for finding out away from the disc why a game stops: from now on every sector that
    // is read (and a few after it) also goes to PATH.1, PATH.2, ... of up to `partBytes` each, until
    // there are `limitBytes`. A recording opens like a disc; sectors it doesn't have read as the end
    // of a movie. PS2_DISC_RECORD=PATH does the same from the moment a disc is opened.
    void startRecording(const std::string& path, uint64_t limitBytes, uint64_t partBytes);

    // A whole 2352-byte sector: as stored in a raw image, made up (with its address, no error
    // correction) for one that only has the user data. False past the end.
    bool readRaw(uint32_t lba, uint8_t* out);
    // `size` bytes as the drive hands a sector over: 2048 (the data), 2328 (with what follows it),
    // 2340 (with the headers too), 2352 and up (all of it: CD audio).
    bool readAs(uint32_t lba, uint32_t size, uint8_t* out);
    // The table of contents, in the drive's own layout (2064 bytes).
    std::vector<uint8_t> tableOfContents(bool dualLayer, uint32_t layer1Start) const;

    uint32_t sectorCount() const { return sectors_; }
    // "CHD", "CSO"... for a compressed image, "" for a plain one.
    const char* packedFormat() const;
    bool isRaw() const { return rawSectorSize_ != kSectorSize; }
    bool isDvd() const { return static_cast<uint64_t>(sectors_) * kSectorSize > 800ull * 1024 * 1024; }

private:
    bool readAt(uint64_t off, uint8_t* out, size_t len);
    bool readFile(uint64_t off, uint8_t* out, size_t len);
    std::unique_ptr<ImageSource> source_;         // the image, if the file is a compressed one
    std::FILE* file_ = nullptr;
    uint32_t sectors_ = 0;
    uint32_t rawSectorSize_ = kSectorSize;
    uint32_t dataOffset_ = 0;      // where the 2048 user bytes start inside a raw sector
    std::vector<uint8_t> rawBuf_;

    void record(uint32_t lba, uint32_t count);
    bool readImage(uint32_t lba, uint32_t count, uint8_t* out);     // straight from the image, not recorded
    bool openPartial(const std::string& path, std::string* error);
    std::string recordPath_;
    std::FILE* recordTo_ = nullptr;
    uint32_t recordPart_ = 0;
    uint64_t recordBytes_ = 0, recordLeft_ = 0, recordPartBytes_ = 0;
    std::vector<bool> recorded_;
    std::vector<std::FILE*> parts_;
    struct Extent { uint32_t lba, count; uint32_t part; uint64_t off; };
    std::vector<Extent> extents_;                 // sorted by lba
public:
    uint64_t missingSectors = 0;                  // reads of sectors a partial disc doesn't have
    uint32_t firstMissing = 0;
};

// How long the drive takes. The game sees reads that take time, as on the console, only much
// faster; `likeConsole` gives the real drive's speed, for games that count on it.
struct DriveTiming {
    bool likeConsole = false;
    uint32_t head = 0;                            // the sector after the last one read
    double seconds(uint32_t lba, uint32_t sectors, bool dvd) {
        const uint32_t away = lba > head ? lba - head : head - lba;
        head = lba + sectors;
        if (!likeConsole) return (away ? 0.0003 : 0.0001) + 0.00003 * sectors;
        const double seek = away < 16 ? 0.0003 * away : away < (dvd ? 14764u : 4371u) ? 0.030 : 0.100;
        return 0.0002 + seek + (dvd ? 0.00037 : 0.00057) * sectors;
    }
};

// The drive's door, while the player changes the disc: open with nothing in it, then shut and looking at the new one.
struct DiscTray {
    enum State { Ready, Open, Looking } state = Ready;
    bool opened = false;                          // since the program last asked (sceCdTrayReq)
    bool asked() { const bool was = opened; opened = false; return was; }
    double secondsLeft = 0;                       // until it is ready again
    // As the drive library numbers them.
    uint32_t type(bool dvd) const { return state == Open ? 0x00 : state == Looking ? 0x01 : dvd ? 0x14 : 0x12; }
    uint32_t status(bool reading) const { return state == Open ? 0x01 : state == Looking ? 0x02 : reading ? 0x06 : 0x0A; }
};

struct DiscFile {
    std::string name;   // as stored on disc, without the ";1" version suffix
    uint32_t lba = 0;
    uint32_t size = 0;
    bool isDirectory = false;
    template <class S> void fields(S& s) { s.io(name, lba, size, isDirectory, date); }
    uint8_t date[8] = {};   // as the drive library gives it: -, second, minute, hour, day, month, year (low, high byte)
};

class Iso9660 {
public:
    explicit Iso9660(Disc& disc) : disc_(disc) {}

    // Reads the primary volume descriptor. Must succeed before anything else.
    bool mount(std::string* error);

    // Looks up a path like "SYSTEM.CNF" or "\\DATA\\MOVIE.PSS;1" (case-insensitive,
    // either slash style, version suffix optional).
    bool find(const std::string& path, DiscFile* out);
    std::vector<DiscFile> list(const DiscFile& dir);
    DiscFile root() const { return root_; }
    bool readFile(const DiscFile& f, std::vector<uint8_t>* out, uint32_t maxBytes = 64u * 1024 * 1024);

    const std::string& volumeId() const { return volumeId_; }

    // Dual-layer DVDs (DVD9) carry a second file system on layer 1, with sector
    // numbers counted from where layer 1 starts. find() looks there too.
    bool dualLayer() const { return layer1_; }
    uint32_t layer1Start() const { return layer1Start_; }

private:
    std::vector<DiscFile> list(const DiscFile& dir, uint32_t base);
    bool findIn(const DiscFile& root, uint32_t base, const std::string& path, DiscFile* out);
    Disc& disc_;
    DiscFile root_, root1_;
    bool layer1_ = false;
    uint32_t layer1Start_ = 0;
    std::string volumeId_;
    bool mounted_ = false;
};

// Lists a disc's files, and reads the first `startOfBig` sectors of each and then the rest of those
// of up to 8 MB (up to `bytes` in all), so that a recording of the disc has them: the game can then be played on a
// little further from it when what stopped it is fixed.
std::string scoutDisc(Disc& disc, Iso9660& fs, uint64_t bytes, uint32_t startOfBig);

// What SYSTEM.CNF says about how a disc boots.
struct BootInfo {
    bool isPs2 = false;          // BOOT2 line (PS2) vs BOOT line (PS1)
    std::string bootPath;        // e.g. "cdrom0:\\SLUS_203.12;1"
    std::string fileOnDisc;      // e.g. "SLUS_203.12"
    std::string gameId;          // e.g. "SLUS-20312"
    std::string version;         // VER line, if present
    std::string videoMode;       // VMODE line: NTSC or PAL, if present
};

// Parses SYSTEM.CNF text. Returns false if there is no BOOT/BOOT2 line.
bool parseSystemCnf(const std::string& text, BootInfo* out);

} // namespace ps2
