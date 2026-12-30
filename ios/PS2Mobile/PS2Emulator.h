// Objective-C wrapper around the C++ core so Swift can use it.
#import <Foundation/Foundation.h>
#import <CoreGraphics/CoreGraphics.h>
#import "GameDisplay.h"
#import "TrophyClient.h"

NS_ASSUME_NONNULL_BEGIN

@interface PS2Emulator : NSObject

/// Pressed buttons, using the bit layout in PadButtons.swift. Safe to set from any thread.
/// A press is always held for a few vblanks, so that a quick tap isn't lost between two reads.
@property (atomic) uint32_t buttons;
/// Analog sticks: bytes right X, right Y, left X, left Y (0x80 = centre). Safe to set from any thread.
@property (atomic) uint32_t analog;
/// The same for a controller in the console's second port, and whether there is one.
@property (atomic) uint32_t buttons2;
@property (atomic) uint32_t analog2;
@property (atomic) BOOL secondPad;
/// How hard a button (its bit's number in PadButtons.swift) is pressed, 1-255; 0: not known, all the way. Any thread.
- (void)setPressure:(uint8_t)pressure ofButton:(int)bit port:(int)port;
/// Called on the emulator's thread when the game changes what a controller's motors do: the big one's speed
/// (0-255) and whether the small one runs. Both are off once the game is halted.
@property (nonatomic, copy, nullable) void (^motorHandler)(int port, int big, BOOL small);
/// Run VIF1/VU1 and the GS front end on a thread of their own (applied between frames).
@property (atomic) BOOL multithreadedVU;
/// EE cycles per instruction (1.0 accurate, 2.0 = half the EE work per frame), applied between frames.
@property (atomic) double eeCycleRate;
/// When drawing can't keep up, leave out every second game frame so the game itself (and its
/// sound) stays at full speed.
@property (atomic) BOOL autoSkip;
/// While the phone is hot, a game that draws 60 pictures a second only draws every other one: the
/// graphics chip then does about half the work, and the game keeps its speed.
@property (atomic) BOOL coolWhenHot;
/// Threads with time to spare run on the phone's small cores, and the graphics chip gets its work in fewer, bigger portions.
@property (atomic) BOOL smallCores;
/// The same whatever the temperature, and the picture filter at two thirds of the screen's resolution: the battery lasts longer.
@property (atomic) BOOL saver;
/// Looks at the game's memory once a frame. Set before a game starts.
@property (atomic, strong, nullable) TrophyClient *trophies;
/// EE block engine: game code decoded once per block (applied between frames).
@property (atomic) BOOL eeBlocks;
// The disc drive at the console's own speed (long loading times) instead of a quick one.
@property (atomic) BOOL originalDiscSpeed;
@property (atomic) BOOL ownPadDriver;               // controllers through the driver on the game's disc
/// One frame of slack between the CPU and the VU1/GS threads (they overlap across frames).
@property (atomic) BOOL vuLag;
/// Draw with Metal on the GPU instead of the CPU (applied between frames).
@property (atomic) BOOL gpuRenderer;
/// With it: use the GPU's own 3D hardware and tile memory where possible, instead of a compute
/// program for everything (cooler; the pictures are the same).
@property (atomic) BOOL gpuRaster;
/// Whether drawing is on the GPU now (false if Metal couldn't be set up).
@property (atomic, readonly) BOOL gpuActive;

/// The view the game's pictures go to (straight from the emulator's thread).
@property (nonatomic, readonly) GameDisplay *display;
/// Called on the main thread when the first picture after a start is there.
@property (nonatomic, copy, nullable) void (^firstPictureHandler)(void);
/// Called on the main thread with console output and diagnostics.
@property (nonatomic, copy, nullable) void (^logHandler)(NSString *text);
/// Called on the main thread when the program exits or the CPU hits something it can't run.
@property (nonatomic, copy, nullable) void (^stoppedHandler)(NSString *reason);

/// Emulated instructions per second (millions), updated about once a second.
@property (atomic, readonly) double mips;
/// Pictures the game drew per second (the game's own frame rate), about once a second.
@property (atomic, readonly) double fps;
/// Emulation speed in percent of a real PS2 (100 = full speed), about once a second.
@property (atomic, readonly) double speedPercent;
/// Where the emulator thread's time went over the last second: "EE 40 VU1 30 GS 20 IOP 10".
@property (atomic, readonly) NSString *breakdown;

/// Folder holding the memory cards (one subfolder per card), inside Documents.
@property (nonatomic, readonly) NSString *memoryCardFolder;
/// Puts the card stored in folder `name` into slot 0 or 1 (nil/empty = slot empty).
/// Safe while a game runs: the game sees a card being swapped.
- (void)insertMemoryCard:(nullable NSString *)name intoSlot:(int)slot;
@property (atomic, readonly, getter=isRunning) BOOL running;

