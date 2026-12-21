// Meteor Clock: 自機が隕石を撃つシューティングゲーム風のウォッチフェイス。
// 分が変わると中くらいの隕石を、時が変わると大きい隕石を撃ち落とす。
// 時刻は画面下に表示し、隕石の位置は時刻と関係なく決める。
#include <pebble.h>

#define CX 130
#define CY 130
#define SHIP_C GPoint(130, 116)
#define FIELD_TOP 58     // 隕石を置ける範囲（スコア表示と時刻のあいだ）
#define FIELD_BOTTOM 160

#define BIG_R 28
#define MID_R 18
#define ROCK_N 11

#define FRAME_MS 100
#define FRAMES 6
#define HIT_FRAME 4      // このコマで命中する

#define POINTS_MID 100
#define POINTS_BIG 500

#define COL_RING   GColorMidnightGreen
#define COL_STAR   GColorLightGray
#define COL_DECO   GColorDarkGray
#define COL_ROCK   GColorWhite
#define COL_SHIP   GColorWhite
#define COL_ACCENT GColorCyan
#define COL_SHOT   GColorChromeYellow
#define COL_FLAME  GColorOrange
#define COL_HUD    GColorCyan
#define COL_DATE   GColorTiffanyBlue

typedef struct {
  GPoint c;
  int r;
  GPoint pts[ROCK_N];
} Rock;

typedef struct {
  int hour, min;  // 0..23, 0..59
  int yday;
} Clock;

static Window *s_window;
static Layer *s_layer;
static GFont s_f32, s_f8;

static Clock s_now, s_prev;
static Rock s_big, s_mid, s_old_big, s_old_mid;
static char s_time[8], s_date[12];

enum { TARGET_NONE = 0, TARGET_BIG, TARGET_MID };
static int s_queue[2];
static int s_queue_len;
static int s_frame;
static AppTimer *s_timer;
static bool s_big_respawning;  // 大きい隕石を壊してから、次の隕石が出るまで

// ---------- 乱数（同じ時刻なら同じ形と位置になる） ----------
static uint32_t s_seed;
static int rnd(int lo, int hi) {
  s_seed = s_seed * 1103515245u + 12345u;
  return lo + (int)((s_seed >> 16) % (uint32_t)(hi - lo + 1));
}

static void make_shape(Rock *rock) {
  for (int i = 0; i < ROCK_N; i++) {
    const int32_t a = TRIG_MAX_ANGLE * i / ROCK_N;
    const int rr = rock->r * rnd(68, 113) / 100;
    rock->pts[i] = GPoint(rr * cos_lookup(a) / TRIG_MAX_RATIO, rr * sin_lookup(a) / TRIG_MAX_RATIO);
  }
}

static bool fits(GPoint c, int r) {
  const int dx = c.x - CX, dy = c.y - CY;
  return c.y - r >= FIELD_TOP && c.y + r <= FIELD_BOTTOM && dx * dx + dy * dy <= (118 - r) * (118 - r);
}

static int dist2(GPoint a, GPoint b) {
  return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y);
}

// 自機のまわりの空いている場所に置く。avoid と重ならないようにする
static void place_rock(Rock *rock, int r, uint32_t seed, const Rock *avoid) {
  s_seed = seed * 2654435761u + 7;
  rock->r = r;
  for (int tries = 0; tries < 60; tries++) {
    const int32_t a = TRIG_MAX_ANGLE * rnd(0, 359) / 360;
    const int d = rnd(r + 30, 100);
    const GPoint c = GPoint(SHIP_C.x + d * sin_lookup(a) / TRIG_MAX_RATIO, SHIP_C.y - d * cos_lookup(a) / TRIG_MAX_RATIO);
    if (!fits(c, r)) continue;
    if (avoid && dist2(c, avoid->c) < (r + avoid->r + 12) * (r + avoid->r + 12)) continue;
    rock->c = c;
    make_shape(rock);
    return;
  }
  rock->c = GPoint(SHIP_C.x + 70, SHIP_C.y);
  make_shape(rock);
}

static void make_rocks(const Clock *t, Rock *big, Rock *mid) {
  place_rock(big, BIG_R, (uint32_t)(t->yday * 24 + t->hour), NULL);
  place_rock(mid, MID_R, (uint32_t)((t->yday * 24 + t->hour) * 60 + t->min) + 100000u, big);
}

static int score_of(const Clock *t) {
  return (t->hour * 60 + t->min) * POINTS_MID + t->hour * POINTS_BIG;
}

// ---------- 描画 ----------
static void draw_poly(GContext *ctx, const GPoint *pts, int n, GPoint c, int scale100) {
  for (int i = 0; i < n; i++) {
    const GPoint a = pts[i], b = pts[(i + 1) % n];
    graphics_draw_line(ctx, GPoint(c.x + a.x * scale100 / 100, c.y + a.y * scale100 / 100),
                       GPoint(c.x + b.x * scale100 / 100, c.y + b.y * scale100 / 100));
  }
}

