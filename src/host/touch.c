// On-screen controls for touch screens (see touch.h).
//
// Layout, in units of the window height and inside the display's safe area:
//   left     the stick: it centres where the thumb lands, anywhere in the lower left
//   right    A, B and Turbo, close enough that one thumb can hold two of them (Turbo + A)
//   top      Coin and Start in the middle, Menu at the right
// Shown from the start on Android, elsewhere after the first touch; hidden again by a key or a
// gamepad button. The in-game menu itself is used through SDL's touch-as-mouse events.
#include "touch.h"

#include <math.h>
#include <string.h>

#include <SDL3/SDL.h>

#include "ui_gl.h"

enum { ROLE_NONE, ROLE_STICK, ROLE_BUTTONS, ROLE_START, ROLE_COIN, ROLE_MENU };
enum { MAX_FINGERS = 10 };

typedef struct {
  int used, role;
  SDL_TouchID touch;
  SDL_FingerID id;
  float x, y; /* window pixels */
} Finger;

typedef struct {
  float u;                      /* unit: the smaller of the height and half the width */
  float x0, y0, x1, y1;         /* safe area, pixels */
  float stick_x, stick_y, stick_r; /* resting place of the stick */
  float ax, ay, bx, by, tx, ty, btn_r; /* A, B, Turbo */
  float coin_x, start_x, menu_x, top_y, pill_w, pill_h;
} Layout;

static struct {
  Finger f[MAX_FINGERS];
  int visible, known;
  int menu;
  float base_x, base_y; /* where the stick was grabbed */
  SDL_Window* window;
  int ww, wh;
} T;

static void layout(SDL_Window* w, Layout* L) {
  int ww, wh, pw, ph;
  SDL_GetWindowSizeInPixels(w, &ww, &wh);
  SDL_GetWindowSize(w, &pw, &ph);
  const float k = pw > 0 ? (float)ww / pw : 1.0f; /* safe area is in window coordinates */
  SDL_Rect safe = {0, 0, pw, ph};
  SDL_GetWindowSafeArea(w, &safe);
  L->x0 = safe.x * k, L->y0 = safe.y * k, L->x1 = (safe.x + safe.w) * k, L->y1 = (safe.y + safe.h) * k;
  if (L->x1 - L->x0 < 16 || L->y1 - L->y0 < 16) L->x0 = 0, L->y0 = 0, L->x1 = (float)ww, L->y1 = (float)wh;
  const float sw = L->x1 - L->x0, sh = L->y1 - L->y0;
  const float u = L->u = fminf(sh, sw * 0.5f);
  L->stick_r = 0.15f * u;
  L->stick_x = L->x0 + 0.26f * u;
  L->stick_y = L->y1 - 0.27f * u;
  L->btn_r = 0.088f * u;
  L->ax = L->x1 - 0.15f * u, L->ay = L->y1 - 0.24f * u;
  L->bx = L->x1 - 0.36f * u, L->by = L->y1 - 0.15f * u;
  L->tx = L->x1 - 0.32f * u, L->ty = L->y1 - 0.38f * u;
  L->pill_w = 0.22f * u, L->pill_h = 0.085f * u;
  L->top_y = L->y0 + 0.075f * u;
  const float mid = (L->x0 + L->x1) * 0.5f;
  L->coin_x = mid - 0.14f * u;
  L->start_x = mid + 0.14f * u;
  L->menu_x = L->x1 - 0.16f * u;
  T.ww = ww, T.wh = wh;
}

static int in_pill(const Layout* L, float cx, float x, float y) {
  /* generous: small targets at the top of a phone */
  return fabsf(x - cx) <= L->pill_w * 0.62f && fabsf(y - L->top_y) <= L->pill_h * 0.95f;
}

static int near_btn(const Layout* L, float cx, float cy, float x, float y) {
  const float r = L->btn_r * 1.38f; /* the three reaches overlap: a thumb between two holds both */
  return (x - cx) * (x - cx) + (y - cy) * (y - cy) <= r * r;
}

static int buttons_at(const Layout* L, float x, float y) {
  return (near_btn(L, L->ax, L->ay, x, y) ? 1 : 0) | (near_btn(L, L->bx, L->by, x, y) ? 2 : 0) |
         (near_btn(L, L->tx, L->ty, x, y) ? 4 : 0);
}

