// Meteor Clock: 自機が秒針のように回り続け、向いた先の小さい隕石を撃ち落とす。
// 中くらいの隕石は分針、大きい隕石は時針の位置にあり、分・時が変わる瞬間に撃ち落とす。
#include <pebble.h>

#define CX 130
#define CY 130
#define CENTER GPoint(CX, CY)

#define BIG_ORBIT 60     // 時の隕石の中心までの距離
#define MID_ORBIT 80     // 分の隕石の中心までの距離
#define BIG_R 22
#define MID_R 16
#define ROCK_N 11

#define SMALL_N 8        // 1分あいだに出る小さい隕石の数
#define SMALL_MIN_D 32   // 小さい隕石を置く距離の範囲
#define SMALL_MAX_D 104

#define FRAME_MS 100
#define FRAMES 6
#define HIT_FRAME 4

#define MID_LEAD 5       // 分が変わる何秒前から中を撃ち始めるか
#define BIG_LEAD 10      // 時が変わる何秒前から大を撃ち始めるか
#define FIRE_MS 200      // 撃ち続けるあいだの弾の動き（1秒を5コマ）

#define POINTS_SMALL 10
#define POINTS_MID 100
#define POINTS_BIG 500

#define COL_STAR   GColorLightGray
#define COL_TICK   GColorTiffanyBlue
#define COL_ROCK   GColorWhite
#define COL_SMALL  GColorLightGray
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
  Rock rock;     // rock.c は撃たれる地点
  int sec;       // 自機がこの秒にこの隕石を向いて撃つ
  int spawn;     // この秒に画面の端から飛んでくる
  GPoint from;   // 飛んでくる出発点
} Small;

enum { VISITOR_NONE = -1, VISITOR_SAUCER, VISITOR_FREIGHTER };
typedef struct {
  int kind;
  int start, dur;  // 横切りはじめる秒と、かかる秒数
  int y;
  bool ltr;        // 左から右へ
} Visitor;

typedef struct {
  int hour, min, sec, yday;
} Clock;

static Window *s_window;
static Layer *s_layer;
static GFont s_f16, s_f8;

static Clock s_now, s_prev;
static Rock s_big, s_mid, s_old_big, s_old_mid;
static Small s_small[SMALL_N];
static Visitor s_visitor = {.kind = VISITOR_NONE};
static char s_time[8], s_date[12];

enum { TARGET_NONE = 0, TARGET_BIG, TARGET_MID };
static int s_queue[2];
static int s_queue_len;
static int s_frame;
static AppTimer *s_timer;
static AppTimer *s_fire_timer;
static int s_phase;

// ---------- 乱数（同じ時刻なら同じ形と位置になる） ----------
static uint32_t s_seed;
static int rnd(int lo, int hi) {
  s_seed = s_seed * 1103515245u + 12345u;
  return lo + (int)((s_seed >> 16) % (uint32_t)(hi - lo + 1));
}

static int32_t deg(int d10) {  // 0.1° 単位 → Pebble の角度
  return TRIG_MAX_ANGLE * d10 / 3600;
}

static GPoint polar(int32_t a, int d) {
  return GPoint(CX + d * sin_lookup(a) / TRIG_MAX_RATIO, CY - d * cos_lookup(a) / TRIG_MAX_RATIO);
}

static int dist2(GPoint a, GPoint b) {
  return (a.x - b.x) * (a.x - b.x) + (a.y - b.y) * (a.y - b.y);
}

static void make_shape(Rock *rock, uint32_t seed) {
  s_seed = seed * 2654435761u + 7;
  for (int i = 0; i < ROCK_N; i++) {
    const int32_t a = TRIG_MAX_ANGLE * i / ROCK_N;
    const int rr = rock->r * rnd(68, 113) / 100;
    rock->pts[i] = GPoint(rr * cos_lookup(a) / TRIG_MAX_RATIO, rr * sin_lookup(a) / TRIG_MAX_RATIO);
  }
}

