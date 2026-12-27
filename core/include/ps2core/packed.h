// Games in compressed files. CSO, ZSO and CHD images (and ISOs stored in a ZIP without
// compression) are read in place, a block at a time; ZIP, GZIP and 7-Zip files are unpacked
// once, into a plain image. All decoders are written here: no outside libraries.
#pragma once
#include <cstdint>
#include <cstdio>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace ps2 {

// A disc image inside another file, as if it were a plain one.
class ImageSource {
public:
    virtual ~ImageSource() = default;
    virtual uint64_t size() const = 0;
    virtual bool read(uint64_t off, uint8_t* out, size_t len) = 0;
    virtual const char* format() const = 0;
};

// Reads `len` bytes at `off` of the file being opened.
using FileReader = std::function<bool(uint64_t off, uint8_t* out, size_t len)>;

// Opens a compressed image that can be played as it is. Returns null if the file isn't one
// (error stays empty) or can't be used (error says why). `read` must outlive the source.
std::unique_ptr<ImageSource> openPackedImage(const FileReader& read, uint64_t fileSize, std::string* error);

// Whether the file has to be unpacked before it can be played (ZIP, GZIP, 7-Zip).
bool needsUnpacking(const std::string& path);

// Unpacks the game (the biggest file) into the folder; returns the new file's path, or "" and why.
// `progress(done, total)` is called now and then; returning false stops the work.
std::string unpackGame(const std::string& path, const std::string& folder,
                       const std::function<bool(uint64_t done, uint64_t total)>& progress, std::string* error);

// The decoders, for tests: whole blocks in memory. All return false on damaged data.
bool inflateBlock(const uint8_t* in, size_t inLen, uint8_t* out, size_t outLen);
bool lz4Block(const uint8_t* in, size_t inLen, uint8_t* out, size_t outLen);
bool lzmaBlock(const uint8_t* in, size_t inLen, uint8_t* out, size_t outLen);

// An .xz stream that arrives in pieces, each to be unpacked by itself while the dictionary goes on
// from one to the next (what xdelta3 does with the parts of its patches). False on damaged data.
class XzSections {
public:
    XzSections(); ~XzSections();
    bool next(const uint8_t* in, size_t inLen, uint8_t* out, size_t outLen);
private:
    struct State; std::unique_ptr<State> s_;
};

// A file by its path (UTF-8) and 64-bit positions, on every platform.
class PlainFile {
public:
    // create: a new, empty file; change: an existing one, to be written to as well.
    PlainFile(const std::string& path, bool create, bool change = false);
    ~PlainFile();
    PlainFile(const PlainFile&) = delete; PlainFile& operator=(const PlainFile&) = delete;
    bool ok() const { return f_ != nullptr; }
    uint64_t size() const { return size_; }
    bool read(uint64_t off, uint8_t* out, size_t n);
    bool write(uint64_t off, const uint8_t* d, size_t n);
    bool close();                                            // false: the last bytes didn't fit
private:
    std::FILE* f_ = nullptr; uint64_t size_ = 0, at_ = ~0ull;
};
void removePlainFile(const std::string& path);

} // namespace ps2
