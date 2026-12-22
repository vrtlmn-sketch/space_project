#pragma once
#include <string>

// Sound: music from assets/music, and one-shot effects from assets/sounds.
// Everything is a no-op until Init() succeeds (no device, or the harness).
namespace audio {

bool Init();                 // opens the output; then starts the music
void Shutdown();
void Update();               // once a frame: goes on to the next song

// An effect by name: plays assets/sounds/<name>.wav / .mp3 / .flac if there is
// one, once, over whatever is playing. Unknown names are silent.
void Effect(const char* name, float volume = 1.0f);

// The music. Songs are the files in assets/music, named "Artist - Title.mp3"
// (no dash: the whole name is the title). The list plays in order, and each
// time it has all been played it is shuffled.
struct Song { std::string title, artist; };
bool   HasMusic();
Song   Current();
bool   Playing();
void   TogglePlay();
void   Next();
void   Previous();           // back to the start, or the song before if just begun
double Position();           // seconds
double Length();
void   Seek(double seconds);

// Music volume as the slider shows it, 0..1 (the gain is its square, so the
// slider's middle sounds like the middle). Kept in settings.json.
float  Volume();
void   SetVolume(float v);
bool   TakeVolumeDirty();
void   MarkVolumeDirty();    // true once after the slider was let go: time to save

// The player: a corner note in exploration, a small round button in the
// editor that opens into a player when the mouse is over it.
void DrawPlayer(bool exploring);

}  // namespace audio