static void draw_rock(GContext *ctx, const Rock *rock, GColor color) {
  graphics_context_set_stroke_color(ctx, color);
  graphics_context_set_stroke_width(ctx, 2);
  draw_poly(ctx, rock->pts, ROCK_N, rock->c, 100);
}

static GPoint rot(GPoint c, int32_t ang, int x, int y) {
  const int32_t s = sin_lookup(ang), co = cos_lookup(ang);
  return GPoint(c.x + (x * co - y * s) / TRIG_MAX_RATIO, c.y + (x * s + y * co) / TRIG_MAX_RATIO);
}

static int32_t aim(GPoint target) {
  return atan2_lookup(target.x - SHIP_C.x, -(target.y - SHIP_C.y));
}

static void draw_ship(GContext *ctx, int32_t ang, bool thrust) {
  const GPoint c = SHIP_C;
  if (thrust) {  // 噴射の炎
    graphics_context_set_fill_color(ctx, COL_FLAME);
    const GPoint f[3] = {rot(c, ang, -5, 9), rot(c, ang, 5, 9), rot(c, ang, 0, 20)};
    GPath path = {.num_points = 3, .points = (GPoint *)f, .rotation = 0, .offset = GPointZero};
    gpath_draw_filled(ctx, &path);
  }
  const GPoint p[4] = {rot(c, ang, 0, -15), rot(c, ang, 10, 11), rot(c, ang, 0, 6), rot(c, ang, -10, 11)};
  graphics_context_set_fill_color(ctx, GColorBlack);
  GPath body = {.num_points = 4, .points = (GPoint *)p, .rotation = 0, .offset = GPointZero};
  gpath_draw_filled(ctx, &body);
  graphics_context_set_stroke_color(ctx, COL_SHIP);
  graphics_context_set_stroke_width(ctx, 2);
  draw_poly(ctx, p, 4, GPointZero, 100);
  graphics_context_set_stroke_color(ctx, COL_ACCENT);
  graphics_draw_line(ctx, rot(c, ang, 0, -6), rot(c, ang, 0, 3));
}

static void draw_text(GContext *ctx, const char *text, GFont font, GPoint center, int h, GColor color) {
  graphics_context_set_text_color(ctx, color);
  graphics_draw_text(ctx, text, font, GRect(center.x - 120, center.y - h / 2, 240, h + 4), GTextOverflowModeFill,
                     GTextAlignmentCenter, NULL);
}

static void draw_background(GContext *ctx, GRect b) {
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, b, 0, GCornerNone);
  graphics_context_set_fill_color(ctx, COL_RING);
  graphics_fill_radial(ctx, GRect(2, 2, 256, 256), GOvalScaleModeFitCircle, 2, 0, TRIG_MAX_ANGLE);

  s_seed = 7;
  graphics_context_set_stroke_color(ctx, COL_STAR);
  for (int i = 0; i < 30; i++) {
    const GPoint p = GPoint(rnd(16, 244), rnd(16, 244));
    if (dist2(p, GPoint(CX, CY)) < 122 * 122) graphics_draw_pixel(ctx, p);
  }
}

static void draw_hud(GContext *ctx, int score) {
  char buf[16];
  snprintf(buf, sizeof(buf), "SCORE %06d", score);
  draw_text(ctx, buf, s_f8, GPoint(CX, 30), 8, COL_HUD);

  // 残機 = 電池残量（25% ごとに1機）
  const BatteryChargeState bat = battery_state_service_peek();
  const int lives = bat.charge_percent <= 0 ? 0 : (bat.charge_percent + 24) / 25;
  graphics_context_set_stroke_color(ctx, bat.charge_percent <= 20 ? GColorRed : COL_SHIP);
  graphics_context_set_stroke_width(ctx, 1);
  for (int i = 0; i < lives; i++) {
    const GPoint c = GPoint(CX - (lives - 1) * 7 + i * 14, 47);
    const GPoint p[4] = {GPoint(c.x, c.y - 5), GPoint(c.x + 4, c.y + 4), GPoint(c.x, c.y + 2), GPoint(c.x - 4, c.y + 4)};
    draw_poly(ctx, p, 4, GPointZero, 100);
  }
}

