// Tells iOS when each picture is due, so that the chip needn't run faster than that takes.
//
// Left alone, iOS guesses from how busy a thread is: a frame's work comes in one short burst, so it often
// picks a high clock speed, which costs much more energy for the same work. With a "work interval" it knows
// the start and the deadline of each frame and which threads work on it. (Apple made this for sound programs and
// promises nothing about others: hence a switch, and what came of it in the log.)
#pragma once
#include <string>

/// On or off; any thread. Each of the frame's threads joins or leaves by itself when it next has work.
void FrameDeadlineSet(bool on);
/// The emulator's thread only: a frame's work begins, due in so many seconds; and it is done.
void FrameDeadlineStart(double seconds);
void FrameDeadlineFinish(void);
/// For the log: "off", or how many threads take part, frames marked and anything that went wrong.
std::string FrameDeadlineState(void);
