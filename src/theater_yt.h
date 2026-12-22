#pragma once

#include <string>
#include <vector>

struct IDirect3DDevice9;

void TheaterYT_Init();
void TheaterYT_Shutdown();
void TheaterYT_Stop();

// Starts resolving and playing a YouTube (or direct media) URL on the 3D theater screen with audio.
void TheaterYT_PlayUrl(const float origin[3], const float angles[3], const char *url, const char *title = nullptr);

// Updates audio gain based on listener distance and pause state.
void TheaterYT_UpdateAudio(const float listenerPos[3], float masterVol, bool paused);

// Renders the current video frame as a 3D depth-tested quad in the active scene.
void TheaterYT_Render3D(IDirect3DDevice9 *dev, const float viewMatrix[16], const float projMatrix[16]);

// In-game YouTube URL prompt state (shown by lin_overlay.cpp).
void TheaterYT_SetPromptOpen(bool open);
bool TheaterYT_IsPromptOpen();
const char *TheaterYT_StatusText();
const char *TheaterYT_Title();
void TheaterYT_ShowQueued(const char *title);
const char *TheaterYT_QueuedText();
bool TheaterYT_ConsumeVideoReady();
void TheaterYT_Go(int inMs);
void TheaterYT_SetWaitCounts(int ready, int total);
void TheaterYT_GetTimes(int &outElapsedSec, int &outRemainingSec);

// true for a plain https YouTube link (youtube.com, its www / m / music hosts, youtu.be) made only of the characters a
// link needs: the URL reaches every player in the match and is handed to yt-dlp, so nothing else is accepted
bool TheaterYT_UrlAllowed(const char *url);

// Probes video duration (seconds) and title via yt-dlp.
void TheaterYT_ProbeInfo(const char *url, int &outDurSec, std::string &outTitle);

// Synced playback / skip-vote / booth state for the D-pad down radial menu.
void TheaterYT_SetPlaybackState(bool playing, int votes, int needed);
bool TheaterYT_IsPlaying();
int TheaterYT_SkipVotes();
int TheaterYT_SkipNeeded();

void TheaterYT_SetInBooth(bool inBooth);
bool TheaterYT_IsInBooth();

// Local client-only video audio mute & volume (0.0 .. 1.0).
void TheaterYT_ToggleMute();
bool TheaterYT_IsMuted();
void TheaterYT_AdjustVolume(float delta);
float TheaterYT_GetVolume();

void TheaterYT_ToggleAudioEverywhere();
bool TheaterYT_IsAudioEverywhere();
void TheaterYT_ToggleDuckGameAudio();
bool TheaterYT_IsDuckGameAudio();
float TheaterYT_GameAudioScale();

// YouTube search (yt-dlp) for the in-game browser; blocks, so it runs on a thread
struct TheaterYTResult
{
    std::string id, title, channel;
    int durSec = 0;
};
bool TheaterYT_Search(const char *query, int maxResults, std::vector<TheaterYTResult> &out, std::string &err);
std::string TheaterYT_GetClipboard();
std::string TheaterYT_CleanText(const std::string &in);

// thumbnails for the browser's results (i.ytimg.com), drawn by the renderer just before present
void TheaterYT_RequestThumbs(const std::vector<std::string> &ids);
void TheaterYT_ThumbsBegin();
void TheaterYT_ThumbsAdd(const char *id, float x, float y, float w, float h); // screen pixels
void TheaterYT_ThumbsEnd();
void TheaterYT_DrawThumbs(IDirect3DDevice9 *dev);