// 命中後の破片と火花。k は広がり具合（%）
static void draw_burst(GContext *ctx, const Rock *rock, int k, GColor color, bool sparks) {
  graphics_context_set_stroke_color(ctx, color);
  graphics_context_set_stroke_width(ctx, 1);
  const int pieces = rock->r == BIG_R ? 7 : 5;
  s_seed = (uint32_t)rock->c.x * 31u + (uint32_t)rock->c.y;
  for (int i = 0; i < pieces; i++) {
    const int32_t a = TRIG_MAX_ANGLE * i / pieces + rnd(0, 3000);
    const int d = rock->r * k / 100;
    const GPoint c = GPoint(rock->c.x + d * sin_lookup(a) / TRIG_MAX_RATIO, rock->c.y - d * cos_lookup(a) / TRIG_MAX_RATIO);
    GPoint shard[4];
    const int s = rock->r == BIG_R ? 7 : 5;
    for (int j = 0; j < 4; j++) {
      const int32_t b = TRIG_MAX_ANGLE * j / 4 + a;
      const int rr = s * rnd(60, 110) / 100;
      shard[j] = GPoint(rr * cos_lookup(b) / TRIG_MAX_RATIO, rr * sin_lookup(b) / TRIG_MAX_RATIO);
    }
    draw_poly(ctx, shard, 4, c, 100);
  }
  if (sparks) {
    graphics_context_set_fill_color(ctx, GColorIcterine);
    for (int i = 0; i < 10; i++) {
      const int32_t a = TRIG_MAX_ANGLE * i / 10 + TRIG_MAX_ANGLE / 20;
      const int d = rock->r * (k + 25) / 100;
      graphics_fill_rect(ctx, GRect(rock->c.x + d * sin_lookup(a) / TRIG_MAX_RATIO - 1,
                                    rock->c.y - d * cos_lookup(a) / TRIG_MAX_RATIO - 1, 2, 2), 0, GCornerNone);
    }
  }
}

// 1回の撃墜のコマ。target は撃たれる隕石
static void draw_attack(GContext *ctx, const Rock *target, int frame) {
  const int32_t ang = aim(target->c);
  draw_ship(ctx, ang, frame <= 3);

  // 連射の弾: 1〜3コマ目で機首から隕石へ進む
  if (frame <= 3) {
    const GPoint from = rot(SHIP_C, ang, 0, -18);
    graphics_context_set_fill_color(ctx, COL_SHOT);
    for (int i = 0; i < 3; i++) {
      const int pos = frame * 30 - i * 30;  // %
      if (pos <= 0 || pos > 100) continue;
      const GPoint p = GPoint(from.x + (target->c.x - from.x) * pos / 100, from.y + (target->c.y - from.y) * pos / 100);
      graphics_fill_rect(ctx, GRect(p.x - 2, p.y - 2, 4, 4), 0, GCornerNone);
    }
    draw_rock(ctx, target, frame == 3 ? GColorChromeYellow : COL_ROCK);
    return;
  }

  static const int spread[] = {0, 0, 0, 0, 40, 85, 120};
  static const uint8_t color[] = {0, 0, 0, 0, GColorChromeYellowARGB8, GColorOrangeARGB8, GColorWindsorTanARGB8};
  draw_burst(ctx, target, spread[frame], (GColor){.argb = color[frame]}, frame <= 5);

  char buf[8];
  snprintf(buf, sizeof(buf), "+%d", target->r == BIG_R ? POINTS_BIG : POINTS_MID);
  draw_text(ctx, buf, s_f8, GPoint(target->c.x, target->c.y - target->r - 10 - (frame - HIT_FRAME) * 3), 8,
            COL_SHOT);
}

static void update_proc(Layer *layer, GContext *ctx) {
  graphics_context_set_antialiased(ctx, false);
  draw_background(ctx, layer_get_bounds(layer));

  const bool animating = s_queue_len > 0 && s_frame >= 1 && s_frame <= FRAMES;
  const int target = animating ? s_queue[0] : TARGET_NONE;
  const bool mid_pending = s_queue_len > 0 && s_queue[s_queue_len - 1] == TARGET_MID;
  const bool big_pending = s_queue_len > 0 && s_queue[0] == TARGET_BIG;

  // 撃たれる前の隕石は、前の時刻のものを出す
  const Rock *big = big_pending ? &s_old_big : &s_big;
  const Rock *mid = mid_pending ? &s_old_mid : &s_mid;

  graphics_context_set_stroke_color(ctx, COL_DECO);
  graphics_context_set_stroke_width(ctx, 1);
  static const struct { int16_t x, y, r; } DECO[] = {{40, 112, 8}, {222, 122, 9}, {204, 68, 7}, {62, 72, 6}};
  for (unsigned i = 0; i < ARRAY_LENGTH(DECO); i++) {
    Rock d = {.c = GPoint(DECO[i].x, DECO[i].y), .r = DECO[i].r};
    // 撃つ対象の隕石と重なる飾りは描かない
    if (dist2(d.c, big->c) < (d.r + BIG_R + 6) * (d.r + BIG_R + 6) ||
        dist2(d.c, mid->c) < (d.r + MID_R + 6) * (d.r + MID_R + 6)) {
      continue;
    }
    s_seed = 50 + i;
    make_shape(&d);
    draw_poly(ctx, d.pts, ROCK_N, d.c, 100);
  }

  // 新しい大きい隕石は、分の撃墜まで終わってから出す
  if (target != TARGET_BIG && (big_pending || !s_big_respawning)) draw_rock(ctx, big, COL_ROCK);
  if (target != TARGET_MID) draw_rock(ctx, mid, COL_ROCK);

  // スコアは命中したコマで加算する
  int score = score_of(&s_now);
  if (animating) {
    const bool hit = s_frame >= HIT_FRAME;
    if (target == TARGET_BIG) {
      score = score_of(&s_prev) + (hit ? POINTS_BIG : 0);
      if (s_now.hour == 0) score = hit ? 0 : score;
    } else if (target == TARGET_MID && !hit) {
      score = s_now.min == 0 && s_now.hour == 0 ? 0 : score - POINTS_MID;
    }
  }

  if (animating) {
    draw_attack(ctx, target == TARGET_BIG ? big : mid, s_frame);
  } else {
    draw_ship(ctx, aim(mid->c), false);
  }

  draw_hud(ctx, score);
  draw_text(ctx, s_time, s_f32, GPoint(CX, 190), 32, GColorWhite);
  draw_text(ctx, s_date, s_f8, GPoint(CX, 220), 8, COL_DATE);
}

