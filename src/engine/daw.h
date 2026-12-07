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
  int ticks() const { return (int)pitch.size(); }
};

// One playback tick of the subsong: the order and row playing, and whether the row starts on
// this tick. Built from playback itself, so speed changes, grooves and jumps land where the
// replayer puts them.
struct DAWTick {
  int order, row;
  bool rowStart;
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
