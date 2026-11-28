// Host input: keyboard and gamepads -> I/O ASIC inputs (see input.c for the key map).
#ifndef NBA_INPUT_H
#define NBA_INPUT_H

#include <stdint.h>

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_gamepad.h>

void input_init(void);
void input_event(const SDL_Event* e);
/* Everything the cabinet's controls feed the game in one emulated vblank: the three input ports
   (active high here) and each player's 49-way stick (x | y << 4, 0..6 each, 3 = centre). This is
   the unit that recordings store and that netplay peers will exchange. */
typedef struct {
  uint16_t sys, in1, in2;
  uint8_t stick[4];
} InputFrame;

void input_sample(uint64_t frame, InputFrame* out); /* read the local controls, after events were pumped */
void input_apply(const InputFrame* in);             /* hand them to the I/O ASIC */
/* One cabinet player's part of a frame as 16 bits (netplay): stick in bits 0-7, then A, B,
   Turbo, Start, Coin in bits 8-12. */
enum { INPUT_PLAYER_NEUTRAL = 0x33 };
uint16_t input_player_get(const InputFrame* in, int player);
void input_player_set(InputFrame* in, int player, uint16_t v);
void input_hold_until_released(void); /* ignore buttons until all are up (after the menu) */
uint32_t input_pad_held(SDL_Gamepad* g); /* held inputs as bits (see settings.h PAD_LT) */

#endif
