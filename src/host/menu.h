// The in-game menu: pauses the game and changes the settings (see menu.c).
#ifndef NBA_MENU_H
#define NBA_MENU_H

#include <stdint.h>

#include <SDL3/SDL_video.h>

/* What changed, for MenuHost.apply. */
enum { APPLY_DISPLAY = 1, APPLY_VIEW = 2, APPLY_VSYNC = 4, APPLY_AUDIO = 8, APPLY_SCALING = 16 };

typedef struct {
  SDL_Window* window;
  /* Draw the paused game frame into the window; returns its rectangle (x, y, w, h). */
  void (*present)(int win_w, int win_h, float rect[4]);
  unsigned (*frame_texture)(int* w, int* h); /* the paused frame, for the blurred backdrop */
  void (*apply)(unsigned what);
  void (*quit)(void);
  void (*restart)(void); /* start the game again (DIP switch changes) */
  void (*idle)(int open); /* called every menu frame with 1 and once with 0 on closing (may be NULL) */
  /* Online page: start hosting / joining with the online settings in g_settings, or leave the
     online game (each restarts the program); NULL if online play isn't available */
  void (*online)(int what);
  const char* (*online_summary)(void); /* "" when not online */
  uint64_t (*online_build)(void);     /* the game build hash online peers must share (room browser) */
} MenuHost;

enum { MENU_ONLINE_HOST, MENU_ONLINE_JOIN, MENU_ONLINE_LEAVE };

/* Online status drawn over the game frame (window pixels win_w x win_h): `banner` centred
   (with an optional `hint` under it), `corner` a small label at the top right. Any may be NULL
   or "". Draws nothing if the UI can't be initialised. */
void menu_draw_overlay(int win_w, int win_h, const char* banner, const char* hint, const char* corner);

/* The online waiting room (netplay_wait_view), drawn over the held game frame: the room code
   (or address), the four cabinet slots and who plays them, and what to press. `pad`: show
   gamepad buttons rather than keys; `toast` a short note ("Room code copied"), or NULL. */
struct NetWaitView;
void menu_draw_room(int win_w, int win_h, const struct NetWaitView* v, int pad, const char* toast);

/* Runs the menu until the player resumes (returns) or quits (host->quit). Returns -1 if the
   menu can't be drawn (no font / shader). */
int menu_run(const MenuHost* host);

#endif
