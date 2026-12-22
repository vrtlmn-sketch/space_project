#include "audio.h"
#include "../vendor/include/miniaudio.h"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <random>
#include <unordered_map>
#include <vector>

namespace fs = std::filesystem;

namespace audio {
namespace {

bool           gOn = false;
ma_engine      gEngine;
ma_sound_group gMusicGroup, gFxGroup;

struct Track { std::string path; Song song; };
std::vector<Track> gTracks;
std::vector<int>   gOrder;            // the list as it plays this time round
int                gAt = -1;          // index into gOrder
ma_sound           gSound;
bool               gLoaded = false;
bool               gPaused = false;
std::mt19937       gRng{std::random_device{}()};
float              gVolume = 0.775f;  // slider position; gain = its square (0.6)
bool               gVolumeDirty = false;

bool Playable(const fs::path& p) {
  std::string e = p.extension().string();
  for (char& c : e) c = (char)std::tolower((unsigned char)c);
  return e == ".mp3" || e == ".flac" || e == ".wav";
}

Song FromName(const std::string& stem) {
  Song s;
  const size_t d = stem.find(" - ");
  if (d == std::string::npos) { s.title = stem; return s; }
  s.artist = stem.substr(0, d);
  s.title  = stem.substr(d + 3);
  return s;
}

void Unload() {
  if (gLoaded) { ma_sound_uninit(&gSound); gLoaded = false; }
}

// Loads gOrder[gAt] and starts it unless paused. A file that will not open is skipped.
void Load() {
  Unload();
  for (size_t tries = 0; tries < gTracks.size(); ++tries) {
    const Track& t = gTracks[(size_t)gOrder[(size_t)gAt]];
    if (ma_sound_init_from_file(&gEngine, t.path.c_str(), MA_SOUND_FLAG_STREAM | MA_SOUND_FLAG_NO_SPATIALIZATION,
                                &gMusicGroup, nullptr, &gSound) == MA_SUCCESS) {
      gLoaded = true;
      if (!gPaused) ma_sound_start(&gSound);
      return;
    }
    std::fprintf(stderr, "[audio] could not play %s\n", t.path.c_str());
    gAt = (gAt + 1) % (int)gOrder.size();
  }
}

// The next song; past the end of the list, the list is shuffled and begins again.
void Advance() {
  if (gOrder.empty()) return;
  if (++gAt >= (int)gOrder.size()) {
    const int last = gOrder.back();
    std::shuffle(gOrder.begin(), gOrder.end(), gRng);
    if (gOrder.size() > 1 && gOrder.front() == last) std::swap(gOrder.front(), gOrder.back());
    gAt = 0;
  }
  Load();
}

}  // namespace

bool Init() {
  if (gOn) return true;
  if (ma_engine_init(nullptr, &gEngine) != MA_SUCCESS) {
    std::fprintf(stderr, "[audio] no sound output\n");
    return false;
  }
  ma_sound_group_init(&gEngine, 0, nullptr, &gMusicGroup);
  ma_sound_group_init(&gEngine, 0, nullptr, &gFxGroup);
  ma_sound_group_set_volume(&gMusicGroup, gVolume * gVolume);
  gOn = true;

  std::error_code ec;
  for (const auto& e : fs::directory_iterator("assets/music", ec))
    if (e.is_regular_file() && Playable(e.path()))
      gTracks.push_back({e.path().string(), FromName(e.path().stem().string())});
  std::sort(gTracks.begin(), gTracks.end(), [](const Track& a, const Track& b) { return a.path < b.path; });
  for (int i = 0; i < (int)gTracks.size(); ++i) gOrder.push_back(i);
  if (!gOrder.empty()) { gAt = 0; Load(); }
  return true;
}

void Shutdown() {
  if (!gOn) return;
  Unload();
  ma_sound_group_uninit(&gMusicGroup);
  ma_sound_group_uninit(&gFxGroup);
  ma_engine_uninit(&gEngine);
  gOn = false;
}

void Update() {
  if (gOn && gLoaded && !gPaused && ma_sound_at_end(&gSound)) Advance();
}

void Effect(const char* name, float volume) {
  if (!gOn || !name) return;
  static std::unordered_map<std::string, std::string> paths;     // name -> file, "" = none
  auto it = paths.find(name);
  if (it == paths.end()) {
    std::string found;
    for (const char* ext : {".wav", ".mp3", ".flac"}) {
      const std::string p = std::string("assets/sounds/") + name + ext;
      std::error_code ec;
      if (fs::exists(p, ec)) { found = p; break; }
    }
    it = paths.emplace(name, found).first;
  }
  if (it->second.empty()) return;
  ma_sound_group_set_volume(&gFxGroup, volume);
  ma_engine_play_sound(&gEngine, it->second.c_str(), &gFxGroup);
}

bool HasMusic() { return gOn && gLoaded; }
Song Current() { return HasMusic() ? gTracks[(size_t)gOrder[(size_t)gAt]].song : Song{}; }
bool Playing() { return HasMusic() && !gPaused; }

void TogglePlay() {
  if (!HasMusic()) return;
  gPaused = !gPaused;
  if (gPaused) ma_sound_stop(&gSound); else ma_sound_start(&gSound);
}

void Next() { if (HasMusic()) Advance(); }

void Previous() {
  if (!HasMusic()) return;
  if (Position() > 3.0 || gAt == 0) { Seek(0.0); return; }
  --gAt;
  Load();
}

double Position() {
  float s = 0.0f;
  if (HasMusic()) ma_sound_get_cursor_in_seconds(&gSound, &s);
  return s;
}

double Length() {
  float s = 0.0f;
  if (HasMusic()) ma_sound_get_length_in_seconds(&gSound, &s);
  return s;
}

void Seek(double seconds) {
  if (!HasMusic()) return;
  ma_sound_seek_to_second(&gSound, (float)std::max(seconds, 0.0));
}

float Volume() { return gVolume; }

void SetVolume(float v) {
  gVolume = std::clamp(v, 0.0f, 1.0f);
  if (gOn) ma_sound_group_set_volume(&gMusicGroup, gVolume * gVolume);
}

bool TakeVolumeDirty() { const bool d = gVolumeDirty; gVolumeDirty = false; return d; }
void MarkVolumeDirty() { gVolumeDirty = true; }

}  // namespace audio