// 時の隕石は時針、分の隕石は分針の位置に置く
static void make_rocks(const Clock *t, Rock *big, Rock *mid) {
  const uint32_t day = (uint32_t)t->yday * 24;
  big->r = BIG_R;
  big->c = polar(deg(((t->hour % 12) * 60 + t->min) * 5), BIG_ORBIT);
  make_shape(big, day + t->hour);
  mid->r = MID_R;
  mid->c = polar(deg(t->min * 60), MID_ORBIT);
  make_shape(mid, (day + t->hour) * 60 + t->min + 100000u);
}

// 自機から c へ撃つ弾が、rock をかすめるか
static bool blocked(GPoint c, const Rock *rock, int margin) {
  const int vx = c.x - CX, vy = c.y - CY, wx = rock->c.x - CX, wy = rock->c.y - CY;
  const int len2 = vx * vx + vy * vy;
  int k = len2 ? (vx * wx + vy * wy) * 100 / len2 : 0;
  if (k < 0) k = 0;
  if (k > 100) k = 100;
  const GPoint q = GPoint(CX + vx * k / 100, CY + vy * k / 100);
  return dist2(q, rock->c) < (rock->r + margin) * (rock->r + margin);
}

// 小さい隕石は1分ごとに並べ直す。自機の回る向きの少し先に置く
static void make_smalls(const Clock *t) {
  const uint32_t key = ((uint32_t)t->yday * 24 + t->hour) * 60 + t->min;
  for (int i = 0; i < SMALL_N; i++) {
    Small *sm = &s_small[i];
    for (int tries = 0; tries < 80; tries++) {
      s_seed = (key * 8 + i) * 2246822519u + tries * 97u + 3;
      const int sec = 4 + i * 6 + rnd(0, 2);  // 48秒まで。中・大を撃つ時間とは重ねない
      const int r = rnd(6, 9);
      const int d = rnd(SMALL_MIN_D, SMALL_MAX_D - r);
      const GPoint c = polar(deg(sec * 60 - 25), d);
      // 時刻と日付の文字、時と分の隕石に重ならない場所
      if (c.y - r < 34 || c.y + r > 226) continue;
      if (dist2(c, s_big.c) < (r + BIG_R + 6) * (r + BIG_R + 6)) continue;
      if (dist2(c, s_mid.c) < (r + MID_R + 6) * (r + MID_R + 6)) continue;
      if (blocked(c, &s_big, 4) || blocked(c, &s_mid, 4)) continue;  // 弾が中・大を突き抜けない
      sm->sec = sec;
      const int life = rnd(8, 14);
      sm->spawn = sec - life < 0 ? 0 : sec - life;
      sm->from = polar(deg(sec * 60 + rnd(-500, 500)), 124);
      sm->rock.c = c;
      sm->rock.r = r;
      make_shape(&sm->rock, key * 8 + i + 7);
      break;
    }
    if (sm->rock.r == 0) {  // 置けなかったら、自機が撃たない場所（-1 秒）にしておく
      sm->sec = -1;
    }
  }
}

static int kills_small(int sec) {
  int n = 0;
  for (int i = 0; i < SMALL_N; i++) {
    if (s_small[i].sec <= sec) n++;  // 置けなかった隕石（-1）は撃ったものとして数える
  }
  return n;
}

// 今日のスコア: 小 10 点、中 100 点、大 500 点
static int score_of(const Clock *t, int small_kills) {
  return (t->hour * 60 + t->min) * (POINTS_MID + POINTS_SMALL * SMALL_N) + t->hour * POINTS_BIG +
         small_kills * POINTS_SMALL;
}

// ---------- 描画 ----------
static void draw_poly(GContext *ctx, const GPoint *pts, int n, GPoint c) {
  for (int i = 0; i < n; i++) {
    const GPoint a = pts[i], b = pts[(i + 1) % n];
    graphics_draw_line(ctx, GPoint(c.x + a.x, c.y + a.y), GPoint(c.x + b.x, c.y + b.y));
  }
}

