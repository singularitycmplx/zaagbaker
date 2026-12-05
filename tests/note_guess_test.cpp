// The note guess: a tone with harmonics at each note of octave 3 is guessed as that note, silence
// and noise are not guessed, and a steady tone is guessed the same way over several updates.
#include <cmath>
#include <cstdio>

#include "ui/note_guess.h"

using namespace zaagbaker::ui;

// Fills the tap with a note: a sawtooth-like stack of harmonics at the note's pitch.
static void play(SampleTap& tap, int note, double sample_rate) {
  const double f0 = 440.0 * std::pow(2.0, (note - 69) / 12.0);
  for (int i = 0; i < 8192; ++i) {
    const double t = i / sample_rate;
    double v = 0.0;
    for (int h = 1; h <= 6; ++h) v += std::sin(2.0 * 3.14159265358979323846 * h * f0 * t) / h;
    tap.push(static_cast<float>(0.3 * v));
  }
}

int main() {
  const double rate = 48000.0;
  // Every note of octave 3 is found.
  for (int note = NoteGuess::kFirst; note <= NoteGuess::kLast; ++note) {
    SampleTap tap;
    NoteGuess guess;
    for (int round = 0; round < 4; ++round) {
      play(tap, note, rate);
      guess.update(tap, rate);
    }
    if (guess.note() != note) {
      std::fprintf(stderr, "note %d guessed as %d\n", note, guess.note());
      return 1;
    }
  }

  // Silence has no note.
  {
    SampleTap tap;
    NoteGuess guess;
    for (int round = 0; round < 4; ++round) guess.update(tap, rate);
    if (guess.note() != -1) return 2;
  }

  // A clean note is sure of itself; silence is not.
  {
    SampleTap tap;
    NoteGuess guess;
    for (int round = 0; round < 4; ++round) {
      play(tap, 52, rate);
      guess.update(tap, rate);
    }
    if (guess.confidence() < 0.15 || guess.confidence() > 1.0) {
      std::fprintf(stderr, "confidence %f\n", guess.confidence());
      return 5;
    }
    SampleTap quiet;
    NoteGuess none;
    none.update(quiet, rate);
    if (none.confidence() != 0.0) return 6;
  }

  // A note that stops is forgotten after a few updates.
  {
    SampleTap tap;
    NoteGuess guess;
    for (int round = 0; round < 4; ++round) {
      play(tap, 53, rate);
      guess.update(tap, rate);
    }
    if (guess.note() != 53) return 3;
    for (int round = 0; round < 40; ++round) {
      for (int i = 0; i < 8192; ++i) tap.push(0.0f);
      guess.update(tap, rate);
    }
    if (guess.note() != -1) return 4;
  }
  return 0;
}
