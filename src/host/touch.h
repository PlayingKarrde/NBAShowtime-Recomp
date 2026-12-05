// On-screen controls for touch screens: player 1's stick and buttons, Start, Coin and Menu.
#ifndef NBA_TOUCH_H
#define NBA_TOUCH_H

#include <SDL3/SDL_events.h>
#include <SDL3/SDL_video.h>

typedef struct {
  float ax, ay;  /* stick, -1..1 */
  int analog;    /* the stick is held */
  int a, b, turbo, start, coin;
} TouchState;

/* Finger events move the controls; a key or gamepad button hides them (until the next touch). */
void touch_event(const SDL_Event* e);
void touch_state(TouchState* out);
int touch_take_menu(void); /* the Menu button was tapped since the last call */
void touch_reset(void);    /* forget the fingers (their events went elsewhere: the menu, another app) */
void touch_draw(SDL_Window* window); /* over the game frame, before the swap */

#endif