static void draw_rock(GContext *ctx, const Rock *rock, GColor color, int width) {
  graphics_context_set_stroke_color(ctx, color);
  graphics_context_set_stroke_width(ctx, width);
  draw_poly(ctx, rock->pts, ROCK_N, rock->c);
}

static GPoint rot(int32_t ang, int x, int y) {
  const int32_t s = sin_lookup(ang), co = cos_lookup(ang);
  return GPoint(CX + (x * co - y * s) / TRIG_MAX_RATIO, CY + (x * s + y * co) / TRIG_MAX_RATIO);
}

static int32_t aim(GPoint target) {
  return atan2_lookup(target.x - CX, -(target.y - CY));
}

static void draw_ship(GContext *ctx, int32_t ang, bool thrust) {
  if (thrust) {
    graphics_context_set_fill_color(ctx, COL_FLAME);
    GPoint f[3] = {rot(ang, -5, 9), rot(ang, 5, 9), rot(ang, 0, 19)};
    GPath path = {.num_points = 3, .points = f, .rotation = 0, .offset = GPointZero};
    gpath_draw_filled(ctx, &path);
  }
  GPoint p[4] = {rot(ang, 0, -15), rot(ang, 10, 11), rot(ang, 0, 6), rot(ang, -10, 11)};
  graphics_context_set_fill_color(ctx, GColorBlack);
  GPath body = {.num_points = 4, .points = p, .rotation = 0, .offset = GPointZero};
  gpath_draw_filled(ctx, &body);
  graphics_context_set_stroke_color(ctx, COL_SHIP);
  graphics_context_set_stroke_width(ctx, 2);
  draw_poly(ctx, p, 4, GPointZero);
  graphics_context_set_stroke_color(ctx, COL_ACCENT);
  graphics_draw_line(ctx, rot(ang, 0, -6), rot(ang, 0, 3));
}

static void draw_text(GContext *ctx, const char *text, GFont font, GPoint center, int h, GColor color) {
  graphics_context_set_text_color(ctx, color);
  graphics_draw_text(ctx, text, font, GRect(center.x - 120, center.y - h / 2, 240, h + 4), GTextOverflowModeFill,
                     GTextAlignmentCenter, NULL);
}

static void draw_background(GContext *ctx, GRect b) {
  graphics_context_set_fill_color(ctx, GColorBlack);
  graphics_fill_rect(ctx, b, 0, GCornerNone);

  // 外周のリング。電池が 20% 以下なら赤
  const BatteryChargeState bat = battery_state_service_peek();
  graphics_context_set_fill_color(ctx, bat.charge_percent <= 20 && !bat.is_charging ? GColorDarkCandyAppleRed
                                                                                      : GColorMidnightGreen);
  graphics_fill_radial(ctx, GRect(2, 2, 256, 256), GOvalScaleModeFitCircle, 2, 0, TRIG_MAX_ANGLE);

  // 文字盤の目盛り（12個）
  graphics_context_set_fill_color(ctx, COL_TICK);
  for (int i = 0; i < 12; i++) {
    const GPoint p = polar(TRIG_MAX_ANGLE * i / 12, 118);
    const int s = i % 3 == 0 ? 2 : 1;
    graphics_fill_rect(ctx, GRect(p.x - s, p.y - s, s * 2, s * 2), 0, GCornerNone);
  }

  s_seed = 7;
  graphics_context_set_stroke_color(ctx, COL_STAR);
  for (int i = 0; i < 30; i++) {
    const GPoint p = GPoint(rnd(16, 244), rnd(16, 244));
    if (dist2(p, CENTER) < 112 * 112) graphics_draw_pixel(ctx, p);
  }
}