// ---------- 時刻とアニメーション ----------
static void anim_step(void *data) {
  s_timer = NULL;
  s_frame++;
  if (s_frame > FRAMES) {
    s_queue[0] = s_queue[1];
    s_queue_len--;
    s_frame = s_queue_len > 0 ? 1 : 0;
    if (s_queue_len == 0) s_big_respawning = false;
  }
  layer_mark_dirty(s_layer);
  if (s_queue_len > 0) s_timer = app_timer_register(FRAME_MS, anim_step, NULL);
}

static void set_clock(struct tm *t) {
  s_now = (Clock){.hour = t->tm_hour, .min = t->tm_min, .yday = t->tm_yday};
  make_rocks(&s_now, &s_big, &s_mid);
  strftime(s_time, sizeof(s_time), clock_is_24h_style() ? "%H:%M" : "%I:%M", t);
  strftime(s_date, sizeof(s_date), "%a %m.%d", t);
  for (char *p = s_date; *p; p++) {
    if (*p >= 'a' && *p <= 'z') *p -= 'a' - 'A';
  }
}

static void tick_handler(struct tm *t, TimeUnits changed) {
  s_prev = s_now;
  s_old_big = s_big;
  s_old_mid = s_mid;
  set_clock(t);
  if (s_timer) {
    app_timer_cancel(s_timer);
    s_timer = NULL;
  }
  s_queue_len = 0;
  s_big_respawning = false;
  if (s_now.hour != s_prev.hour || s_now.yday != s_prev.yday) {
    s_queue[s_queue_len++] = TARGET_BIG;
    s_big_respawning = true;
  }
  if (s_now.min != s_prev.min || s_queue_len > 0) s_queue[s_queue_len++] = TARGET_MID;
  s_frame = s_queue_len > 0 ? 1 : 0;
  if (s_queue_len > 0) s_timer = app_timer_register(FRAME_MS, anim_step, NULL);
  layer_mark_dirty(s_layer);
}

static void battery_handler(BatteryChargeState state) {
  layer_mark_dirty(s_layer);
}

static void window_load(Window *window) {
  Layer *root = window_get_root_layer(window);
  s_layer = layer_create(layer_get_bounds(root));
  layer_set_update_proc(s_layer, update_proc);
  layer_add_child(root, s_layer);
}

static void window_unload(Window *window) {
  layer_destroy(s_layer);
}

static void init(void) {
  s_f32 = fonts_load_custom_font(resource_get_handle(RESOURCE_ID_FONT_PIXEL_32));
  s_f8 = fonts_load_custom_font(resource_get_handle(RESOURCE_ID_FONT_PIXEL_8));
  const time_t now = time(NULL);
  set_clock(localtime(&now));
  s_window = window_create();
  window_set_background_color(s_window, GColorBlack);
  window_set_window_handlers(s_window, (WindowHandlers){.load = window_load, .unload = window_unload});
  window_stack_push(s_window, true);
  tick_timer_service_subscribe(MINUTE_UNIT, tick_handler);
  battery_state_service_subscribe(battery_handler);
}

static void deinit(void) {
  tick_timer_service_unsubscribe();
  battery_state_service_unsubscribe();
  if (s_timer) app_timer_cancel(s_timer);
  window_destroy(s_window);
  fonts_unload_custom_font(s_f32);
  fonts_unload_custom_font(s_f8);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