static Finger* find(SDL_TouchID touch, SDL_FingerID id, int add) {
  Finger* free_f = NULL;
  for (int i = 0; i < MAX_FINGERS; ++i) {
    if (T.f[i].used && T.f[i].touch == touch && T.f[i].id == id) return &T.f[i];
    if (!T.f[i].used && !free_f) free_f = &T.f[i];
  }
  if (!add || !free_f) return NULL;
  memset(free_f, 0, sizeof *free_f);
  free_f->used = 1, free_f->touch = touch, free_f->id = id;
  return free_f;
}

static int role_held(int role) {
  for (int i = 0; i < MAX_FINGERS; ++i)
    if (T.f[i].used && T.f[i].role == role) return 1;
  return 0;
}

void touch_reset(void) { memset(T.f, 0, sizeof T.f); }

void touch_event(const SDL_Event* e) {
  if (!T.known) { /* phones start with the controls on screen */
    T.known = 1;
#ifdef __ANDROID__
    T.visible = 1;
#endif
  }
  switch (e->type) {
    case SDL_EVENT_KEY_DOWN:
      if (e->key.key != SDLK_AC_BACK && T.visible) { T.visible = 0; touch_reset(); }
      return;
    case SDL_EVENT_GAMEPAD_BUTTON_DOWN:
      if (T.visible) { T.visible = 0; touch_reset(); }
      return;
    case SDL_EVENT_FINGER_DOWN: case SDL_EVENT_FINGER_MOTION: case SDL_EVENT_FINGER_UP: case SDL_EVENT_FINGER_CANCELED:
      break;
    default: return;
  }
  SDL_Window* w = SDL_GetWindowFromID(e->tfinger.windowID);
  if (!w) w = T.window;
  if (!w) return;
  T.window = w;
  Layout L;
  layout(w, &L);
  const float x = e->tfinger.x * T.ww, y = e->tfinger.y * T.wh;
  if (e->type == SDL_EVENT_FINGER_UP || e->type == SDL_EVENT_FINGER_CANCELED) {
    Finger* f = find(e->tfinger.touchID, e->tfinger.fingerID, 0);
    if (f) f->used = 0;
    return;
  }
  if (e->type == SDL_EVENT_FINGER_MOTION) {
    Finger* f = find(e->tfinger.touchID, e->tfinger.fingerID, 0);
    if (f) f->x = x, f->y = y;
    return;
  }
  if (!T.visible) { T.visible = 1; return; } /* the first touch only brings the controls up */
  Finger* f = find(e->tfinger.touchID, e->tfinger.fingerID, 1);
  if (!f) return;
  f->x = x, f->y = y;
  if (in_pill(&L, L.menu_x, x, y)) { f->role = ROLE_MENU; T.menu = 1; }
  else if (in_pill(&L, L.start_x, x, y)) f->role = ROLE_START;
  else if (in_pill(&L, L.coin_x, x, y)) f->role = ROLE_COIN;
  else if (buttons_at(&L, x, y)) f->role = ROLE_BUTTONS;
  else if (x < (L.x0 + L.x1) * 0.5f && y > L.y0 + (L.y1 - L.y0) * 0.22f && !role_held(ROLE_STICK)) {
    f->role = ROLE_STICK;
    /* the stick centres under the thumb, but stays whole on the screen */
    T.base_x = fminf(fmaxf(x, L.x0 + L.stick_r), L.x1 - L.stick_r);
    T.base_y = fminf(fmaxf(y, L.y0 + L.stick_r), L.y1 - L.stick_r);
  }
  else f->role = ROLE_NONE;
}

void touch_state(TouchState* out) {
  memset(out, 0, sizeof *out);
  if (!T.visible || !T.window) return;
  Layout L;
  layout(T.window, &L);
  for (int i = 0; i < MAX_FINGERS; ++i) {
    const Finger* f = &T.f[i];
    if (!f->used) continue;
    if (f->role == ROLE_STICK) {
      float dx = (f->x - T.base_x) / L.stick_r, dy = (f->y - T.base_y) / L.stick_r;
      const float len = sqrtf(dx * dx + dy * dy);
      if (len > 1.0f) dx /= len, dy /= len;
      /* a small dead zone, then the full range before the rim: the cabinet's stick has 7 steps */
      const float dz = 0.18f, m = sqrtf(dx * dx + dy * dy);
      if (m > dz) {
        const float g = fminf((m - dz) / (0.85f - dz), 1.0f) / m;
        out->ax = fmaxf(-1.0f, fminf(1.0f, dx * g * 1.2f));
        out->ay = fmaxf(-1.0f, fminf(1.0f, dy * g * 1.2f));
        out->analog = 1;
      }
    } else if (f->role == ROLE_BUTTONS) {
      const int b = buttons_at(&L, f->x, f->y);
      out->a |= b & 1, out->b |= (b >> 1) & 1, out->turbo |= (b >> 2) & 1;
    } else if (f->role == ROLE_START) out->start = 1;
    else if (f->role == ROLE_COIN) out->coin = 1;
  }
}