// 破片と火花。k は広がり具合（%）
static void draw_burst(GContext *ctx, const Rock *rock, int k, GColor color, bool sparks) {
  graphics_context_set_stroke_color(ctx, color);
  graphics_context_set_stroke_width(ctx, 1);
  const int pieces = rock->r >= MID_R ? (rock->r == BIG_R ? 7 : 5) : 3;
  const int size = rock->r >= MID_R ? (rock->r == BIG_R ? 7 : 5) : 3;
  s_seed = (uint32_t)rock->c.x * 31u + (uint32_t)rock->c.y;
  for (int i = 0; i < pieces; i++) {
    const int32_t a = TRIG_MAX_ANGLE * i / pieces + rnd(0, 3000);
    const int d = (rock->r + 4) * k / 100;
    const GPoint c = GPoint(rock->c.x + d * sin_lookup(a) / TRIG_MAX_RATIO, rock->c.y - d * cos_lookup(a) / TRIG_MAX_RATIO);
    GPoint shard[4];
    for (int j = 0; j < 4; j++) {
      const int32_t b = TRIG_MAX_ANGLE * j / 4 + a;
      const int rr = size * rnd(60, 110) / 100;
      shard[j] = GPoint(rr * cos_lookup(b) / TRIG_MAX_RATIO, rr * sin_lookup(b) / TRIG_MAX_RATIO);
    }
    draw_poly(ctx, shard, 4, c);
  }
  if (sparks) {
    graphics_context_set_fill_color(ctx, GColorIcterine);
    for (int i = 0; i < 8; i++) {
      const int32_t a = TRIG_MAX_ANGLE * i / 8 + TRIG_MAX_ANGLE / 16;
      const int d = (rock->r + 4) * (k + 25) / 100;
      graphics_fill_rect(ctx, GRect(rock->c.x + d * sin_lookup(a) / TRIG_MAX_RATIO - 1,
                                    rock->c.y - d * cos_lookup(a) / TRIG_MAX_RATIO - 1, 2, 2), 0, GCornerNone);
    }
  }
}

static void draw_points(GContext *ctx, const Rock *rock, int points, int rise) {
  char buf[8];
  snprintf(buf, sizeof(buf), "+%d", points);
  draw_text(ctx, buf, s_f8, GPoint(rock->c.x, rock->c.y - rock->r - 8 - rise), 8, COL_SHOT);
}

// 小さい隕石: 自機が向いた秒に撃ち、次の秒まで破片が残る
static void draw_smalls(GContext *ctx, int sec, bool ship_free) {
  for (int i = 0; i < SMALL_N; i++) {
    const Small *sm = &s_small[i];
    if (sm->sec < 0 || sec < sm->spawn) continue;
    if (sec < sm->sec) {  // 飛んでくる途中
      Rock r = sm->rock;
      const int k = (sec - sm->spawn) * 100 / (sm->sec - sm->spawn);
      r.c = GPoint(sm->from.x + (sm->rock.c.x - sm->from.x) * k / 100,
                   sm->from.y + (sm->rock.c.y - sm->from.y) * k / 100);
      draw_rock(ctx, &r, COL_SMALL, 1);
      continue;
    }
    if (sec == sm->sec) {
      if (ship_free) {  // 弾
        const GPoint from = rot(aim(sm->rock.c), 0, -17);
        graphics_context_set_stroke_color(ctx, COL_SHOT);
        graphics_context_set_stroke_width(ctx, 2);
        graphics_draw_line(ctx, from, sm->rock.c);
      }
      draw_burst(ctx, &sm->rock, 60, GColorChromeYellow, true);
      draw_points(ctx, &sm->rock, POINTS_SMALL, 0);
    } else if (sec == sm->sec + 1) {
      draw_burst(ctx, &sm->rock, 120, GColorWindsorTan, false);
    }
  }
}

