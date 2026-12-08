// Ours. DAW view data layer: the per-tick curve one channel plays over a span of the song, and
// the effect commands that reproduce a curve. The view keeps no copy of the song; both
// directions read and write the subsong's own patterns.
#ifndef _DAW_H
#define _DAW_H

#include <vector>

class DivEngine;

// One channel's output over a span, one entry per tick from the span start. Values are the
// PS1 SPU voice registers the platform wrote, carried forward between writes; -1 = not yet
// written since playback started.
struct DAWCurve {
  std::vector<int> pitch, volL, volR;
  // 1 on the ticks the platform wrote this voice's bit to key on (KON) or key off (KOFF)
  std::vector<char> keyOn, keyOff;
  int ticks() const { return (int)pitch.size(); }
};

// One playback tick of the subsong: the order and row playing, and whether the row starts on
// this tick. Built from playback itself, so speed changes, grooves and jumps land where the
// replayer puts them.
struct DAWTick {
  int order, row;
  bool rowStart;
  // the speeds playback compares EDxx and ECxx against, which with a virtual tempo other than
  // 1:1 differ from the number of ticks a row plays. speed: for a delayed row running on this
  // tick (nextSpeed as the tick begins, already the next row's after a row start). rowSpeed: on
  // a row start, for that row's own check (nextSpeed when nextRow() runs it, after any loop
  // reset on that tick); 0 elsewhere.
  int speed, rowSpeed;
  // playback reset the channels on this tick before the row (a loop back with loopModality
  // 0 or 1): pending delays and cuts are dropped and the chips silenced
  bool reset;
};

// A note as the roll draws it: the tick it starts (after EDxx) and ends (next note, off,
// release or ECxx on the channel, in play order), and the cell that wrote it.
// A note that a later note replaces on the tick it would start is left out: it never sounds.
// endKind says what ends it, and (endOrder, endRow) is the cell holding that event.
enum DAWEndKind {
  DAW_END_SONG=0, // the map ends first
  DAW_END_NOTE,   // the next note on the channel
  DAW_END_OFF,    // an off or release cell
  DAW_END_CUT,    // an ECxx
  DAW_END_RESET   // playback reset the channels (a loop back)
};
struct DAWNote {
  int start, end;
  short note;
  int order, row;
  int endKind, endOrder, endRow;
};

// A per-channel event drawn as a marker: 0Cxx retrigger, 90xx-92xx sample offset.
struct DAWMark {
  int tick;
  short fx, val;
};

// One effect cell: column `col` of `chan` at (order, row).
struct DAWCmd {
  int order, row, col;
  short fx, val;
};

class DivDAW {
  public:
    // Plays the current subsong from its start, without audio, until a row plays a second time
    // (the loop), playback stops, or `maxTicks` ticks have passed, one entry per tick. Any
    // system. Song playback is stopped first if running and left stopped; MIDI output is muted
    // for the pass. Returns false if nothing played.
    static bool tickMap(DivEngine* e, int maxTicks, std::vector<DAWTick>& out);

    // For each row-start tick of `map`, the number of ticks that row plays; 0 elsewhere.
    static void rowLengths(const std::vector<DAWTick>& map, std::vector<int>& out);

    // `chan`'s notes and markers over `map`, from a per-row run of the channel the way
    // playback.cpp executes it under the song's delayBehavior compat flag. EDxx is honoured
    // below the speed (DAWTick::speed) (0), up to it (1) or always (2); one delay is pending per channel,
    // a new honoured EDxx replaces it, and outside lax (2) it is dropped at the next row unless it
    // fires on that row's first tick. ECxx is honoured always (2) or below the speed, counts
    // from when its row runs (after EDxx), fires after the rows of its tick, and a later ECxx
    // replaces one still pending. A reset on a loop back (DAWTick::reset) drops the pending
    // delay and cut and ends the sounding note.
    static void rollNotes(DivEngine* e, const std::vector<DAWTick>& map, int chan, std::vector<DAWNote>& notes, std::vector<DAWMark>& marks);

    // Moves note `n` (one of rollNotes over `map`) to start at tick `to` with value `note`: the
    // note, instrument and volume go to `chan`'s cell in the row playing at `to`, with an EDxx
    // when `to` is not that row's first tick, and leave the old cell along with its EDxx. Other
    // effects stay in their rows. Writes the pattern, so every order using it changes. Returns
    // false and writes nothing when `n`'s cell no longer holds n.note, the target cell already
    // holds a note, the delay does not fit EDxx (over FFh) or would not be honoured under
    // delayBehavior, or the channel is at the maximum effect columns with none free for the EDxx
    // (below the maximum it adds one), or the target row holds more than one EDxx. After writing
    // it plays the song again silently and puts the cells back unless the tick map is unchanged,
    // the note plays at `to` with `note` and every other note keeps its cell, tick and pitch.
    // The engine must be stopped.
    static bool moveNote(DivEngine* e, const std::vector<DAWTick>& map, int chan, const DAWNote& n, int to, short note);

    // Sets where note `n` (one of rollNotes over `map`) stops sounding to tick `end`: removes the
    // event that ends it now (the ECxx or off/release cell n.endKind names), then writes ECxx in
    // the note's own row when `end` falls inside it, counted from the note's start, else an off
    // cell (with EDxx for the offset) in the row playing at `end`. `end` at the next note's start
    // writes no end at all. Returns false and writes nothing when `n`'s cell no longer holds
    // n.note, `end` is not after the note's start or is past the next note, the target row holds
    // another note or an EDxx of its own, or the value is over FFh or one the song would ignore.
    // After writing it plays the song again silently and undoes the edit unless the tick map is
    // unchanged, the note ends at `end` and every other note keeps its cell, tick and pitch (an
    // off left in between, an EDxx that replaces a later row's pending delay, or a moved FFxx
    // fails that). The engine must be stopped.
    static bool setNoteEnd(DivEngine* e, const std::vector<DAWTick>& map, int chan, const DAWNote& n, int end);

    // Plays the current subsong from (order, row) for `ticks` ticks without audio output and
    // records `chan`'s curve, following jumps and the loop as playback does. Channel state at
    // the span start is whatever playback reaches there from the start of the order. Song
    // playback is stopped first if running and left stopped; MIDI output is muted for the pass.
    // PS1 system only for now: returns false otherwise, or if playback stops before `ticks`
    // (the entries reached so far are filled).
    static bool forward(DivEngine* e, int chan, int order, int row, int ticks, DAWCurve& out);
    // whether forward() can capture `chan` in the current song (PS1 as the first chip, one of
    // its 24 voices)
    static bool canCapture(DivEngine* e, int chan);

    // The effect commands, written into `chan`'s effect columns of the span that starts at
    // (order, row) and lasts target.ticks() ticks, that make forward() reproduce `target`
    // tick for tick (exactly when `target` came from commands; least error otherwise).
    // Channel state at the span start and the compat flags come from the song in `e`.
    // Not implemented yet: returns no commands.
    static std::vector<DAWCmd> quantise(DivEngine* e, int chan, int order, int row, const DAWCurve& target);

    // Clears every effect cell of `chan` in the span (the rows the span's ticks cover).
    static void clearEffects(DivEngine* e, int chan, int order, int row, int rows);
    // Writes `cmds` into the patterns.
    static void apply(DivEngine* e, int chan, const std::vector<DAWCmd>& cmds);
  private:
    struct Quiet;
};

#endif