int touch_take_menu(void) {
  const int m = T.menu;
  T.menu = 0;
  return m;
}

static void circle(float cx, float cy, float r, int held, const char* label, float px) {
  const UiBox b = {held ? 0x70FFFFFFu : 0x2CFFFFFFu, held ? 0x58C8D8FFu : 0x20B0C0E0u, held ? 0xE0FFFFFFu : 0x80FFFFFFu,
                   r, fmaxf(2.0f, r * 0.06f), 0, 0, 0};
  ui_box(cx - r, cy - r, r * 2, r * 2, &b);
  if (!label) return;
  UiText t;
  memset(&t, 0, sizeof t);
  t.font = UI_FONT_DISPLAY;
  t.px = px;
  t.top = t.bottom = held ? 0xFFFFFFFFu : 0xB8FFFFFFu;
  t.shadow = px * 0.06f;
  t.shadow_col = 0x80000000u;
  ui_text(&t, cx, cy, UI_ALIGN_CENTER, label);
}

static void pill(const Layout* L, float cx, int held, const char* label) {
  const UiBox b = {held ? 0x70FFFFFFu : 0x2CFFFFFFu, held ? 0x58C8D8FFu : 0x20B0C0E0u, held ? 0xE0FFFFFFu : 0x70FFFFFFu,
                   L->pill_h * 0.5f, fmaxf(2.0f, L->pill_h * 0.05f), 0, 0, 0};
  ui_box(cx - L->pill_w * 0.5f, L->top_y - L->pill_h * 0.5f, L->pill_w, L->pill_h, &b);
  UiText t;
  memset(&t, 0, sizeof t);
  t.font = UI_FONT_DISPLAY;
  t.px = L->pill_h * 0.5f;
  t.top = t.bottom = held ? 0xFFFFFFFFu : 0xB8FFFFFFu;
  t.shadow = t.px * 0.06f;
  t.shadow_col = 0x80000000u;
  ui_text(&t, cx, L->top_y, UI_ALIGN_CENTER, label);
}

void touch_draw(SDL_Window* window) {
  if (!T.known) { SDL_Event none = {0}; touch_event(&none); }
  T.window = window;
  if (!T.visible || ui_init() != 0) return;
  Layout L;
  layout(window, &L);
  TouchState s;
  touch_state(&s);
  ui_begin(T.ww, T.wh);
  /* stick: a ring where it rests (or was grabbed) and the knob */
  const int grabbed = role_held(ROLE_STICK);
  const float sx = grabbed ? T.base_x : L.stick_x, sy = grabbed ? T.base_y : L.stick_y;
  {
    const UiBox ring = {0x18FFFFFFu, 0x10B0C0E0u, 0x60FFFFFFu, L.stick_r, fmaxf(2.0f, L.stick_r * 0.035f), 0, 0, 0};
    ui_box(sx - L.stick_r, sy - L.stick_r, L.stick_r * 2, L.stick_r * 2, &ring);
    float kx = sx, ky = sy;
    for (int i = 0; grabbed && i < MAX_FINGERS; ++i)
      if (T.f[i].used && T.f[i].role == ROLE_STICK) {
        float dx = T.f[i].x - sx, dy = T.f[i].y - sy;
        const float len = sqrtf(dx * dx + dy * dy);
        if (len > L.stick_r) dx *= L.stick_r / len, dy *= L.stick_r / len;
        kx = sx + dx, ky = sy + dy;
      }
    circle(kx, ky, L.stick_r * 0.45f, grabbed, NULL, 0);
  }
  circle(L.ax, L.ay, L.btn_r, s.a, "A", L.btn_r * 0.8f);
  circle(L.bx, L.by, L.btn_r, s.b, "B", L.btn_r * 0.8f);
  circle(L.tx, L.ty, L.btn_r, s.turbo, "TURBO", L.btn_r * 0.38f);
  pill(&L, L.coin_x, s.coin, "COIN");
  pill(&L, L.start_x, s.start, "START");
  pill(&L, L.menu_x, role_held(ROLE_MENU), "MENU");
  ui_end();
}