// ---------- 奥を横切る円盤と貨物船 ----------
static void make_visitor(const Clock *t) {
  const uint32_t key = ((uint32_t)t->yday * 24 + t->hour) * 60 + t->min;
  s_seed = key * 7919u + 11u;
  s_visitor.kind = VISITOR_NONE;
  if (rnd(0, 2) != 0) return;  // 3分に1回くらい
  s_visitor.kind = rnd(0, 1);
  s_visitor.start = rnd(3, 30);
  s_visitor.dur = rnd(9, 14);
  s_visitor.y = rnd(62, 198);
  s_visitor.ltr = rnd(0, 1);
}

// t10 は 0.2 秒単位の時刻
static bool visitor_at(int t10, GPoint *p) {
  if (s_visitor.kind == VISITOR_NONE) return false;
  const int e = t10 - s_visitor.start * 5, total = s_visitor.dur * 5;
  if (e < 0 || e > total) return false;
  const int x = -24 + 308 * e / total;
  *p = GPoint(s_visitor.ltr ? x : 260 - x, s_visitor.y + (s_visitor.kind == VISITOR_SAUCER ? (e % 10 < 5 ? 0 : 1) : 0));
  return true;
}

static void draw_visitor(GContext *ctx, int t10) {
  GPoint c;
  if (!visitor_at(t10, &c)) return;
  const int dir = s_visitor.ltr ? 1 : -1;
  graphics_context_set_stroke_width(ctx, 1);
  if (s_visitor.kind == VISITOR_SAUCER) {
    GPoint hull[6] = {GPoint(c.x - 12, c.y), GPoint(c.x - 6, c.y - 4), GPoint(c.x + 6, c.y - 4),
                      GPoint(c.x + 12, c.y), GPoint(c.x + 6, c.y + 4), GPoint(c.x - 6, c.y + 4)};
    graphics_context_set_stroke_color(ctx, GColorCadetBlue);
    draw_poly(ctx, hull, 6, GPointZero);
    graphics_draw_line(ctx, GPoint(c.x - 12, c.y), GPoint(c.x + 12, c.y));
    GPoint dome[4] = {GPoint(c.x - 4, c.y - 4), GPoint(c.x - 2, c.y - 8), GPoint(c.x + 2, c.y - 8), GPoint(c.x + 4, c.y - 4)};
    for (int i = 0; i < 3; i++) graphics_draw_line(ctx, dome[i], dome[i + 1]);
    graphics_context_set_fill_color(ctx, GColorMelon);
    for (int i = 0; i < 3; i++) {
      if ((t10 + i) % 3 == 0) graphics_fill_rect(ctx, GRect(c.x - 7 + i * 6, c.y + 1, 2, 2), 0, GCornerNone);
    }
  } else {
    // 細長い貨物船。後ろでエンジンが光る
    const int back = c.x - dir * 18, front = c.x + dir * 18;
    GPoint body[5] = {GPoint(back, c.y - 4), GPoint(front - dir * 5, c.y - 4), GPoint(front, c.y),
                      GPoint(front - dir * 5, c.y + 4), GPoint(back, c.y + 4)};
    graphics_context_set_stroke_color(ctx, GColorLiberty);
    draw_poly(ctx, body, 5, GPointZero);
    graphics_draw_rect(ctx, GRect(c.x - 7, c.y - 7, 14, 3));
    graphics_context_set_fill_color(ctx, GColorPictonBlue);
    for (int i = -2; i <= 2; i++) graphics_fill_rect(ctx, GRect(c.x + i * 5, c.y, 2, 1), 0, GCornerNone);
    graphics_context_set_fill_color(ctx, t10 % 2 ? GColorOrange : GColorRed);
    graphics_fill_rect(ctx, GRect(back - dir * 3 - 1, c.y - 2, 3, 5), 0, GCornerNone);
  }
}