/// Where the next disc that is booted is recorded (…/name.1, name.2 and so on, at most 112 MB), for
/// finding out why a game stops; nil: nowhere.
@property (nonatomic, copy, nullable) NSString *recordPath;

- (BOOL)loadELFData:(NSData *)data error:(NSError **)error;

/// Opens a game disc image (.iso / .bin) and loads its main executable. The file is
/// read on demand, so the app must keep access to it while the game runs.
- (BOOL)bootDiscAtPath:(NSString *)path error:(NSError **)error;

/// Another disc instead of the one in the drive, for games that come on several or ask for an earlier one's. Only while
/// the game is halted. It sees the drive's door open and close; `quietly`: it sees nothing (after loading a state).
- (BOOL)changeDiscToPath:(NSString *)path quietly:(BOOL)quietly error:(NSError **)error NS_SWIFT_NAME(changeDisc(toPath:quietly:));
/// Tells the discs apart: the name and size of the one in the drive.
@property (nonatomic, readonly) NSString *discLabel;
/// After loading a state: the label of the disc it was made with, if that isn't the one in the drive; else "".
@property (nonatomic, readonly) NSString *wantsDisc;

/// Looks at a disc image without booting it: game ID from SYSTEM.CNF (e.g. "SLUS-21355")
/// and the disc's volume name. Returns nil (with the reason) if it isn't a PS2/PS1 disc.
+ (nullable NSDictionary<NSString *, NSString *> *)inspectDiscAtPath:(NSString *)path error:(NSError **)error;

/// Whether the file has to be unpacked before it can be played (ZIP, 7-Zip, GZIP).
+ (BOOL)needsUnpackingAtPath:(NSString *)path;
/// Unpacks the game in it into a folder and returns the new file's path. Takes a while: not for the
/// main thread. `progress` gets the bytes done and in total (0: not known); returning NO stops it.
+ (nullable NSString *)unpackGameAtPath:(NSString *)path
                               toFolder:(NSString *)folder
                               progress:(NS_NOESCAPE BOOL (^)(uint64_t done, uint64_t total))progress
                                  error:(NSError **)error;

/// What kind of mod a file is: "xdelta", "PPF" or "IPS" (a patch for the disc), "pnach" (codes), or "".
+ (NSString *)modKindAtPath:(NSString *)path;
/// Makes a patched disc image in a folder from the player's own game; returns the new file's path. As
/// slow as unpacking a game. `progress`: total is 0 when it isn't known.
+ (nullable NSString *)applyPatchAtPath:(NSString *)patch
                                 toGame:(NSString *)game
                                 folder:(NSString *)folder
                               progress:(NS_NOESCAPE BOOL (^)(uint64_t done, uint64_t total))progress
                                  error:(NSError **)error;
/// The groups of codes in a .pnach file: "name" (empty for codes outside any group), "author", "about".
+ (NSArray<NSDictionary<NSString *, NSString *> *> *)codeGroupsAtPath:(NSString *)path;
/// The number .pnach files name a game's program by (eight hex digits), or "".
+ (NSString *)programNumberOfDiscAtPath:(NSString *)path;
/// Codes for the next disc that is booted: a .pnach file's path and the names of the groups to use.
@property (nonatomic, copy) NSDictionary<NSString *, NSArray<NSString *> *> *codes;

/// Game ID from the disc's SYSTEM.CNF (e.g. "SLUS-20312"), or nil for a plain ELF.
@property (nonatomic, readonly, copy, nullable) NSString *gameID;
- (BOOL)loadBIOSData:(NSData *)data;
/// The last picture that was shown, as a JPEG (4:3); nil if there is none or it is all but black.
- (nullable NSData *)snapshotJPEG;
/// The console's memories at this moment (some 40 MB), for a problem report (a running game pauses
/// for a moment). nil if nothing was started. Not for sharing beyond that: it holds parts of the game.
- (nullable NSData *)memoryImage;
/// Save states: the whole console at this moment, written to a file, and back. Only while the game is halted
/// (stop); start goes on. Both take some tenths of a second. Loading is for the same game, booted; if it goes
/// wrong the game is as it was, or, should the damage be done already, `halted`.
- (BOOL)saveStateToPath:(NSString *)path error:(NSError **)error;
- (BOOL)loadStateFromPath:(NSString *)path error:(NSError **)error;
/// Whether the console stopped for good (the program ended or did something that can't be run).
@property (atomic, readonly) BOOL halted;
- (void)start;
- (void)stop;

@end

NS_ASSUME_NONNULL_END
