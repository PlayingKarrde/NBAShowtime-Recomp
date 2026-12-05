// Player settings (video, audio, controls), saved to settings.ini (see settings.c).
#ifndef NBA_SETTINGS_H
#define NBA_SETTINGS_H

#include <stdint.h>

#include <SDL3/SDL_scancode.h>

/* Cabinet inputs a player can bind. The directions are keyboard only: gamepads always steer with
   the D-pad and the left stick. */
enum { ACT_UP, ACT_DOWN, ACT_LEFT, ACT_RIGHT, ACT_A, ACT_B, ACT_TURBO, ACT_START, ACT_COIN, ACT_COUNT };
enum { KEY_SLOTS = 2, KB_PLAYERS = 2 };
/* Gamepad inputs as bits: SDL_GamepadButton values, plus the two triggers. */
enum { PAD_LT = 28, PAD_RT = 29 };

typedef struct {
  /* gameplay: cabinet DIP switches, read by the game when it boots */
  int free_play;      /* no coins needed */
  int four_player;    /* 4-player cabinet (else 2) */
  int skip_boot_screen; /* fast-forward through the game's version / sound test screen */
  /* video */
  int fullscreen;
  float aspect;       /* 0 = auto (match the window), else width / height */
  float render_scale; /* 0 = match the window, else x 384 lines */
  int vsync;
  int sharp_scaling;  /* nearest-neighbour upscaling of the rendered image */
  /* audio */
  int volume;         /* 0..100 */
  int mute_unfocused;
  int audio_buffer_ms; /* audio kept queued ahead of the sound card (settings.ini only) */
  /* controls */
  int deadzone;       /* left stick dead zone, percent */
  SDL_Scancode keys[KB_PLAYERS][ACT_COUNT][KEY_SLOTS];
  uint32_t pad[ACT_COUNT]; /* bit masks of gamepad inputs (see PAD_LT); directions unused */
  /* online play (the menu's Online page; see netplay.h) */
  char net_name[16];
  int net_port;       /* host: UDP port */
  int net_guests;     /* host: other machines to wait for, 1-3 */
  char net_address[64]; /* join: "host[:port]" or a room code */
  int net_conn;       /* NET_CONN_*: how online games connect */
  char net_lobby[64]; /* NET_CONN_CUSTOM: lobby server "host[:port]" */
  int net_slot;       /* player slot wanted 1-4, 0 = any */
  int net_delay;      /* input delay in vblanks, 0 = auto */
  char net_bring[8];  /* initials of a player record to bring ("" = none) */
  char net_pin[8];    /* its PIN: never saved */
  int net_show_info;  /* corner label with the connection summary */
  int net_public;     /* host: list the room in the lobby's room browser (with net_name) */
} Settings;

/* How online games connect: through the lobby built into this build (NBA_DEFAULT_LOBBY), through
   another lobby (net_lobby), or directly by address with no lobby. */
enum { NET_CONN_LOBBY, NET_CONN_CUSTOM, NET_CONN_DIRECT, NET_CONN_COUNT };

/* Settings that can also come from the command line: those values are used for this run only and
   the file keeps its own unless they are changed in the menu. */
enum { SET_FULLSCREEN = 1, SET_ASPECT = 2, SET_SCALE = 4, SET_VSYNC = 8, SET_VOLUME = 16 };

extern Settings g_settings;
extern Settings g_settings_at_boot; /* as the game booted with (DIP switches need a restart) */

void settings_defaults(Settings* s);
void settings_default_controls(Settings* s);
void settings_load(void);                  /* defaults, then the file if there is one */
void settings_override(unsigned which);    /* the command line set these fields */
void settings_touched(unsigned which);     /* the menu changed these fields: save them */
void settings_save(void);
/* The folder the engine's files are looked up in (ends with a separator), or NULL: next to the
   executable; on Android the app's folder on shared storage (Android/data/<package>/files/). */
const char* host_base_path(void);
const char* settings_path(void);
const char* settings_dir(void);
/* the lobby server online games use with the current settings, or NULL for none (direct) */
const char* settings_lobby(void);
const char* settings_default_lobby(void); /* the built-in one ("" if this build has none) */ /* the folder settings.ini is in, with a trailing separator */

/* The DIP switch word for the I/O board (see docs/hardware.md). */
uint16_t settings_dip_switches(const Settings* s);

/* Volume 0..100 -> SDL stream gain (the board's output is quiet: 75 = gain 3). */
float settings_gain(int volume);
int settings_volume_from_gain(float gain);

#endif