// 中・大の隕石の撃墜（6コマ）
static void draw_attack(GContext *ctx, const Rock *target, int frame) {
  const int32_t ang = aim(target->c);
  draw_ship(ctx, ang, frame <= 3);
  if (frame <= 3) {
    const GPoint from = rot(ang, 0, -18);
    graphics_context_set_fill_color(ctx, COL_SHOT);
    for (int i = 0; i < 3; i++) {
      const int pos = frame * 30 - i * 30;
      if (pos <= 0 || pos > 100) continue;
      const GPoint p = GPoint(from.x + (target->c.x - from.x) * pos / 100, from.y + (target->c.y - from.y) * pos / 100);
      graphics_fill_rect(ctx, GRect(p.x - 2, p.y - 2, 4, 4), 0, GCornerNone);
    }
    draw_rock(ctx, target, frame == 3 ? GColorChromeYellow : COL_ROCK, 2);
    return;
  }
  static const int spread[] = {0, 0, 0, 0, 40, 85, 120};
  static const uint8_t color[] = {0, 0, 0, 0, GColorChromeYellowARGB8, GColorOrangeARGB8, GColorWindsorTanARGB8};
  draw_burst(ctx, target, spread[frame], (GColor){.argb = color[frame]}, frame <= 5);
  draw_points(ctx, target, target->r == BIG_R ? POINTS_BIG : POINTS_MID, (frame - HIT_FRAME) * 3);
}

// 分・時が変わる前に、中・大の隕石を狙い続ける。狙っていなければ NULL
static const Rock *siege_target(int *elapsed, int *total) {
  const int sec = s_now.sec;
  const bool big_now = s_now.min == 59 && sec >= 60 - BIG_LEAD;
  const bool mid_now = sec >= 60 - MID_LEAD;
  if (big_now && (!mid_now || sec % 2 == 0)) {
    *elapsed = sec - (60 - BIG_LEAD);
    *total = BIG_LEAD;
    return &s_big;
  }
  if (mid_now) {
    *elapsed = sec - (60 - MID_LEAD);
    *total = MID_LEAD;
    return &s_mid;
  }
  return NULL;
}

// 撃ち続ける場面: 弾が途切れず飛び、当たったところで火花と破片が散る。隕石は傷むほど色が変わる
static void draw_siege(GContext *ctx, const Rock *target, int elapsed, int total, int phase) {
  const int32_t ang = aim(target->c);
  const int32_t sn = sin_lookup(ang), cs = cos_lookup(ang);
  const GPoint hit = GPoint(target->c.x - target->r * 8 / 10 * sn / TRIG_MAX_RATIO,
                            target->c.y + target->r * 8 / 10 * cs / TRIG_MAX_RATIO);
  const int damage = (elapsed + 1) * 100 / total;
  const GColor color = damage <= 40 ? COL_ROCK : damage <= 80 ? GColorIcterine : GColorChromeYellow;
  draw_rock(ctx, target, color, 2);

  draw_ship(ctx, ang, true);
  const GPoint from = rot(ang, 0, -18);
  graphics_context_set_fill_color(ctx, COL_SHOT);
  for (int i = 0; i < 4; i++) {
    const int pct = (phase * 25 + i * 25) % 100 + 10;
    if (pct > 100) continue;
    const GPoint b = GPoint(from.x + (hit.x - from.x) * pct / 100, from.y + (hit.y - from.y) * pct / 100);
    graphics_fill_rect(ctx, GRect(b.x - 1, b.y - 1, 3, 3), 0, GCornerNone);
  }

  // 火花（当たった点のまわりを回る）と、はがれて飛ぶ破片
  graphics_context_set_fill_color(ctx, GColorIcterine);
  for (int i = 0; i < 4; i++) {
    const int32_t a = ang + TRIG_MAX_ANGLE / 2 + (i - 2) * TRIG_MAX_ANGLE / 10 + phase * TRIG_MAX_ANGLE / 23;
    const int d = 4 + (phase + i) % 3 * 3;
    graphics_fill_rect(ctx, GRect(hit.x + d * sin_lookup(a) / TRIG_MAX_RATIO - 1,
                                  hit.y - d * cos_lookup(a) / TRIG_MAX_RATIO - 1, 2, 2), 0, GCornerNone);
  }
  graphics_context_set_stroke_color(ctx, GColorOrange);
  graphics_context_set_stroke_width(ctx, 1);
  for (int i = 0; i < 2; i++) {
    const int32_t a = ang + TRIG_MAX_ANGLE / 2 + (i ? 1 : -1) * TRIG_MAX_ANGLE / 7;
    const int d = 6 + ((phase + elapsed * 2 + i * 2) % 5) * 4;
    const GPoint c = GPoint(hit.x + d * sin_lookup(a) / TRIG_MAX_RATIO, hit.y - d * cos_lookup(a) / TRIG_MAX_RATIO);
    graphics_draw_rect(ctx, GRect(c.x - 1, c.y - 1, 3, 3));
  }
}

