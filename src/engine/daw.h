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
};

// A note as the roll draws it: the tick it starts (after EDxx) and ends (next note, off,
// release or ECxx on the channel, in play order), and the cell that wrote it.
// A note that a later note replaces on the tick it would start is left out: it never sounds.
struct DAWNote {
  int start, end;
  short note;
  int order, row;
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
    // (the loop), playback stops, or `maxTicks` ticks have passed, one entry per tick. Any system. The engine must be stopped and is
    // left stopped. Returns false if nothing played.
    static bool tickMap(DivEngine* e, int maxTicks, std::vector<DAWTick>& out);

    // For each row-start tick of `map`, the number of ticks that row plays; 0 elsewhere.
    static void rowLengths(const std::vector<DAWTick>& map, std::vector<int>& out);

    // `chan`'s notes and markers over `map`. EDxx/ECxx follow the song's delayBehavior
    // compat flag the way playback.cpp does: 0 ignores values >= the row's ticks, 1 values
    // greater than it, 2 none.
    static void rollNotes(DivEngine* e, const std::vector<DAWTick>& map, int chan, std::vector<DAWNote>& notes, std::vector<DAWMark>& marks);

    // Moves note `n` (one of rollNotes over `map`) to start at tick `to` with value `note`: the
    // note, instrument and volume go to `chan`'s cell in the row playing at `to`, with an EDxx
    // when `to` is not that row's first tick, and leave the old cell along with its EDxx. Other
    // effects stay in their rows. Writes the pattern, so every order using it changes. Returns
    // false and writes nothing when the target cell already holds a note, the delay would not be
    // honoured under delayBehavior, or the channel is at the maximum effect columns with none free
    // for the EDxx (below the maximum it adds one).
    static bool moveNote(DivEngine* e, const std::vector<DAWTick>& map, int chan, const DAWNote& n, int to, short note);

    // Sets where note `n` (one of rollNotes over `map`) stops sounding to tick `end`: removes the
    // cut or off that ends it now (ECxx in its row, or an off/release cell timed to n.end), then
    // writes ECxx in the note's own row when `end` falls inside it, else an off cell (with EDxx
    // for the offset) in the row playing at `end`. `end` at the next note's start writes no end
    // at all. Returns false and writes nothing when `end` is not after the note's start, is past
    // the next note, lands on an occupied cell, or needs a delay/cut the song would ignore.
    static bool setNoteEnd(DivEngine* e, const std::vector<DAWTick>& map, int chan, const DAWNote& n, int end);

    // Plays the current subsong from (order, row) for `ticks` ticks without audio output and
    // records `chan`'s curve. Channel state at the span start is whatever playback reaches
    // there from the start of the order. The engine must be stopped and is left stopped.
    // PS1 system only for now: returns false otherwise, or if the song ends before `ticks`.
    static bool forward(DivEngine* e, int chan, int order, int row, int ticks, DAWCurve& out);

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
};

#endif