static void update_proc(Layer *layer, GContext *ctx) {
  graphics_context_set_antialiased(ctx, false);
  draw_background(ctx, layer_get_bounds(layer));
  draw_visitor(ctx, s_now.sec * 5 + s_phase);

  const bool animating = s_queue_len > 0 && s_frame >= 1 && s_frame <= FRAMES;
  const int target = animating ? s_queue[0] : TARGET_NONE;
  const bool mid_pending = s_queue_len > 0 && s_queue[s_queue_len - 1] == TARGET_MID;
  const bool big_pending = s_queue_len > 0 && s_queue[0] == TARGET_BIG;

  // 撃たれる前は前の時刻の隕石を出す。新しい隕石は撃墜が全部終わってから出す
  const Rock *big = big_pending ? &s_old_big : &s_big;
  const Rock *mid = mid_pending ? &s_old_mid : &s_mid;
  const bool hour_changed = s_now.hour != s_prev.hour || s_now.yday != s_prev.yday;
  if (target != TARGET_BIG && !(s_queue_len > 0 && !big_pending && hour_changed)) {
    draw_rock(ctx, big, COL_ROCK, 2);
  }
  if (target != TARGET_MID) draw_rock(ctx, mid, COL_ROCK, 2);

  draw_smalls(ctx, s_now.sec, !animating);

  // スコアは命中したコマで加算する
  int score = score_of(&s_now, kills_small(s_now.sec));
  if (animating) {
    const bool hit = s_frame >= HIT_FRAME;
    if (target == TARGET_BIG) score -= POINTS_MID + (hit ? 0 : POINTS_BIG);
    if (target == TARGET_MID && !hit) score -= POINTS_MID;
    if (score < 0) score = 0;
  }

  if (animating) {
    draw_attack(ctx, target == TARGET_BIG ? big : mid, s_frame);
  } else {
    int elapsed, total;
    const Rock *siege = siege_target(&elapsed, &total);
    if (siege) {
      draw_siege(ctx, siege, elapsed, total, s_phase);
    } else {
      draw_ship(ctx, deg(s_now.sec * 60), false);
    }
  }

  char buf[16];
  snprintf(buf, sizeof(buf), "%06d", score);
  draw_text(ctx, s_date, s_f8, GPoint(CX, 20), 8, COL_DATE);
  draw_text(ctx, buf, s_f8, GPoint(CX, 31), 8, COL_HUD);
  draw_text(ctx, s_time, s_f16, GPoint(CX, 237), 16, GColorWhite);
}

// ---------- 時刻とアニメーション ----------
static void anim_step(void *data) {
  s_timer = NULL;
  s_frame++;
  if (s_frame > FRAMES) {
    s_queue[0] = s_queue[1];
    s_queue_len--;
    s_frame = s_queue_len > 0 ? 1 : 0;
  }
  layer_mark_dirty(s_layer);
  if (s_queue_len > 0) s_timer = app_timer_register(FRAME_MS, anim_step, NULL);
}

static void fire_step(void *data) {
  s_fire_timer = NULL;
  s_phase++;
  layer_mark_dirty(s_layer);
  if (s_phase < 4) s_fire_timer = app_timer_register(FIRE_MS, fire_step, NULL);
}

static void start_fire(void) {
  if (s_fire_timer) app_timer_cancel(s_fire_timer);
  s_fire_timer = NULL;
  s_phase = 0;
  int elapsed, total;
  GPoint p;
  if (siege_target(&elapsed, &total) || visitor_at(s_now.sec * 5, &p) || visitor_at(s_now.sec * 5 + 4, &p)) s_fire_timer = app_timer_register(FIRE_MS, fire_step, NULL);
}

static void set_clock(struct tm *t) {
  const bool new_minute = t->tm_min != s_now.min || t->tm_hour != s_now.hour || t->tm_yday != s_now.yday;
  s_now = (Clock){.hour = t->tm_hour, .min = t->tm_min, .sec = t->tm_sec, .yday = t->tm_yday};
  if (!new_minute && s_small[0].rock.r) return;
  make_rocks(&s_now, &s_big, &s_mid);
  memset(s_small, 0, sizeof(s_small));
  make_smalls(&s_now);
  make_visitor(&s_now);
  strftime(s_time, sizeof(s_time), clock_is_24h_style() ? "%H:%M" : "%I:%M", t);
  strftime(s_date, sizeof(s_date), "%a %m.%d", t);
  for (char *p = s_date; *p; p++) {
    if (*p >= 'a' && *p <= 'z') *p -= 'a' - 'A';
  }
}

static void tick_handler(struct tm *t, TimeUnits changed) {
  const bool new_minute = t->tm_min != s_now.min || t->tm_hour != s_now.hour || t->tm_yday != s_now.yday;
  if (!new_minute) {  // 秒だけ: 自機が回る
    s_now.sec = t->tm_sec;
    start_fire();
    layer_mark_dirty(s_layer);
    return;
  }
  if (s_fire_timer) app_timer_cancel(s_fire_timer);
  s_fire_timer = NULL;
  s_prev = s_now;
  s_old_big = s_big;
  s_old_mid = s_mid;
  set_clock(t);
  if (s_timer) {
    app_timer_cancel(s_timer);
    s_timer = NULL;
  }
  s_queue_len = 0;
  if (s_now.hour != s_prev.hour || s_now.yday != s_prev.yday) s_queue[s_queue_len++] = TARGET_BIG;
  s_queue[s_queue_len++] = TARGET_MID;
  s_frame = 1;
  s_timer = app_timer_register(FRAME_MS, anim_step, NULL);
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
  s_f16 = fonts_load_custom_font(resource_get_handle(RESOURCE_ID_FONT_PIXEL_16));
  s_f8 = fonts_load_custom_font(resource_get_handle(RESOURCE_ID_FONT_PIXEL_8));
  const time_t now = time(NULL);
  s_now.min = -1;
  set_clock(localtime(&now));
  s_window = window_create();
  window_set_background_color(s_window, GColorBlack);
  window_set_window_handlers(s_window, (WindowHandlers){.load = window_load, .unload = window_unload});
  window_stack_push(s_window, true);
  tick_timer_service_subscribe(SECOND_UNIT, tick_handler);
  battery_state_service_subscribe(battery_handler);
}

static void deinit(void) {
  tick_timer_service_unsubscribe();
  battery_state_service_unsubscribe();
  if (s_timer) app_timer_cancel(s_timer);
  if (s_fire_timer) app_timer_cancel(s_fire_timer);
  window_destroy(s_window);
  fonts_unload_custom_font(s_f16);
  fonts_unload_custom_font(s_f8);
}

int main(void) {
  init();
  app_event_loop();
  deinit();
}
