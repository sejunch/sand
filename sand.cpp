// 모래 시뮬레이터
//
// 픽셀 하나하나가 물질이고, 매 프레임 규칙에 따라 스스로 움직인다.
// 규칙은 픽셀 하나당 몇 줄뿐인데 화면 전체는 살아 있는 것처럼 보인다.
//
// 빌드: make
// 실행: ./sand

#include <SDL2/SDL.h>

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <unordered_map>
#include <vector>

// ─────────────────────────────────────────────────────────────
// 크기
// ─────────────────────────────────────────────────────────────

static const int W     = 320;   // 그리드 가로 (칸)
static const int H     = 180;   // 그리드 세로 (칸)
static const int SCALE = 4;     // 기본 배율. 이때 세상 전체가 창에 딱 들어간다
static const int VIEW_W = W * SCALE;   // 시뮬 화면 크기 (창 크기는 안 변한다)
static const int VIEW_H = H * SCALE;

// 확대 단계. 4 는 전체가 보이는 상태라 그보다 더 못 줄인다.
static const int ZOOMS[] = { 4, 6, 8, 12, 16 };
static const int ZOOM_N  = 5;

// ─────────────────────────────────────────────────────────────
// 물질
// ─────────────────────────────────────────────────────────────

static const int AMBIENT = 20;   // 바깥 온도 (섭씨)

enum Mat : uint8_t {
    EMPTY, SAND, WATER, STONE, OIL, WOOD, METAL, GLASS,
    ICE, LAVA, MOLTEN, GUNPOWDER, PLANT, ACID,
    WIRE, POWER, G_AND, G_OR, G_NOT, G_XOR,
    FIRE, BFIRE, SPARK, SMOKE, STEAM, MAT_COUNT
};

static inline bool isFire(Mat m) { return m == FIRE || m == BFIRE; }
static inline bool isGate(Mat m) { return m >= G_AND && m <= G_XOR; }

// 배선을 타는 신호의 최대 세기. 한 칸 갈 때마다 1씩 줄고, 0이 되면 거기서 끊긴다.
//
// 줄어들게 해 두는 것이 중요하다. 안 그러면 고리 모양으로 이은 선이
// 스스로를 먹여 살려서 전원 없이도 영영 켜져 있는다.
//
// 처음엔 64로 뒀는데, 화면이 320칸이라 선을 조금만 길게 그으면 도중에 죽어서
// 고장 난 것처럼 보였다. 실제로 닿을 수 있는 길이보다 넉넉히 크게 잡는다.
// 밝기는 전원에서 몇 칸 왔는지로 그리므로 눈에 보이는 것은 그대로다.
static const int SIG_MAX = 4000;

// 게이트가 내보내는 방향. var 에 0~3 으로 들고 있다.
// 입력은 늘 이 방향의 수직 두 쪽이다 (아래로 내보내면 좌우로 받는다).
static const int GDX[4] = {  0, -1,  0,  1 };   // 아래, 왼쪽, 위, 오른쪽
static const int GDY[4] = {  1,  0, -1,  0 };
static const char* const GDIR[4] = { "아래", "왼쪽", "위", "오른쪽" };

// 게이트 부품 크기. 몸통은 (2*GATE_R+1) 칸 사각형이고, 입출력 꽁다리는
// 몸통 바로 바깥(GATE_R+1)부터 나간다. var 의 4비트가 켜져 있으면
// 판단하지 않는 장식 몸통이다 — 판단은 한가운데 칸 하나만 한다.
static const int GATE_R   = 1;
static const int GATE_PIN = GATE_R + 1;
static const int GATE_LEG = 3;   // 꽁다리 길이

enum Kind : uint8_t {
    K_EMPTY,    // 공기
    K_STATIC,   // 안 움직임 (돌, 나무, 금속, 유리, 얼음)
    K_POWDER,   // 쌓임 (모래)
    K_LIQUID,   // 퍼짐 (물, 기름, 용암, 녹은유리)
    K_GAS,      // 위로 뜸 (불, 연기, 증기)
};

struct Info {
    const char* name;
    uint32_t    color;
    uint8_t     density;    // 클수록 무겁다. 무거운 것이 가벼운 것을 밀어내며 가라앉는다
    Kind        kind;
    uint8_t     disperse;   // 액체는 잘 퍼지는 정도(끈적함의 반대), 기체는 옆으로 번지는 칸 수
    uint8_t     shade;      // 칸마다 색을 얼마나 흔들지 (0이면 균일)
    uint8_t     cond;       // 열이 얼마나 잘 통하나 (0~255)
    int16_t     spawnT;     // 새로 놓을 때의 온도
    int16_t     ignite;     // 이 온도를 넘으면 스스로 불붙는다 (0 = 안 붙음)
    uint8_t     cool;       // 복사로 식는 빠르기 (0 = 안 식음)
    uint8_t     heat;       // 열용량. 클수록 온도가 천천히 바뀐다
};

// 밀도: 기름 4 < 물 5 < 녹은유리 7 < 용암 8 < 모래 9.
// 그래서 기름이 물 위에 뜨고, 용암은 물에 가라앉는다.
//
// 전도율: 나무 15 → 금속 200. 금속 막대 한쪽 끝을 달구면 반대쪽까지 금방 간다.
static const Info INFO[MAT_COUNT] = {
    //             이름          색       밀도  종류      퍼짐 얼룩 전도  기본온도 발화점  식음 열용량
    /* EMPTY  */ { "공기",     0x101014,   0, K_EMPTY,  0,  0, 90,   20,   0,  60, 1 },
    /* SAND   */ { "모래",     0xC8A44C,   9, K_POWDER, 0, 14,  60,   20,   0,  40, 1 },
    /* WATER  */ { "물",       0x2E63D8,   5, K_LIQUID, 5,  8,  90,   20,   0,  30, 3 },
    /* STONE  */ { "돌",       0x70707A, 255, K_STATIC, 0, 12,  70,   20,   0,  40, 2 },
    /* OIL    */ { "기름",     0x4C3A1E,   4, K_LIQUID, 2,  6,  50,   20, 200,  35, 1 },
    /* WOOD   */ { "나무",     0x6E4526, 255, K_STATIC, 0, 12,  15,   20, 300,  30, 1 },
    /* METAL  */ { "금속",     0xA8AEB8, 255, K_STATIC, 0,  8, 200,   20,   0,  12, 1 },
    /* GLASS  */ { "유리",     0x9FC6D8, 255, K_STATIC, 0,  5,  60,   20,   0,  40, 2 },
    /* ICE    */ { "얼음",     0xA8D8F0, 255, K_STATIC, 0,  6, 100,  -60,   0,  20, 2 },
    /* LAVA   */ { "용암",     0xE04A10,   8, K_LIQUID, 1,  8,  30, 1400,   0,   3, 4 },
    /* MOLTEN */ { "녹은유리", 0xE8A030,   7, K_LIQUID, 1,  6,  35, 1600,   0,   4, 4 },
    /* GUNPWD */ { "화약",     0x4E4636,   9, K_POWDER, 0, 10,  55,   20, 150,  40, 1 },
    /* PLANT  */ { "식물",     0x3C8A34, 255, K_STATIC, 0, 12,  25,   20, 250,  30, 1 },
    /* ACID   */ { "산",       0xB4F028,   6, K_LIQUID, 4,  8,  70,   20,   0,  35, 1 },
    /* WIRE   */ { "배선",     0xB87840, 255, K_STATIC, 0,  5, 200,   20,   0,  12,  1 },
    /* POWER  */ { "전원",     0x44E068, 255, K_STATIC, 0,  4, 120,   20,   0,  30,  2 },
    /* G_AND  */ { "AND",      0xE08430, 255, K_STATIC, 0,  0, 100,   20,   0,  30,  2 },
    /* G_OR   */ { "OR",       0x3C78E0, 255, K_STATIC, 0,  0, 100,   20,   0,  30,  2 },
    /* G_NOT  */ { "NOT",      0xE04858, 255, K_STATIC, 0,  0, 100,   20,   0,  30,  2 },
    /* G_XOR  */ { "XOR",      0xA858E0, 255, K_STATIC, 0,  0, 100,   20,   0,  30,  2 },
    /* FIRE   */ { "불",       0xFF7018,   1, K_GAS,    1,  0, 120,  900,   0,   0, 1 },
    /* BFIRE  */ { "파란불",   0x64A8FF,   1, K_GAS,    1,  0, 160, 2000,   0,   0, 1 },
    /* SPARK  */ { "전기",     0xFFF090,   1, K_GAS,    0,  0, 255,  700,   0,   0, 1 },
    /* SMOKE  */ { "연기",     0x40404A,   1, K_GAS,    1, 10,  40,  200,   0,  50, 1 },
    /* STEAM  */ { "증기",     0xB4C8DC,   1, K_GAS,    2,  8,  25,  140,   0,  45, 1 },
};

// 액체는 칸을 차지했다/안 했다로 보지 않고 "얼마나 들었나" 로 본다.
// 칸을 통째로 옮기는 방식으로는 그릇에 부은 물이 봉긋한 언덕으로 굳는데,
// 이건 그 방식의 알려진 한계다. 양으로 다루면 저절로 풀린다.
static const int32_t MASS_FULL     = 1000;  // 꽉 찬 한 칸
static const int32_t MASS_COMPRESS = 300;    // 아래 칸은 이만큼 더 담는다 — 이것이 수압이 된다
static const int     FLOW_PASSES   = 4;      // 한 프레임에 흐름을 몇 번 풀지
static const int32_t MASS_MIN      = 3;     // 이보다 적으면 마른 것으로 친다
static const int32_t MASS_SPEED    = 1000;  // 한 프레임에 옮길 수 있는 최대량

struct Cell {
    Mat     m    = EMPTY;
    uint8_t life = 0;         // 불·연기는 남은 수명. 상태변화 중인 것은 버틴 프레임 수
    uint8_t var  = 0;         // 칸마다 색을 조금씩 다르게 하는 값 (0~15)
    int16_t mass = 0;         // 액체가 담긴 양 (MASS_FULL 이 한 칸 가득)
    int16_t temp = AMBIENT;   // 섭씨
};

// 수도꼭지. 매 프레임 제 자리에 물질을 하나씩 뱉는다.
struct Faucet { int16_t x, y; Mat m; };
static std::vector<Faucet> faucets;
static bool  isFaucet[W * H];

static Cell    grid[W * H];
static bool    moved[W * H];   // 이번 프레임에 이미 움직인 칸
static int16_t tnext[W * H];   // 열 확산용 다음 프레임 온도

static inline int idx(int x, int y) { return y * W + x; }
static inline bool inside(int x, int y) { return x >= 0 && x < W && y >= 0 && y < H; }

// 위·아래·왼·오른쪽
static const int DX4[4] = { 0, 0, -1, 1 };
static const int DY4[4] = { -1, 1, 0, 0 };
static const int DX8[8] = { 0, 0, -1, 1, -1, 1, -1, 1 };
static const int DY8[8] = { -1, 1, 0, 0, -1, -1, 1, 1 };

// ─────────────────────────────────────────────────────────────
// 난수 (xorshift32 — rand() 보다 훨씬 빠르다. 픽셀마다 부르므로 중요)
// ─────────────────────────────────────────────────────────────

static uint32_t rngState = 0x9E3779B9u;

static inline uint32_t rnd() {
    rngState ^= rngState << 13;
    rngState ^= rngState >> 17;
    rngState ^= rngState << 5;
    return rngState;
}

static inline bool chance(int oneIn) { return (rnd() % oneIn) == 0; }

// ─────────────────────────────────────────────────────────────
// 칸 만들기
// ─────────────────────────────────────────────────────────────

// 불과 연기만 수명으로 죽는다. 증기는 식어서 물로 돌아가므로 수명이 없다.
static uint8_t startLife(Mat m) {
    switch (m) {
        case FIRE:  return 40 + rnd() % 40;
        case BFIRE: return 90 + rnd() % 60;    // 더 뜨겁고 더 오래 간다
        case SPARK: return 120 + rnd() % 80;
        case SMOKE: return 70 + rnd() % 60;
        default:    return 0;
    }
}

static void put(int x, int y, Mat m) {
    Cell& c = grid[idx(x, y)];
    c.m    = m;
    c.life = startLife(m);
    c.var  = rnd() & 15;
    c.mass = (INFO[m].kind == K_LIQUID) ? (int16_t)MASS_FULL : 0;
    c.temp = INFO[m].spawnT;
}

// 물질만 바꾸고 온도는 그대로 둔다. 상태변화에 쓴다.
static void become(Cell& c, Mat m, int16_t t) {
    c.m    = m;
    c.life = startLife(m);
    c.var  = rnd() & 15;
    c.mass = (INFO[m].kind == K_LIQUID) ? (int16_t)MASS_FULL : 0;
    c.temp = t;
}

// ─────────────────────────────────────────────────────────────
// 이동
// ─────────────────────────────────────────────────────────────

// (x,y) 를 (nx,ny) 로 옮긴다.
// 목적지가 비었거나 더 가벼운 유체면 서로 자리를 바꾼다.
//
// 지뢰: 한 프레임에 같은 픽셀이 두 번 움직이면 순간이동한 것처럼 보인다.
//       그래서 옮긴 자리에 moved 표시를 남기고, 표시된 칸은 다시 건드리지 않는다.
static bool trySwap(int x, int y, int nx, int ny) {
    if (!inside(nx, ny)) return false;

    Cell& a = grid[idx(x, y)];
    Cell& b = grid[idx(nx, ny)];

    if (moved[idx(nx, ny)]) return false;

    if (b.m != EMPTY) {
        // 고체는 절대 못 밀어낸다. 유체끼리만 밀도로 자리를 바꾼다.
        Kind bk = INFO[b.m].kind;
        if (bk == K_STATIC || bk == K_POWDER) return false;
        if (INFO[a.m].density <= INFO[b.m].density) return false;
    }

    std::swap(a, b);
    moved[idx(nx, ny)] = true;
    moved[idx(x, y)]   = true;
    return true;
}

// 낙하는 한 프레임에 한 칸이다.
//
// 떨어질수록 빨라지게도 해 봤는데, 오래 떨어진 아래쪽 칸이 위쪽보다 빨라서
// 물줄기가 늘어나다 점선으로 끊긴다. 실제 물줄기도 그렇게 가늘어지긴 하지만
// 한 칸이 한 픽셀이라 물방울이 아니라 잡티로 보인다. 이어져 보이는 쪽이 낫다.

// 모래: 아래로. 막히면 왼쪽아래/오른쪽아래.
static void updPowder(int x, int y) {
    if (trySwap(x, y, x, y + 1)) return;

    int d = (rnd() & 1) ? 1 : -1;
    if (trySwap(x, y, x + d, y + 1)) return;
    trySwap(x, y, x - d, y + 1);
}

// 물·기름·용암: 모래와 같고, 아래가 다 막히면 옆으로 흐른다.
static void updLiquid(int x, int y) {
    if (trySwap(x, y, x, y + 1)) return;
    int d = (rnd() & 1) ? 1 : -1;
    if (trySwap(x, y, x + d, y + 1)) return;
    if (trySwap(x, y, x - d, y + 1)) return;

    // 한 프레임에 한 칸씩만 흐르면 수면이 영영 평평해지지 않는다.
    int disp = INFO[grid[idx(x, y)].m].disperse;
    int cx   = x;
    for (int i = 0; i < disp; ++i) {
        if (!trySwap(cx, y, cx + d, y)) break;
        cx += d;
    }
}

// 연기·증기: 위로. 연기는 수명이 다하면 사라지고, 증기는 식어서 물이 된다.
static void updGas(int x, int y) {
    Cell& c = grid[idx(x, y)];
    if (c.m == SMOKE && c.life > 0 && --c.life == 0) { c.m = EMPTY; return; }

    if (trySwap(x, y, x, y - 1)) return;
    int d = (rnd() & 1) ? 1 : -1;
    if (trySwap(x, y, x + d, y - 1)) return;
    if (trySwap(x, y, x - d, y - 1)) return;

    int disp = INFO[c.m].disperse;
    int cx   = x;
    for (int i = 0; i < disp; ++i) {
        if (!trySwap(cx, y, cx + d, y)) break;
        cx += d;
    }
}


// 불: 이제 옆 칸에 직접 옮겨붙지 않는다. 그냥 900도인 것이고,
//     열이 퍼져서 나무·기름이 제 발화점을 넘으면 스스로 붙는다.
//     여기 남은 일은 물에 꺼지는 것과, 다 타면 연기가 되는 것뿐이다.
static void updFire(int x, int y) {
    Cell& c = grid[idx(x, y)];

    for (int i = 0; i < 4; ++i) {
        int nx = x + DX4[i], ny = y + DY4[i];
        if (!inside(nx, ny)) continue;
        Cell& n = grid[idx(nx, ny)];
        if (n.m == WATER || n.m == ICE) {
            // 물에 닿으면 꺼진다. 불 자신이 증기가 되면 안 된다 —
            // 불 꼭지를 물에 담그면 없던 물이 계속 생겨난다.
            // 불은 사라지고 열만 남겨서, 끓이는 일은 열이 하게 한다.
            int16_t t = c.temp;
            n.temp = std::max<int16_t>(n.temp, (int16_t)(n.temp + (t - n.temp) / 3));
            c.m = EMPTY; c.mass = 0; c.temp = t;
            return;
        }
    }

    if (c.life > 0 && --c.life == 0) {
        // 다 타도 열은 남는다. 달군 것이 바로 식으면 안 되니까.
        int16_t t = c.temp;
        if (chance(2)) put(x, y, SMOKE);
        else           c.m = EMPTY;
        c.temp = t;
        return;
    }

    // 탈 것에 붙어 있는 동안은 그 자리에서 탄다.
    // 바로 떠 버리면 연료를 데울 새가 없어서 불이 안 번진다.
    for (int i = 0; i < 4; ++i) {
        int nx = x + DX4[i], ny = y + DY4[i];
        if (inside(nx, ny) && INFO[grid[idx(nx, ny)].m].ignite) return;
    }

    // 아니면 위로 오르되 매 프레임은 아니다.
    if (chance(3)) {
        if (trySwap(x, y, x, y - 1)) return;
        int d = (rnd() & 1) ? 1 : -1;
        trySwap(x, y, x + d, y - 1);
    }
}

// ─────────────────────────────────────────────────────────────
// 열
// ─────────────────────────────────────────────────────────────

// 이웃 4칸과 온도를 섞는다. 섞이는 양은 두 칸 중 열이 덜 통하는 쪽에 맞춘다
// (나무에 붙은 금속은 나무만큼만 통한다).
//
// 지뢰: 제자리에서 고치면 훑는 방향으로 열이 쏠린다. 모래가 왼쪽으로
//       흐르던 것과 같은 종류다. 그래서 읽기(grid)와 쓰기(tnext)를 나눈다.
static void conduct() {
    for (int y = 0; y < H; ++y) {
        for (int x = 0; x < W; ++x) {
            int i  = idx(x, y);
            int t  = grid[i].temp;
            int km = INFO[grid[i].m].cond;

            int32_t acc     = 0;
            int     hottest = -30000;
            int     coldest =  30000;
            bool    bare    = false;   // 한 면이라도 공기·기체에 드러나 있나
            for (int k = 0; k < 4; ++k) {
                int nx = x + DX4[k], ny = y + DY4[k];
                if (!inside(nx, ny)) continue;
                int j = idx(nx, ny);
                Mat nm = grid[j].m;
                if (nm == EMPTY || INFO[nm].kind == K_GAS) bare = true;
                int kk = std::min(km, (int)INFO[nm].cond);
                acc += (int32_t)(grid[j].temp - t) * kk;
                if (grid[j].temp >  500) hottest = std::max(hottest, (int)grid[j].temp);
                if (grid[j].temp <  -10) coldest = std::min(coldest, (int)grid[j].temp);
            }

            // 열용량으로 나눈다. 같은 열이 들어와도 많이 머금는 것은
            // 온도가 조금만 오른다. 용암이 오래 뜨거운 이유가 이것이다.
            //
            // 여기서도 정수로 자르면 안 된다. 이웃과 온도차가 작을 때
            // 한 프레임 옮길 양이 1도가 안 되는데, 그걸 0으로 자르면
            // 완만한 기울기에서 열이 아예 안 움직인다. 달군 돌덩이 속이
            // 900도 그대로 남아 있던 것이 이것 때문이었다.
            int   cap   = INFO[grid[i].m].heat;
            float condf = acc / (255.0f * 4.0f * cap);
            int   dt    = (int)condf;
            float crem  = condf - dt;
            if (crem > 0 && (rnd() & 1023) < (uint32_t)(crem * 1024))  ++dt;
            if (crem < 0 && (rnd() & 1023) < (uint32_t)(-crem * 1024)) --dt;
            int nt = t + dt;

            // 벌겋게 달거나 꽁꽁 언 것은 닿는 칸을 직접 끌어당긴다.
            // 섞는 것만으로는 불 옆 칸이 240도쯤에서 멈춰 나무 발화점(300)에 못 닿고,
            // 얼음 옆 물도 10도에서 멈춰 영영 안 언다.
            // 끌어당기는 목표가 옆 칸 온도라 그보다 더 뜨겁거나 차가워지지는 않는다.
            // 얼마나 빨리 따라가는지는 제 전도율이 정한다 — 기름은 금방, 나무는 천천히.
            if (hottest > nt) nt += (hottest - nt) * km / (510 * cap);
            if (coldest < nt) nt += (coldest - nt) * km / (510 * cap);

            // 공기는 바깥 온도로 천천히 돌아간다 (대류)
            if (grid[i].m == EMPTY) nt += (AMBIENT - nt) / 48;

            // 그리고 모든 것이 복사로 식는다. 뜨거울수록 훨씬 빨리 식는다 —
            // 실제로도 복사는 절대온도의 4제곱에 비례한다.
            // 이게 없으면 한번 달군 것이 공기에 닿는 면 말고는 영영 안 식는다.
            // 바깥과 열을 주고받는다. 뜨거우면 잃고, 차가우면 얻는다.
            //
            // 예전엔 뜨거울 때만 식게 해 놨는데, 그러면 얼음덩이가 제 주변
            // 공기를 제 온도로 붙잡아 놓고 열이 들어올 틈을 안 줘서 영영 안 녹았다.
            // 찬 것도 바깥에서 열을 받아야 한다.
            // 복사는 겉면에서만 일어난다. 속에 파묻힌 칸은 이웃하고만 열을
            // 주고받는다. 그래야 얼음덩이가 통째로 균일하게 녹지 않고
            // 겉부터 한 겹씩 벗겨지듯 녹는다. 달군 돌도 겉부터 식고 속이 남는다.
            // 공기는 위의 대류로 이미 바깥과 이어져 있으니 여기서 빼둔다.
            int cl = (bare && grid[i].m != EMPTY) ? INFO[grid[i].m].cool : 0;
            if (cl) {
                float k  = (nt + 273) * 0.01f;
                float k4 = k * k * k * k;
                float f  = ((k4 - 73.0f) * cl * (1.0f / 300000.0f)   // 복사 (4제곱)
                         +  (nt - AMBIENT) * cl * (1.0f / 12000.0f)) // 주변으로 새는 몫
                         / cap;
                // 한 프레임에 1도가 안 되는 양은 정수로 자르면 0이 되어
                // 500도쯤에서 냉각이 아예 멎는다. 확률로 반올림한다.
                int loss = (int)f;
                float rem = f - loss;
                if (rem > 0 && (rnd() & 1023) < (uint32_t)(rem * 1024))  ++loss;
                if (rem < 0 && (rnd() & 1023) < (uint32_t)(-rem * 1024)) --loss;
                // 바깥 온도를 지나치지 않게
                loss = (nt > AMBIENT) ? std::clamp(loss, 0, nt - AMBIENT)
                                      : std::clamp(loss, nt - AMBIENT, 0);
                nt -= loss;
            }

            tnext[i] = (int16_t)std::clamp(nt, -273, 3000);
        }
    }
    for (int i = 0; i < W * H; ++i) grid[i].temp = tnext[i];
}

// 상태변화표. "이 온도를 넘으면 저것이 된다".
//
// 넘긴 상태로 hold 프레임을 버텨야 실제로 바뀐다. 녹거나 끓는 데 드는 열
// (잠열) 을 흉내낸 것인데, 덕분에 경계 온도에서 깜빡이지 않고
// 얼음덩이가 불 앞에서 버티는 느낌도 난다.
//
// 바뀐 뒤 온도(newT)를 바뀌는 온도보다 낮게 잡은 것이 중요하다.
// 돌이 1200도에서 녹아 1400도 용암이 되면, 그 용암이 옆 돌을 또 녹여서
// 세상이 전부 용암이 된다. 1100도로 태어나면 거기서 멈춘다.
struct Change {
    Mat     from;
    bool    above;    // true = 이 온도 이상, false = 이하
    int16_t at;
    Mat     to;
    int16_t newT;
    uint8_t hold;
};

static const Change CHANGES[] = {
    { WATER,  true,   100, STEAM,   105,  25 },
    { WATER,  false,    0, ICE,      -5,  40 },
    { ICE,    true,     0, WATER,     2,  60 },
    { STEAM,  false,   70, WATER,    68,  20 },
    { STONE,  true,  1200, LAVA,   1100,  90 },
    { LAVA,   false,  700, STONE,   700,  60 },
    { SAND,   true,  1700, MOLTEN, 1600,  60 },
    { MOLTEN, false, 1400, GLASS,  1400,  60 },
    { GLASS,  true,  1700, MOLTEN, 1600,  90 },
    { METAL,  true,  1500, LAVA,   1400, 120 },
    { WIRE,   true,  1500, LAVA,   1400, 120 },
};

// 규칙이 있는 물질만 미리 표시해 둔다. 화면 대부분은 공기·돌이라
// 칸마다 규칙 열 개를 헛도는 값이 크다.
static bool hasChange[MAT_COUNT];

static void initTables() {
    // Mat 에 물질을 늘리고 INFO 표에 줄을 안 적으면, C++ 는 남는 자리를 0 으로
    // 채우고 아무 말 없이 넘어간다. 그러면 열용량이 0 이 되어 conduct() 에서
    // 0 으로 나누고 죽는다. 한 번 당했으니 여기서 잡는다.
    for (int i = 0; i < MAT_COUNT; ++i)
        if (!INFO[i].name || !INFO[i].heat) {
            std::fprintf(stderr, "INFO 표에 %d번 물질이 빠졌다\n", i);
            std::abort();
        }
    for (const Change& ch : CHANGES) hasChange[ch.from] = true;
}

static void phases() {
    for (int i = 0; i < W * H; ++i) {
        Cell& c = grid[i];
        if (c.m == EMPTY) continue;

        // 불은 타는 동안 제 온도를 유지한다. 이게 열의 출처다.
        // 보통 불은 900도, 파란불은 2000도 — 돌(1200)과 금속(1500)을 녹인다.
        if (isFire(c.m)) { c.temp = std::max<int16_t>(c.temp, INFO[c.m].spawnT); continue; }

        // 산과 화약은 아래에 따로 처리가 있다. 빠른 길로 새면 안 된다.
        if (!hasChange[c.m] && c.m != ACID && c.m != GUNPOWDER) {
            int16_t ig = INFO[c.m].ignite;
            if (ig && c.temp >= ig) become(c, FIRE, std::max<int16_t>(c.temp, 900));
            continue;
        }

        // 한 물질에 규칙이 여러 개일 수 있다 (물은 끓기도 하고 얼기도 한다).
        // 걸린 것을 찾을 때까지 다 봐야 한다.
        const Change* hit  = nullptr;
        bool          mine = false;
        for (const Change& ch : CHANGES) {
            if (ch.from != c.m) continue;
            mine = true;
            bool over = ch.above ? (c.temp >= ch.at) : (c.temp <= ch.at);
            if (over) { hit = &ch; break; }
        }

        if (mine) {
            if (hit) {
                // 바뀌는 동안은 온도가 거의 안 움직인다. 넘긴 만큼의 1/4만 남긴다.
                // 딱 경계값으로 눌러 버리면 다음 프레임에 식으면서 바로 밑으로 내려가
                // 진행도가 도로 깎여서 영영 안 바뀐다.
                c.temp = hit->at + (c.temp - hit->at) / 4;
                if (++c.life >= hit->hold) become(c, hit->to, hit->newT);
            } else if (c.life > 0) {
                --c.life;                       // 되돌아가면 진행도도 되돌아간다
            }
            continue;
        }

        // 산은 닿은 것을 녹인다. 유리만 안 녹는다 — 산을 담아 둘 그릇이 필요하다.
        if (c.m == ACID) {
            if (chance(14)) {
                int x = i % W, y = i / W;
                int k = rnd() % 4;
                int nx = x + DX4[k], ny = y + DY4[k];
                if (inside(nx, ny)) {
                    Mat n = grid[idx(nx, ny)].m;
                    if (n != EMPTY && n != ACID && n != GLASS && INFO[n].kind != K_GAS) {
                        grid[idx(nx, ny)] = Cell{};
                        c = Cell{};                    // 녹이면서 자기도 닳는다
                    }
                }
            }
            continue;
        }

        // 발화점을 넘으면 스스로 붙는다
        int16_t ig = INFO[c.m].ignite;
        if (!ig || c.temp < ig) continue;

        // 화약은 그냥 타지 않고 터진다. 주변을 한꺼번에 달궈서 연쇄가 번진다.
        if (c.m == GUNPOWDER) {
            int x = i % W, y = i / W;
            for (int dy = -3; dy <= 3; ++dy)
                for (int dx = -3; dx <= 3; ++dx) {
                    int nx = x + dx, ny = y + dy;
                    if (!inside(nx, ny) || dx * dx + dy * dy > 9) continue;
                    Cell& n = grid[idx(nx, ny)];
                    if (n.m == EMPTY) put(nx, ny, FIRE);
                    else              n.temp = std::max<int16_t>(n.temp, 1000);
                }
            become(c, FIRE, 1600);
            continue;
        }
        become(c, FIRE, std::max<int16_t>(c.temp, 900));
    }
}

// 전기: 금속을 따라 달리며 달군다. 금속에서 떨어지면 곧 꺼진다.
static void updSpark(int x, int y) {
    Cell& c = grid[idx(x, y)];
    if (c.life > 0 && --c.life == 0) { c.m = EMPTY; return; }

    bool onWire = false;
    for (int k = 0; k < 4; ++k) {
        int nx = x + DX4[k], ny = y + DY4[k];
        if (!inside(nx, ny)) continue;
        Cell& n = grid[idx(nx, ny)];
        if (n.m == METAL) { n.temp = std::max<int16_t>(n.temp, 1200); onWire = true; }
    }
    if (!onWire) { c.life = std::min<uint8_t>(c.life, 2); return; }

    // 금속에 붙은 빈 칸으로 옮겨 간다.
    // 가던 방향을 기억해 둔다 (var 에 넣는다). 안 그러면 제자리를 맴돌아서
    // 선을 따라 나아가질 못한다.
    int prefer = c.var & 7;
    for (int t = 0; t < 8; ++t) {
        int k  = (prefer + t) % 8;
        int nx = x + DX8[k], ny = y + DY8[k];
        if (!inside(nx, ny) || grid[idx(nx, ny)].m != EMPTY) continue;
        bool wire = false;
        for (int j = 0; j < 4; ++j) {
            int mx = nx + DX4[j], my = ny + DY4[j];
            if (inside(mx, my) && grid[idx(mx, my)].m == METAL) { wire = true; break; }
        }
        if (!wire) continue;
        int dst = idx(nx, ny);
        std::swap(grid[idx(x, y)], grid[dst]);
        grid[dst].var = (uint8_t)k;      // 이 방향을 계속 우선한다
        moved[dst] = true;
        return;
    }
    c.var = (uint8_t)(rnd() & 7);        // 막혔으면 다음엔 다른 쪽부터
}

// 식물: 닿아 있는 물을 빨아들여 빈 칸으로 자란다. 위로 잘 자란다.
static void updPlant(int x, int y) {
    if (!chance(90)) return;

    int wi = -1;
    for (int k = 0; k < 4; ++k) {
        int nx = x + DX4[k], ny = y + DY4[k];
        if (inside(nx, ny) && grid[idx(nx, ny)].m == WATER) { wi = idx(nx, ny); break; }
    }
    if (wi < 0) return;

    static const int GX[5] = { 0, -1, 1, -1, 1 };
    static const int GY[5] = { -1, -1, -1, 0, 0 };
    int start = rnd() % 5;
    for (int t = 0; t < 5; ++t) {
        int k = (start + t) % 5;
        int nx = x + GX[k], ny = y + GY[k];
        if (!inside(nx, ny) || grid[idx(nx, ny)].m != EMPTY) continue;
        put(nx, ny, PLANT);
        grid[wi] = Cell{};          // 물을 먹었다
        return;
    }
}

static uint32_t frame = 0;

static void step() {
    memset(moved, 0, sizeof(moved));

    // 지뢰: 항상 왼쪽부터 훑으면 모든 것이 왼쪽으로 쏠린다.
    //       프레임마다 훑는 방향을 뒤집어야 대칭이 맞는다.
    bool leftFirst = (frame & 1) != 0;

    for (int y = H - 1; y >= 0; --y) {
        for (int k = 0; k < W; ++k) {
            int x = leftFirst ? k : (W - 1 - k);
            if (moved[idx(x, y)]) continue;

            switch (grid[idx(x, y)].m) {
                case SAND:  case GUNPOWDER: updPowder(x, y); break;
                case WATER: case OIL:
                case LAVA:  case MOLTEN:
                case ACID:                  updLiquid(x, y); break;
                case SMOKE: case STEAM:     updGas(x, y);    break;
                case FIRE:  case BFIRE:     updFire(x, y);   break;
                case SPARK:                 updSpark(x, y);  break;
                case PLANT:                 updPlant(x, y);  break;
                default: break;
            }
        }
    }
    ++frame;
}

// 수도꼭지가 뱉는다. 막혀 있으면 안 나온다 — 벽을 밀어내지는 않는다.
static void runFaucets() {
    std::fill_n(isFaucet, W * H, false);
    for (const Faucet& f : faucets) {
        int i = idx(f.x, f.y);
        isFaucet[i] = true;
        if (grid[i].m == EMPTY) put(f.x, f.y, f.m);
    }
}

// 창을 흔들면 안에 든 것이 관성으로 뒤에 처진다.
// 헐거운 것(가루·액체·기체)만 민다. 벽은 창에 붙어 있으니 안 움직인다.
//
// 미는 쪽부터 훑어야 앞 칸이 먼저 비워지고 뒤 칸이 그 자리로 들어온다.
static void shiftLoose(int dx, int dy) {
    if (!dx && !dy) return;
    memset(moved, 0, sizeof(moved));

    int xs = dx > 0 ? -1 : 1, x0 = dx > 0 ? W - 1 : 0;
    int ys = dy > 0 ? -1 : 1, y0 = dy > 0 ? H - 1 : 0;

    for (int n = 0, y = y0; n < H; ++n, y += ys)
        for (int m = 0, x = x0; m < W; ++m, x += xs) {
            int i = idx(x, y);
            Kind k = INFO[grid[i].m].kind;
            if (k != K_POWDER && k != K_LIQUID && k != K_GAS) continue;
            if (moved[i]) continue;
            trySwap(x, y, x + dx, y + dy);
        }
}

// ─────────────────────────────────────────────────────────────
// 배선과 게이트
//
// 배선 한 칸은 "신호 세기"(0~64)를 들고 있다. 전원에 닿은 칸이 64,
// 거기서 한 칸 멀어질 때마다 1씩 줄고, 0이 되면 끊긴다.
//
// 줄어들게 한 것이 핵심이다. 세기 없이 켜짐/꺼짐만 두면 고리 모양으로 이은
// 선이 서로를 켜 주며 전원 없이도 영영 켜져 있는다. 세기는 반드시
// 어딘가에서 흘러온 것이라 그런 일이 안 생긴다.
//
// 게이트는 **좌우로 받아서 위아래로 내보낸다.** 붓으로 놓는 것이라
// 방향을 돌릴 방법이 없어서 규칙을 하나로 고정했다.
//
//        ━━━┫ AND ┣━━━      ← 좌우가 입력
//              ┃
//              ▼            ← 위아래가 출력
//
// 게이트 판단은 한 프레임 늦게 반영된다. 이번 프레임 입력을 보고 정한 값이
// 다음 프레임에 선을 먹인다. 실제 회로에도 지연이 있고, 이게 없으면
// 되먹임 고리에서 한 프레임 안에 무한히 돌게 된다.
// ─────────────────────────────────────────────────────────────

static int sigQ[W * H];

static void logic() {
    // 1) 배선을 다 끄고, 전원과 (지난 프레임에) 켜진 게이트에서 다시 채운다
    for (int i = 0; i < W * H; ++i)
        if (grid[i].m == WIRE) grid[i].mass = 0;

    int qn = 0;
    auto feed = [&](int x, int y, int s) {
        if (!inside(x, y)) return;
        int j = idx(x, y);
        if (grid[j].m != WIRE || grid[j].mass >= s) return;
        grid[j].mass = (int16_t)s;
        sigQ[qn++] = j;
    };

    for (int i = 0; i < W * H; ++i) {
        Mat m = grid[i].m;
        int x = i % W, y = i / W;
        if (m == POWER) {
            for (int k = 0; k < 4; ++k) feed(x + DX4[k], y + DY4[k], SIG_MAX);
        } else if (isGate(m) && !(grid[i].var & 4) && grid[i].mass) {
            int d = grid[i].var & 3;      // 정해진 한 방향으로만 내보낸다
            feed(x + GDX[d] * GATE_PIN, y + GDY[d] * GATE_PIN, SIG_MAX);
        }
    }

    // 세기가 큰 것부터 차례로 나가므로 칸마다 한 번씩만 정해진다
    for (int h = 0; h < qn; ++h) {
        int i = sigQ[h];
        int s = grid[i].mass - 1;
        if (s <= 0) continue;
        int x = i % W, y = i / W;
        for (int k = 0; k < 4; ++k) feed(x + DX4[k], y + DY4[k], s);
    }

    // 2) 게이트가 이번 프레임 입력을 보고 다음 상태를 정한다
    for (int i = 0; i < W * H; ++i) {
        Mat m = grid[i].m;
        if (!isGate(m) || (grid[i].var & 4)) continue;   // 장식 몸통은 안 본다
        int x = i % W, y = i / W;
        int d = grid[i].var & 3;
        int ix = -GDY[d], iy = GDX[d];    // 내보내는 방향의 수직 두 쪽이 입력
        auto lit = [&](int nx, int ny) {
            return inside(nx, ny) && grid[idx(nx, ny)].m == WIRE && grid[idx(nx, ny)].mass > 0;
        };
        bool a = lit(x + ix * GATE_PIN, y + iy * GATE_PIN),
             b = lit(x - ix * GATE_PIN, y - iy * GATE_PIN), r;
        switch (m) {
            case G_AND: r = a && b;  break;
            case G_OR:  r = a || b;  break;
            case G_XOR: r = a != b;  break;
            default:    r = !(a || b); break;   // NOT
        }
        grid[i].mass = r ? 1 : 0;
        // 몸통도 같이 켜져야 부품 전체가 환해 보인다
        for (int dy = -GATE_R; dy <= GATE_R; ++dy)
            for (int dx = -GATE_R; dx <= GATE_R; ++dx) {
                int j = idx(std::clamp(x + dx, 0, W - 1), std::clamp(y + dy, 0, H - 1));
                if (grid[j].m == m && (grid[j].var & 4)) grid[j].mass = r ? 1 : 0;
            }
    }
}

// 한 프레임: 뱉고, 움직이고, 열이 퍼지고, 상태가 바뀐다.
static void tick() {
    runFaucets();
    step();
    // 한 번만 풀면 물이 부은 자리에 언덕으로 쌓인 채 아주 천천히 퍼진다.
    // 같은 계산을 몇 번 더 돌리는 것이 계수를 키우는 것보다 안정적이다.
    conduct();
    phases();
    logic();
}

// ─────────────────────────────────────────────────────────────
// 그리기
// ─────────────────────────────────────────────────────────────

static inline uint32_t shade(uint32_t col, int off) {
    int r = ((col >> 16) & 0xFF) + off;
    int g = ((col >> 8)  & 0xFF) + off;
    int b = ( col        & 0xFF) + off;
    r = std::clamp(r, 0, 255);
    g = std::clamp(g, 0, 255);
    b = std::clamp(b, 0, 255);
    return (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
}

// 불은 수명에 따라 흰노랑 → 주황 → 빨강으로 식는다.
static inline uint32_t fireColor(uint8_t life) {
    int t = std::min<int>(life, 60);            // 0(식음) ~ 60(막 붙음)
    int r = 255;
    int g = 40 + t * 3;                          // 40 ~ 220
    int b = (t > 45) ? (t - 45) * 10 : 0;        // 아주 뜨거울 때만 흰빛
    return (uint32_t(r) << 16) | (uint32_t(std::min(g, 255)) << 8) | uint32_t(std::min(b, 255));
}

// 온도 구간마다 색을 정해 두고 사이는 이어서 쓴다.
struct Stop { int t; uint8_t r, g, b; };

static uint32_t ramp(const Stop* s, int n, int t) {
    if (t <= s[0].t)      return (uint32_t(s[0].r) << 16) | (uint32_t(s[0].g) << 8) | s[0].b;
    if (t >= s[n - 1].t)  return (uint32_t(s[n-1].r) << 16) | (uint32_t(s[n-1].g) << 8) | s[n-1].b;
    int i = 0;
    while (t > s[i + 1].t) ++i;
    int span = s[i + 1].t - s[i].t;
    int f    = ((t - s[i].t) * 256) / std::max(1, span);
    int r = s[i].r + (s[i+1].r - s[i].r) * f / 256;
    int g = s[i].g + (s[i+1].g - s[i].g) * f / 256;
    int b = s[i].b + (s[i+1].b - s[i].b) * f / 256;
    return (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(b);
}

// 달군 쇠 색. 500도쯤부터 어두운 빨강이 보이고 1600도에서 하얘진다.
static const Stop HOT[] = {
    {  500,  90,   0,   0 },
    {  800, 210,  40,   0 },
    { 1200, 255, 150,  30 },
    { 1600, 255, 240, 210 },
};

// 열 보기 모드용. 찬 쪽이 하늘색, 더운 쪽이 흰색.
static const Stop HEAT[] = {
    { -100,  80, 220, 255 },
    {    0,  30,  90, 180 },
    {   20,  16,  16,  28 },
    {  120,  70,  40, 170 },
    {  400, 190,  30, 140 },
    {  800, 255,  70,  20 },
    { 1300, 255, 200,  50 },
    { 2000, 255, 255, 255 },
};

static uint32_t blend(uint32_t a, uint32_t b, int f) {   // f: 0~256
    int r = ((a >> 16) & 0xFF) + (((int)((b >> 16) & 0xFF) - (int)((a >> 16) & 0xFF)) * f) / 256;
    int g = ((a >> 8)  & 0xFF) + (((int)((b >> 8)  & 0xFF) - (int)((a >> 8)  & 0xFF)) * f) / 256;
    int bl = (a & 0xFF)        + (((int)(b & 0xFF)        - (int)(a & 0xFF))        * f) / 256;
    return (uint32_t(r) << 16) | (uint32_t(g) << 8) | uint32_t(bl);
}

static void render(uint32_t* px, bool heatView) {
    for (int i = 0; i < W * H; ++i) {
        const Cell& c = grid[i];

        if (heatView) {
            px[i] = 0xFF000000u | ramp(HEAT, 8, c.temp);
            continue;
        }

        uint32_t col;
        if (c.m == FIRE) {
            col = fireColor(c.life);
        } else {
            const Info& in = INFO[c.m];
            int off = in.shade ? ((int(c.var) - 8) * int(in.shade)) / 8 : 0;
            col = shade(in.color, off);

            // 배선은 신호 세기만큼 밝아진다. 게이트는 켜지면 환해진다.
            if (c.m == WIRE) {
                if (!c.mass) col = 0x2C1C10;                 // 꺼진 선
                else {
                    int dist = SIG_MAX - c.mass;             // 전원에서 몇 칸 왔나
                    col = blend(0x2C1C10, col, 255 - std::min(dist, 90) * 150 / 90);
                }
            } else if (isGate(c.m)) {
                col = c.mass ? blend(col, 0xFFFFFF, 110) : shade(col, -70);
            }

            // 반쯤 찬 액체 칸은 옅게. 안 그러면 수면 한 겹이
            // 꽉 찬 물처럼 보여서 실제보다 두껍게 보인다.
            if (INFO[c.m].kind == K_LIQUID && c.mass < MASS_FULL) {
                int f = 90 + (int)((int32_t)c.mass * 166 / MASS_FULL);
                col = blend(INFO[EMPTY].color, col, f);
            }

            // 뜨거우면 달아오른다. 공기는 안 보이게 둔다.
            if (c.m != EMPTY && c.temp > 500) {
                int f = std::min(256, (c.temp - 500) * 256 / 700);
                col = blend(col, ramp(HOT, 4, c.temp), f);
            }
        }
        // 수도꼭지 자리는 하얗게 밝혀서 어디에 뒀는지 보이게 한다
        if (isFaucet[i]) col = blend(col, 0xFFFFFF, 150);

        px[i] = 0xFF000000u | col;
    }
}

// ─────────────────────────────────────────────────────────────
// 붓
// ─────────────────────────────────────────────────────────────

// 붓 우선순위: 공기 < 기체 < 액체 < 가루 < 고체.
// (Kind 의 선언 순서와는 다르다. 저쪽은 움직이는 방식으로 나눈 것이라 순서에 뜻이 없다.)
static int hardness(Mat m) {
    switch (INFO[m].kind) {
        case K_EMPTY:  return 0;
        case K_GAS:    return 1;
        case K_LIQUID: return 2;
        case K_POWDER: return 3;
        default:       return 4;   // K_STATIC
    }
}

// 자기보다 단단한 것은 못 덮는다.
// 돌 위에 불을 대도 돌이 사라지지 않고, 물 위에 돌을 그으면 벽이 선다.
// 지우개만 예외로 뭐든 지운다.
static bool canPaint(Mat brush, Mat target) {
    if (brush == EMPTY) return true;
    return hardness(brush) >= hardness(target);
}

static void paintDot(int cx, int cy, int r, Mat m) {
    // 게이트는 좌우로 받아 위아래로 내보내는 한 칸짜리 부품이다.
    // 붓 크기대로 뭉텅이로 찍으면 서로가 서로의 좌우를 막아 아무것도 안 된다.
    if (isGate(m)) {
        if (inside(cx, cy) && canPaint(m, grid[idx(cx, cy)].m)) put(cx, cy, m);
        return;
    }
    for (int y = cy - r; y <= cy + r; ++y) {
        for (int x = cx - r; x <= cx + r; ++x) {
            if (!inside(x, y)) continue;
            int dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy > r * r) continue;

            Cell& c = grid[idx(x, y)];

            if (m == EMPTY) {
                c = Cell{};
                for (size_t k = 0; k < faucets.size(); ++k)
                    if (faucets[k].x == x && faucets[k].y == y) {
                        faucets[k] = faucets.back(); faucets.pop_back(); break;
                    }
                continue;
            }

            if (!canPaint(m, c.m)) {
                // 못 덮는 자리에는 대신 그 물질의 온도를 준다.
                // 돌에 불을 대면 벌겋게 달아오르고, 나무에 대면 발화점을 넘어
                // 스스로 붙는다. 물질별 특례 없이 이 한 줄로 다 된다.
                c.temp += (INFO[m].spawnT - c.temp) / 2;
                continue;
            }

            // 가루·유체는 듬성듬성 뿌려야 자연스럽다. 벽은 꽉 채운다.
            Kind k = INFO[m].kind;
            if ((k == K_POWDER || k == K_LIQUID || k == K_GAS) && chance(2)) continue;

            put(x, y, m);
        }
    }
}

// 게이트를 부품으로 설치한다. 몸통 한 칸에 입력 꽁다리 둘, 출력 꽁다리 하나.
// 꽁다리가 있어야 어디가 입력이고 어디로 나가는지 놓자마자 보인다.
static void placeGate(int x, int y, Mat g, int dir) {
    for (int dy = -GATE_R; dy <= GATE_R; ++dy)
        for (int dx = -GATE_R; dx <= GATE_R; ++dx)
            if (!inside(x + dx, y + dy) || !canPaint(g, grid[idx(x + dx, y + dy)].m)) return;

    for (int dy = -GATE_R; dy <= GATE_R; ++dy)
        for (int dx = -GATE_R; dx <= GATE_R; ++dx) {
            put(x + dx, y + dy, g);
            // 한가운데만 판단한다. 나머지는 보이라고 두는 몸통이다.
            grid[idx(x + dx, y + dy)].var = (uint8_t)((dir & 3) | ((dx || dy) ? 4 : 0));
        }

    int ox = GDX[dir & 3], oy = GDY[dir & 3];
    int ix = -oy, iy = ox;
    auto leg = [&](int dx, int dy) {
        for (int t = GATE_PIN; t < GATE_PIN + GATE_LEG; ++t) {
            int nx = x + dx * t, ny = y + dy * t;
            if (!inside(nx, ny) || grid[idx(nx, ny)].m != EMPTY) return;
            put(nx, ny, WIRE);
        }
    };
    leg(ox, oy);            // 출력
    leg(ix, iy);            // 입력 둘
    leg(-ix, -iy);
}

// 수도꼭지를 놓는다. 같은 자리에 겹쳐 놓지 않는다.
static void putFaucet(int x, int y, Mat m) {
    if (!inside(x, y) || m == EMPTY) return;
    for (Faucet& f : faucets)
        if (f.x == x && f.y == y) { f.m = m; return; }
    if (faucets.size() >= 4096) return;
    faucets.push_back({ (int16_t)x, (int16_t)y, m });
}

// 마우스를 빨리 움직이면 프레임 사이가 뚝뚝 끊긴다. 두 점을 이어서 칠한다.
static void paintLine(int x0, int y0, int x1, int y1, int r, Mat m) {
    int steps = std::max(std::abs(x1 - x0), std::abs(y1 - y0));
    if (steps == 0) { paintDot(x1, y1, r, m); return; }
    for (int i = 0; i <= steps; ++i) {
        paintDot(x0 + (x1 - x0) * i / steps,
                 y0 + (y1 - y0) * i / steps, r, m);
    }
}

// ─────────────────────────────────────────────────────────────
// 자체 점검 (./sand --test)
//
// 화면 없이 물리만 돌린다. 이 종류의 버그는 눈으로는 잘 안 보인다.
// 한쪽으로 아주 조금씩 쏠린다든지, 입자가 몇 개씩 사라진다든지.
// ─────────────────────────────────────────────────────────────

static int failed = 0;

static void check(const char* what, bool ok, const char* detail = "") {
    std::printf("%s %s%s%s\n", ok ? "  통과" : "  실패", what,
                *detail ? "  — " : "", detail);
    if (!ok) ++failed;
}

static void clearAll() { std::fill_n(grid, W * H, Cell{}); frame = 0; }

static void fillRect(int x0, int y0, int x1, int y1, Mat m) {
    for (int y = y0; y <= y1; ++y)
        for (int x = x0; x <= x1; ++x)
            if (inside(x, y)) put(x, y, m);
}

static void run(int n) { for (int i = 0; i < n; ++i) tick(); }

// 어떤 물질의 온도를 계속 붙잡아 둔 채로 돌린다.
// 한 번 뜨겁게 만들고 두면 퍼지면서 식어 버려서, 상태가 바뀌기 전에 끝난다.
// 실제로 놀 때 불이나 용암이 계속 열을 대는 상황을 이렇게 흉내낸다.
static void runPinned(int n, Mat m, int16_t t) {
    for (int i = 0; i < n; ++i) {
        for (int j = 0; j < W * H; ++j) if (grid[j].m == m) grid[j].temp = t;
        tick();
    }
}

static int count(Mat m) {
    int n = 0;
    for (int i = 0; i < W * H; ++i) if (grid[i].m == m) ++n;
    return n;
}

// 무게중심. 없으면 -1.
static double meanX(Mat m) {
    double s = 0; int n = 0;
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
        if (grid[idx(x, y)].m == m) { s += x; ++n; }
    return n ? s / n : -1;
}
static double meanY(Mat m) {
    double s = 0; int n = 0;
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
        if (grid[idx(x, y)].m == m) { s += y; ++n; }
    return n ? s / n : -1;
}


// 물 덩어리 안에 갇힌 빈칸. 옆으로 여러 칸을 건너뛰면 지나온 자리에 구멍이 남을 수 있다.

// 액체는 칸 수가 아니라 담긴 양이 보존된다.
static int32_t totalMass(Mat m) {
    int32_t s = 0;
    for (int i = 0; i < W * H; ++i) if (grid[i].m == m) s += grid[i].mass;
    return s;
}

static int trappedAir() {
    int n = 0;
    for (int y = 1; y < H - 1; ++y)
        for (int x = 0; x < W; ++x)
            if (grid[idx(x, y)].m == EMPTY &&
                grid[idx(x, y - 1)].m == WATER && grid[idx(x, y + 1)].m == WATER) ++n;
    return n;
}

static void writePPM(const char* path, const uint32_t* px);

static int runTests() {
    initTables();
    char buf[128];

    // 1. 모래가 바닥까지 떨어지고, 도중에 사라지지 않는다
    clearAll();
    fillRect(160, 0, 160, 50, SAND);          // 51알
    run(600);
    std::snprintf(buf, sizeof(buf), "%d알 남음, 맨 아래 %d행", count(SAND), (int)meanY(SAND));
    check("모래가 떨어진다", count(SAND) == 51 && meanY(SAND) > H - 60, buf);

    // 2. 쏠림 검사 — 훑는 방향을 안 뒤집으면 더미가 한쪽으로 흐른다
    clearAll();
    fillRect(160, 0, 160, 100, SAND);
    run(3000);
    double mx = meanX(SAND);
    std::snprintf(buf, sizeof(buf), "무게중심 x=%.2f (기준 160)", mx);
    check("더미가 한쪽으로 안 쏠린다", std::fabs(mx - 160.0) < 3.0, buf);

    // 3. 물은 옆으로 퍼진다 (모래처럼 쌓이면 안 된다)
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(158, 60, 162, 140, WATER);
    run(2000);
    int minx = W, maxx = -1;
    for (int y = 0; y < H; ++y) for (int x = 0; x < W; ++x)
        if (grid[idx(x, y)].m == WATER) { minx = std::min(minx, x); maxx = std::max(maxx, x); }
    // 액체는 칸 수가 아니라 담긴 양이 보존된다. 얇게 퍼지면 칸 수는 늘어난다.
    int32_t want = 5 * 81 * MASS_FULL;
    std::snprintf(buf, sizeof(buf), "폭 %d칸, 총량 %d (처음 %d), 갇힌 빈칸 %d개",
                  maxx - minx + 1, totalMass(WATER), want, trappedAir());
    check("물이 퍼진다",
          maxx - minx > 60 && totalMass(WATER) > want * 9 / 10 && trappedAir() == 0, buf);

    // 4. 기름이 물 위로 뜬다 (밀도 4 < 5)
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);      // 바닥
    fillRect(130, 100, 130, H - 2, STONE);        // 좌벽
    fillRect(190, 100, 190, H - 2, STONE);        // 우벽
    fillRect(131, 150, 189, 168, OIL);            // 기름이 아래
    fillRect(131, 120, 189, 145, WATER);          // 물이 위
    run(3000);
    double oy = meanY(OIL), wy = meanY(WATER);
    std::snprintf(buf, sizeof(buf), "기름 y=%.1f, 물 y=%.1f", oy, wy);
    check("기름이 물 위로 뜬다", oy < wy - 3.0, buf);

    // 5. 불이 기름을 태운다
    //    그릇에 가둬 놓고 붙인다. 안 가두면 기름이 옆으로 도망가서
    //    불길이 못 따라잡는데, 그건 버그가 아니라 제대로 도는 것이다.
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(139, 160, 139, H - 2, STONE);
    fillRect(181, 160, 181, H - 2, STONE);
    fillRect(140, 170, 180, 178, OIL);
    int oil0 = count(OIL);
    fillRect(158, 169, 162, 169, FIRE);
    run(1500);
    std::snprintf(buf, sizeof(buf), "기름 %d개 남음 (처음 %d개)", count(OIL), oil0);
    check("불이 기름을 태운다", count(OIL) == 0, buf);

    // 6. 불이 물에 닿으면 꺼지고, 열만 물에 남긴다
    //    불이 증기로 변하면 안 된다. 불 꼭지를 물에 담그면 없던 물이 계속 생긴다.
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(100, 170, 220, 178, WATER);
    int wBefore = count(WATER);
    fillRect(150, 169, 170, 169, FIRE);
    run(5);
    std::snprintf(buf, sizeof(buf), "불 %d개 남음, 물 %d개 → %d개, 닿은 물이 %d도",
                  count(FIRE), wBefore, count(WATER), grid[idx(160, 170)].temp);
    check("불이 물에 꺼진다",
          count(FIRE) == 0 && count(WATER) <= wBefore && grid[idx(160, 170)].temp > 100, buf);

    // 7. 돌은 절대 안 움직인다 (무거운 모래가 위에서 눌러도)
    clearAll();
    fillRect(150, 100, 170, 110, STONE);
    fillRect(150, 0, 170, 20, SAND);
    run(1000);
    bool intact = true;
    for (int y = 100; y <= 110; ++y) for (int x = 150; x <= 170; ++x)
        if (grid[idx(x, y)].m != STONE) intact = false;
    check("돌이 안 밀린다", intact && count(STONE) == 21 * 11);

    // ── 온도 ──
    std::printf("\n");

    // 8. 열이 퍼지고, 한쪽으로 쏠리지 않는다
    //    확산을 제자리에서 고치면 훑는 방향으로 열이 흐른다. 여기서 딱 걸린다.
    clearAll();
    fillRect(120, 88, 200, 92, STONE);
    for (int i = 0; i < 150; ++i) {
        grid[idx(160, 90)].temp = 1000;      // 한가운데를 계속 달군다
        conduct();
    }
    // 냉각에 확률 반올림이 들어 있어 좌우가 몇 도씩 흔들린다. 그건 잡음이다.
    // 한쪽으로 쏠리는지를 보려면 부호를 살린 평균을 봐야 한다.
    int sum = 0, reach = 0;
    for (int d = 1; d <= 30; ++d) {
        sum += grid[idx(160 - d, 90)].temp - grid[idx(160 + d, 90)].temp;
        if (grid[idx(160 + d, 90)].temp > 100) reach = d;
    }
    double bias = sum / 30.0;
    std::snprintf(buf, sizeof(buf), "좌우 쏠림 %.2f도, 100도 넘는 곳 %d칸까지", bias, reach);
    check("열이 고르게 퍼진다", std::fabs(bias) < 1.0 && reach >= 5, buf);

    // 9. 금속은 열을 나르고 나무는 막는다
    //    확산은 거리 제곱으로 느려지므로 긴 막대는 원래 오래 걸린다. 30칸으로 잰다.
    clearAll();
    fillRect(130, 88, 160, 90, METAL);
    fillRect(130, 96, 160, 98, WOOD);
    for (int i = 0; i < 900; ++i) {
        for (int y = 88; y <= 98; ++y) grid[idx(130, y)].temp = 900;   // 왼쪽 끝을 계속 달군다
        conduct();
    }
    int mEnd = grid[idx(160, 89)].temp, wEnd = grid[idx(160, 97)].temp;
    std::snprintf(buf, sizeof(buf), "30칸 끝: 금속 %d도, 나무 %d도", mEnd, wEnd);
    check("금속이 열을 나른다", mEnd > wEnd * 3 && mEnd > 200, buf);

    // 10. 나무는 발화점(300도)을 넘으면 스스로 붙는다
    clearAll();
    fillRect(150, 100, 170, 120, WOOD);
    fillRect(150,  98, 170,  99, FIRE);
    run(400);
    std::snprintf(buf, sizeof(buf), "나무 %d개 남음 (처음 441개)", count(WOOD));
    check("나무가 스스로 붙는다", count(WOOD) < 100, buf);

    // 11. 물이 끓어 증기가 되고, 식으면 다시 물이 된다
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(150, 170, 170, 178, WATER);
    runPinned(300, WATER, 300);           // 냄비를 계속 올려 둔 셈
    int st = count(STEAM);
    run(1500);                            // 불 끄고 식을 시간을 준다
    std::snprintf(buf, sizeof(buf), "끓어서 증기 %d개, 식은 뒤 물 %d개", st, count(WATER));
    check("물이 끓고 증기가 다시 물이 된다", st > 30 && count(WATER) > 30, buf);

    // 12. 물이 얼고, 데우면 다시 녹는다
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(150, 172, 170, 178, WATER);
    runPinned(300, WATER, -60);
    int ice = count(ICE);
    runPinned(500, ICE, 80);
    // 냉각에 확률 반올림이 들어 있어 몇 칸이 남고 안 남고가 프레임 수에 따라
    // 흔들린다. "정확히 0" 이 아니라 "거의 다 녹았나" 를 본다.
    std::snprintf(buf, sizeof(buf), "얼음 %d개 → 데운 뒤 얼음 %d개", ice, count(ICE));
    check("물이 얼고 다시 녹는다", ice > 50 && count(ICE) < ice / 20, buf);

    // 13. 얼음이 옆에 있는 물을 얼린다 (열원 없이, 얼음만으로)
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(139, 160, 139, H - 2, STONE);
    fillRect(181, 160, 181, H - 2, STONE);
    fillRect(140, 174, 180, 178, ICE);
    fillRect(140, 168, 180, 173, WATER);
    int ice0 = count(ICE);
    run(900);
    std::snprintf(buf, sizeof(buf), "얼음 %d개 → %d개", ice0, count(ICE));
    check("얼음이 옆 물을 얼린다", count(ICE) > ice0, buf);

    // 14. 용암이 금방 굳지 않는다 (10초쯤 흘러도 살아 있어야 논다)
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(150, 160, 170, 178, LAVA);
    int lava0 = count(LAVA);
    run(600);
    std::snprintf(buf, sizeof(buf), "600프레임 뒤 %d개 남음 (처음 %d개)", count(LAVA), lava0);
    check("용암이 금방 안 굳는다", count(LAVA) > lava0 / 2, buf);

    // 15. 용암이 돌을 좀 파먹다가 멈춘다
    //     녹아서 생긴 용암이 옆 돌을 또 녹이면 연쇄가 안 멈추고 세상이 전부 용암이 된다.
    //     그래서 갓 녹은 용암은 돌 녹는 온도(1200)보다 낮은 1100도로 태어난다.
    clearAll();
    fillRect(100, 120, 220, 178, STONE);
    fillRect(155, 140, 165, 150, LAVA);
    run(3000);
    int at3000 = count(LAVA);
    run(3000);
    int at6000 = count(LAVA);
    std::snprintf(buf, sizeof(buf), "3000프레임 %d개 → 6000프레임 %d개", at3000, at6000);
    check("용암이 번지다 멈춘다", at6000 <= at3000, buf);

    // 16. 모래를 녹이면 유리가 된다
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(150, 170, 170, 178, SAND);
    int sand0 = count(SAND);
    // 녹은 상태는 잠깐만 지나가므로 도는 동안 제일 많을 때를 잡아야 한다.
    int peak = 0;
    for (int i = 0; i < 300; ++i) {
        for (int j = 0; j < W * H; ++j) if (grid[j].m == SAND) grid[j].temp = 2200;
        tick();
        peak = std::max(peak, count(MOLTEN));
    }
    run(5000);                            // 얇게 퍼진 만큼 식을 시간을 더 준다
    // 녹은유리는 액체라 바닥에 얇게 퍼진다. 게다가 2200도가 돌바닥까지 녹여
    // 용암을 만들어서 그 열이 일부를 아직 못 굳게 붙잡고 있다. 둘 다 맞는 동작이다.
    std::snprintf(buf, sizeof(buf), "모래 %d개 → 녹은유리 최대 %d개 → 유리 %d개 (아직 녹은 것 %d)",
                  sand0, peak, count(GLASS), count(MOLTEN));
    check("모래가 녹아 유리가 된다",
          peak > 50 && count(SAND) == 0 && count(GLASS) > 40, buf);

    // ── 붓 ──
    std::printf("\n");

    // 17. 불로 돌을 그어도 돌이 안 사라지고, 대신 달아오른다
    clearAll();
    fillRect(150, 100, 170, 110, STONE);
    int stone0 = count(STONE);
    paintDot(160, 105, 4, FIRE);   // 돌덩이 안에서만 (밖으로 나가면 공기에 불이 찍힌다)
    std::snprintf(buf, sizeof(buf), "돌 %d개 그대로, 불 %d개, 한가운데 %d도",
                  count(STONE), count(FIRE), grid[idx(160, 105)].temp);
    check("불이 돌을 못 덮는다",
          count(STONE) == stone0 && count(FIRE) == 0 && grid[idx(160, 105)].temp > 400, buf);

    // 18. 불로 나무를 그으면 (덮는 게 아니라) 달궈져서 스스로 붙는다
    clearAll();
    fillRect(150, 100, 170, 110, WOOD);
    paintDot(160, 105, 6, FIRE);
    run(30);
    std::snprintf(buf, sizeof(buf), "나무 %d개 남음 (처음 231개)", count(WOOD));
    check("불이 나무에 옮겨붙는다", count(WOOD) < 231, buf);

    // 19. 단단한 쪽은 반대로 덮인다 — 물 위에 돌로 벽을 세울 수 있다
    clearAll();
    fillRect(150, 100, 170, 110, WATER);
    paintDot(160, 105, 6, STONE);
    std::snprintf(buf, sizeof(buf), "돌 %d개 생김", count(STONE));
    check("돌이 물을 덮는다", count(STONE) > 80, buf);

    // ── 유체 ──
    std::printf("\n");

    // 20. 고인 물의 수면이 평평하다
    //     수면이 조금 살아 움직이는 것 자체는 물처럼 보여서 괜찮다.
    //     문제는 얼마나 빨리 움직이냐다. 윗줄이 한 프레임에 몇 칸씩 내달리면
    //     물이 아니라 뭔가 잘못된 것처럼 보인다. 그래서 재는 것은 두 가지 —
    //     수면이 평평한가, 그리고 한 프레임에 몇 칸이나 움직이는가.
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(120, 150, 120, H - 2, STONE);
    fillRect(200, 150, 200, H - 2, STONE);
    fillRect(121, 162, 199, 178, WATER);
    fillRect(150, 161, 178, 161, WATER);  // 윗줄은 일부러 어중간하게 남긴다
    run(2000);                            // 다 가라앉을 때까지

    int lo = H, hi = -1;
    for (int x = 121; x <= 199; ++x) {
        for (int y = 0; y < H; ++y)
            if (grid[idx(x, y)].m == WATER) { lo = std::min(lo, y); hi = std::max(hi, y); break; }
    }
    int wiggle = 0;
    for (int i = 0; i < 60; ++i) {
        tick();
        for (int j = 0; j < W * H; ++j) if (moved[j]) ++wiggle;
    }
    std::snprintf(buf, sizeof(buf), "수면 높이차 %d칸, 한 프레임에 %d칸 움직임",
                  hi - lo, wiggle / 60);
    check("고인 물의 수면이 평평하다", hi - lo <= 2 && wiggle / 60 < 40, buf);

    // 21. 기울어진 물은 평평해진다 (한쪽에만 부어도 반대쪽까지 찬다)
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(120, 140, 120, H - 2, STONE);
    fillRect(200, 140, 200, H - 2, STONE);
    fillRect(121, 150, 140, 178, WATER);  // 왼쪽에만 붓는다
    run(1500);
    int left = 0, right = 0;
    for (int y = 0; y < H; ++y) for (int x = 121; x <= 199; ++x)
        if (grid[idx(x, y)].m == WATER) (x < 160 ? left : right)++;
    std::snprintf(buf, sizeof(buf), "왼쪽 %d, 오른쪽 %d (총량 %d, 처음 580000)",
                  left, right, totalMass(WATER));
    check("물이 수평을 찾는다", right > left / 2, buf);

    // 22. 물 속에 구멍이 안 남는다
    //     옆으로 흐를 때 여러 칸을 건너뛰므로, 지나온 자리에 빈칸이 남을 수 있다.
    //     수면 아래에 공기가 있으면 안 된다. (위 21번이 만들어 놓은 판을 그대로 본다)
    int holes = 0;
    for (int x = 121; x <= 199; ++x) {
        int top = -1;
        for (int y = 0; y < H; ++y) if (grid[idx(x, y)].m == WATER) { top = y; break; }
        if (top < 0) continue;
        for (int y = top; y <= H - 2; ++y) if (grid[idx(x, y)].m == EMPTY) ++holes;
    }
    std::snprintf(buf, sizeof(buf), "수면 아래 빈칸 %d개", holes);
    check("물 속에 구멍이 안 남는다", holes == 0, buf);

    // ── 새로 넣은 것들 ──
    std::printf("\n");

    // 23. 달군 것이 겉부터 식는다
    //     복사는 겉면에서만 일어나므로 겉이 먼저 식고 속에 열이 남아야 한다.
    clearAll();
    fillRect(150, 100, 170, 110, STONE);
    for (int i = 0; i < W * H; ++i) if (grid[i].m == STONE) grid[i].temp = 900;
    run(1500);
    int edge = grid[idx(150, 105)].temp;   // 왼쪽 겉면
    int core = grid[idx(160, 105)].temp;   // 한가운데

    // 얇은 벽은 온 면이 드러나 있으니 통째로 빨리 식어야 한다
    clearAll();
    fillRect(150, 100, 170, 100, STONE);
    for (int i = 0; i < W * H; ++i) if (grid[i].m == STONE) grid[i].temp = 900;
    run(1500);
    int thin = grid[idx(160, 100)].temp;

    std::snprintf(buf, sizeof(buf), "덩어리는 겉 %d도 속 %d도, 얇은 벽은 %d도", edge, core, thin);
    check("달군 것이 겉부터 식는다", core > edge + 80 && thin < 120, buf);

    // 24. 파란불(2000도)은 돌을 녹인다. 보통 불(900도)은 못 녹인다.
    // 불은 위로 뜨므로 돌 속에 판 구멍에 넣는다. 안 그러면 달구기 전에 떠 버린다.
    clearAll();
    fillRect(150, 100, 170, 112, STONE);
    fillRect(158, 104, 162, 106, BFIRE);
    run(500);
    int byBlue = count(LAVA);
    clearAll();
    fillRect(150, 100, 170, 112, STONE);
    fillRect(158, 104, 162, 106, FIRE);
    run(500);
    std::snprintf(buf, sizeof(buf), "파란불 용암 %d개, 보통 불 용암 %d개", byBlue, count(LAVA));
    check("파란불이 돌을 녹인다", byBlue > 0 && count(LAVA) == 0, buf);

    // 25. 화약은 타는 게 아니라 연쇄로 터진다
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(120, 160, 200, 178, GUNPOWDER);
    int gp0 = count(GUNPOWDER);
    fillRect(160, 159, 160, 159, FIRE);
    run(300);
    std::snprintf(buf, sizeof(buf), "화약 %d개 중 %d개 남음", gp0, count(GUNPOWDER));
    check("화약이 연쇄로 터진다", count(GUNPOWDER) == 0, buf);

    // 26. 전기가 금속을 타고 달리며 달군다
    clearAll();
    fillRect(100, 90, 160, 92, METAL);
    put(99, 91, SPARK);
    run(200);
    std::snprintf(buf, sizeof(buf), "60칸 떨어진 끝이 %d도", grid[idx(158, 91)].temp);
    check("전기가 금속을 달군다", grid[idx(158, 91)].temp > 200, buf);

    // 27. 식물은 물을 먹고 자란다
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(139, 165, 139, H - 2, STONE);   // 물이 안 흘러나가게 가둔다
    fillRect(181, 165, 181, H - 2, STONE);
    fillRect(140, 170, 180, 178, WATER);
    put(160, 169, PLANT);
    int wat0 = count(WATER);
    run(3000);
    std::snprintf(buf, sizeof(buf), "식물 1개 → %d개, 물 %d개 → %d개",
                  count(PLANT), wat0, count(WATER));
    check("식물이 물을 먹고 자란다", count(PLANT) > 15 && count(WATER) < wat0, buf);

    // 28. 산은 닿은 것을 녹이는데 유리만 못 녹인다
    clearAll();
    fillRect(140, 160, 180, 178, STONE);
    fillRect(150, 150, 170, 158, ACID);
    int st0 = count(STONE);
    run(1500);
    int stLeft = count(STONE);
    clearAll();
    fillRect(140, 160, 180, 178, GLASS);
    fillRect(150, 150, 170, 158, ACID);
    int gl0 = count(GLASS);
    run(1500);
    std::snprintf(buf, sizeof(buf), "돌 %d개 → %d개, 유리 %d개 → %d개",
                  st0, stLeft, gl0, count(GLASS));
    check("산이 녹이고 유리는 버틴다", stLeft < st0 && count(GLASS) == gl0, buf);

    // 29. 공기 중에 놓인 얼음은 겉부터 한 겹씩 녹는다
    clearAll();
    fillRect(150, 100, 170, 112, ICE);
    int iceStart = count(ICE), meltAt = -1;
    for (int f = 1; f <= 8000; ++f) {
        run(1);
        if (count(ICE) <= iceStart * 7 / 10) { meltAt = f; break; }
    }
    // 겉부터 녹았으면, 처음 덩어리의 바깥 껍질이 속보다 훨씬 많이 사라져 있어야 한다.
    // (위쪽은 녹은 물이 고여서 그 면을 막으므로 사방이 고르게 줄지는 않는다)
    int shell = 0, shellLeft = 0, coreN = 0, coreLeft = 0;
    for (int y = 100; y <= 112; ++y)
        for (int x = 150; x <= 170; ++x) {
            bool outer = (x == 150 || x == 170 || y == 100 || y == 112);
            bool still = grid[idx(x, y)].m == ICE;
            if (outer) { ++shell; shellLeft += still; }
            else       { ++coreN; coreLeft += still; }
        }
    double shellPct = 100.0 * shellLeft / shell, corePct = 100.0 * coreLeft / coreN;
    std::snprintf(buf, sizeof(buf),
                  "얼음 %d개, 30%% 녹는 데 %d프레임(%.1f초). 바깥 껍질 %.0f%% 남고 속 %.0f%% 남음",
                  iceStart, meltAt, meltAt / 60.0f, shellPct, corePct);
    check("공기 중의 얼음이 겉부터 녹는다",
          meltAt > 120 && corePct > shellPct + 25, buf);

    // 30. 수도꼭지가 계속 뱉는다
    clearAll();
    faucets.clear();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    putFaucet(160, 40, WATER);
    run(400);
    int made = count(WATER);
    faucets.clear();                       // 잠그면 멎는다
    run(400);
    std::snprintf(buf, sizeof(buf), "400프레임에 물 %d개, 잠근 뒤 %d개", made, count(WATER));
    check("수도꼭지가 계속 뱉는다", made > 100 && count(WATER) == made, buf);
    faucets.clear();

    // 31. 흔들면 헐거운 것만 밀린다 (벽은 창에 붙어 있으니 안 움직인다)
    clearAll();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(100, 170, 120, 178, WATER);
    fillRect(200, 170, 220, 178, STONE);
    double wx0 = meanX(WATER);
    int    stoneKeep = count(STONE);
    for (int i = 0; i < 3; ++i) shiftLoose(3, 0);
    std::snprintf(buf, sizeof(buf), "물 무게중심 %.1f → %.1f, 돌 %d개 그대로",
                  wx0, meanX(WATER), count(STONE));
    check("흔들면 헐거운 것만 밀린다",
          meanX(WATER) > wx0 + 2 && count(STONE) == stoneKeep, buf);

    // ── 배선과 게이트 ──
    std::printf("\n");

    // 32. 신호는 멀어질수록 약해지고 결국 끊긴다
    clearAll();
    fillRect(20, 90, 200, 90, WIRE);
    put(19, 90, POWER);
    run(3);
    std::snprintf(buf, sizeof(buf), "전원에서 0칸 %d, 10칸 %d, 180칸 %d (최대 %d)",
                  SIG_MAX - grid[idx(20, 90)].mass, SIG_MAX - grid[idx(30, 90)].mass,
                  SIG_MAX - grid[idx(200, 90)].mass, SIG_MAX);
    check("신호가 멀어질수록 약해진다",
          grid[idx(20, 90)].mass == SIG_MAX && grid[idx(30, 90)].mass == SIG_MAX - 10 &&
          grid[idx(200, 90)].mass == SIG_MAX - 180, buf);

    // 33. 선을 끊으면 신호가 안 넘어간다
    clearAll();
    fillRect(20, 90, 40, 90, WIRE);
    put(19, 90, POWER);
    run(3);
    int before = grid[idx(40, 90)].mass;
    grid[idx(30, 90)] = Cell{};            // 가운데를 끊는다
    run(3);
    std::snprintf(buf, sizeof(buf), "끊기 전 끝이 %d, 끊은 뒤 %d", before, grid[idx(40, 90)].mass);
    check("선을 끊으면 신호가 안 간다", before > 0 && grid[idx(40, 90)].mass == 0, buf);

    // 34. 게이트 진리표. 좌우로 받아 위아래로 내보낸다.
    {
        struct { Mat g; const char* name; bool want[4]; } gs[] = {
            { G_AND, "AND", { false, false, false, true } },
            { G_OR,  "OR",  { false, true,  true,  true } },
            { G_XOR, "XOR", { false, true,  true,  false } },
            { G_NOT, "NOT", { true,  false, false, false } },
        };
        bool allOK = true;
        char detail[128] = "";
        for (auto& g : gs)
            for (int t = 0; t < 4; ++t) {
                bool a = t & 1, b = t & 2;
                clearAll();
                placeGate(100, 90, g.g, 0);          // 아래로 내보내게 설치
                fillRect(88, 90, 98, 90, WIRE);      // 왼쪽 입력선
                fillRect(102, 90, 112, 90, WIRE);    // 오른쪽 입력선
                fillRect(100, 92, 100, 105, WIRE);   // 아래 출력선
                if (a) put(87, 90, POWER);
                if (b) put(113, 90, POWER);
                run(6);
                bool got = grid[idx(100, 104)].mass > 0;
                if (got != g.want[t]) {
                    allOK = false;
                    std::snprintf(detail, sizeof(detail), "%s 에서 (%d,%d) → %d (원하는 값 %d)",
                                  g.name, (int)a, (int)b, (int)got, (int)g.want[t]);
                }
            }
        check("게이트 넷이 진리표대로 돈다", allOK,
              allOK ? "AND · OR · XOR · NOT 모두 네 경우 다 맞음" : detail);
    }

    // 35. 돌려서 설치하면 그 방향으로 내보낸다
    {
        bool allOK = true;
        char detail[96] = "";
        for (int d = 0; d < 4; ++d) {
            clearAll();
            placeGate(100, 90, G_OR, d);
            int ox = GDX[d], oy = GDY[d], ix = -oy, iy = ox;
            put(100 + ix * (GATE_PIN + GATE_LEG), 90 + iy * (GATE_PIN + GATE_LEG), POWER);
            for (int t = GATE_PIN; t <= 14; ++t) {
                int nx = 100 + ox * t, ny = 90 + oy * t;
                if (inside(nx, ny) && grid[idx(nx, ny)].m == EMPTY) put(nx, ny, WIRE);
            }
            run(6);
            bool out  = grid[idx(100 + ox * 13, 90 + oy * 13)].mass > 0;   // 내보내는 쪽
            bool back = grid[idx(100 - ox * GATE_PIN, 90 - oy * GATE_PIN)].mass > 0;
            if (!out || back) {
                allOK = false;
                std::snprintf(detail, sizeof(detail), "%s 로 놨는데 출력 %d, 반대쪽 %d",
                              GDIR[d], (int)out, (int)back);
            }
        }
        check("돌려서 설치하면 그 방향으로 나간다", allOK,
              allOK ? "아래 · 왼쪽 · 위 · 오른쪽 넷 다 맞음" : detail);
    }

    // 36. 불 꼭지를 물에 담가도 물이 안 늘어난다
    //     불이 증기가 되던 시절엔 여기서 물이 무한히 불어났다.
    clearAll();
    faucets.clear();
    fillRect(0, H - 1, W - 1, H - 1, STONE);
    fillRect(139, 160, 139, H - 2, STONE);
    fillRect(181, 160, 181, H - 2, STONE);
    fillRect(140, 168, 180, 178, WATER);
    int water0 = count(WATER);
    putFaucet(160, 174, FIRE);
    run(2000);
    int wetNow = count(WATER) + count(STEAM) + count(ICE);
    std::snprintf(buf, sizeof(buf), "물 %d개 → 물+증기+얼음 %d개", water0, wetNow);
    check("불 꼭지가 물을 만들어내지 않는다", wetNow <= water0, buf);
    faucets.clear();

    std::printf("\n%s\n", failed ? "실패 있음" : "전부 통과");
    return failed ? 1 : 0;
}

// ─────────────────────────────────────────────────────────────
// 글자 그리기
//
// SDL_ttf 대신 stb_truetype 을 쓴다. 헤더 파일 하나라 따로 설치할 게 없다.
// 시스템에 깔린 한글 폰트를 찾아서 글자 하나하나를 작은 텍스처로 굽고,
// 한 번 구운 것은 캐시에 넣어 두고 다시 쓴다.
// ─────────────────────────────────────────────────────────────

static const char* FONT_PATHS[] = {
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/noto-cjk/NotoSansCJK-Medium.ttc",
    "/usr/share/fonts/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
    "/usr/share/fonts/TTF/NanumGothic.ttf",
};

static std::vector<unsigned char> fontData;
static stbtt_fontinfo             font;
static bool                       fontOK = false;

static bool loadFont() {
    const char* env = SDL_getenv("SAND_FONT");
    const char* tries[8];
    int n = 0;
    if (env) tries[n++] = env;
    for (const char* p : FONT_PATHS) tries[n++] = p;

    for (int i = 0; i < n; ++i) {
        SDL_RWops* f = SDL_RWFromFile(tries[i], "rb");
        if (!f) continue;
        Sint64 sz = SDL_RWsize(f);
        fontData.resize((size_t)sz);
        SDL_RWread(f, fontData.data(), 1, (size_t)sz);
        SDL_RWclose(f);

        // .ttc 는 폰트 여러 개가 든 묶음이라 시작 위치를 따로 구해야 한다.
        int off = stbtt_GetFontOffsetForIndex(fontData.data(), 0);
        if (off >= 0 && stbtt_InitFont(&font, fontData.data(), off)) {
            fontOK = true;
            return true;
        }
    }
    std::fprintf(stderr, "폰트를 못 찾음. SAND_FONT 환경변수로 지정하면 된다.\n");
    return false;
}

struct Glyph { SDL_Texture* tex; int w, h, bx, by, adv; };

static std::unordered_map<uint64_t, Glyph> glyphCache;

static const Glyph* getGlyph(SDL_Renderer* ren, int px, uint32_t cp) {
    uint64_t key = (uint64_t(px) << 32) | cp;
    auto it = glyphCache.find(key);
    if (it != glyphCache.end()) return &it->second;

    Glyph g{};
    float scale = stbtt_ScaleForPixelHeight(&font, (float)px);

    int adv, lsb;
    stbtt_GetCodepointHMetrics(&font, (int)cp, &adv, &lsb);
    g.adv = (int)(adv * scale + 0.5f);

    int x0, y0, x1, y1;
    stbtt_GetCodepointBitmapBox(&font, (int)cp, scale, scale, &x0, &y0, &x1, &y1);
    g.w = x1 - x0; g.h = y1 - y0; g.bx = x0; g.by = y0;

    if (g.w > 0 && g.h > 0) {
        std::vector<unsigned char> cov((size_t)g.w * g.h);
        stbtt_MakeCodepointBitmap(&font, cov.data(), g.w, g.h, g.w, scale, scale, (int)cp);

        // 커버리지(0~255)를 알파로. 색은 흰색으로 두고 나중에 ColorMod 로 물들인다.
        std::vector<uint32_t> px32((size_t)g.w * g.h);
        for (size_t i = 0; i < px32.size(); ++i)
            px32[i] = (uint32_t(cov[i]) << 24) | 0x00FFFFFFu;

        g.tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                                  SDL_TEXTUREACCESS_STATIC, g.w, g.h);
        SDL_UpdateTexture(g.tex, nullptr, px32.data(), g.w * 4);
        SDL_SetTextureBlendMode(g.tex, SDL_BLENDMODE_BLEND);
    }
    return &(glyphCache[key] = g);
}

// UTF-8 한 글자 읽기. 한글은 3바이트다.
static uint32_t nextCp(const char*& s) {
    unsigned char c = (unsigned char)*s++;
    if (c < 0x80) return c;
    int extra = (c >= 0xF0) ? 3 : (c >= 0xE0) ? 2 : 1;
    uint32_t cp = c & (0x3F >> extra);
    while (extra-- && (*s & 0xC0) == 0x80) cp = (cp << 6) | (*s++ & 0x3F);
    return cp;
}

static int textWidth(int px, const char* s) {
    if (!fontOK) return 0;
    float scale = stbtt_ScaleForPixelHeight(&font, (float)px);
    int w = 0;
    while (*s) {
        int adv, lsb;
        stbtt_GetCodepointHMetrics(&font, (int)nextCp(s), &adv, &lsb);
        w += (int)(adv * scale + 0.5f);
    }
    return w;
}

// (x, y) 는 글자 윗줄 기준.
static void drawText(SDL_Renderer* ren, int x, int y, int px, uint32_t col, const char* s) {
    if (!fontOK) return;
    float scale = stbtt_ScaleForPixelHeight(&font, (float)px);
    int asc, desc, gap;
    stbtt_GetFontVMetrics(&font, &asc, &desc, &gap);
    int baseline = y + (int)(asc * scale + 0.5f);

    while (*s) {
        const Glyph* g = getGlyph(ren, px, nextCp(s));
        if (g->tex) {
            SDL_SetTextureColorMod(g->tex, (col >> 16) & 0xFF, (col >> 8) & 0xFF, col & 0xFF);
            SDL_Rect d{ x + g->bx, baseline + g->by, g->w, g->h };
            SDL_RenderCopy(ren, g->tex, nullptr, &d);
        }
        x += g->adv;
    }
}

// ─────────────────────────────────────────────────────────────
// 왼쪽 판
// ─────────────────────────────────────────────────────────────

static const int PANEL_W = 252;

// 목록에 나오는 순서와 단축키
static const Mat         PAL[]     = { SAND, WATER, STONE, OIL, WOOD, METAL, GLASS, ICE,
                                       PLANT, GUNPOWDER, ACID, FIRE, BFIRE, SPARK,
                                       LAVA, MOLTEN, SMOKE, STEAM,
                                       WIRE, POWER, G_AND, G_OR, G_NOT, G_XOR, EMPTY };
static const char* const PAL_KEY[] = { "1", "2", "3", "4", "5", "6", "7", "8",
                                       "9", "0", "Q", "W", "E", "T",
                                       "A", "S", "D", "F",
                                       "Z", "X", "V", "B", "N", "M", "G" };
static const int         PAL_N     = 25;

// 목록에서는 EMPTY 를 '지우개' 로 부른다 (표시는 '공기')
static const char* palName(int i) { return PAL[i] == EMPTY ? "지우개" : INFO[PAL[i]].name; }

static Mat keyToMat(SDL_Keycode k) {
    static const SDL_Keycode KEYS[PAL_N] = {
        SDLK_1, SDLK_2, SDLK_3, SDLK_4, SDLK_5, SDLK_6, SDLK_7, SDLK_8,
        SDLK_9, SDLK_0, SDLK_q, SDLK_w, SDLK_e, SDLK_t,
        SDLK_a, SDLK_s, SDLK_d, SDLK_f,
        SDLK_z, SDLK_x, SDLK_v, SDLK_b, SDLK_n, SDLK_m, SDLK_g,
    };
    for (int i = 0; i < PAL_N; ++i) if (KEYS[i] == k) return PAL[i];
    return MAT_COUNT;   // 물질 단축키가 아님
}

struct Rect {
    int x, y, w, h;
    bool has(int px, int py) const { return px >= x && px < x + w && py >= y && py < y + h; }
    SDL_Rect sdl() const { return SDL_Rect{ x, y, w, h }; }
};

// 그리는 쪽과 누르는 쪽이 같은 좌표를 보도록 자리를 한 곳에서 정한다.
// 물질이 열아홉이라 한 줄로는 안 들어간다. 두 칸으로 나눈다.
static const int COLS     = 2;
static const int ROW_H    = 24;
static const int LIST_Y   = 40;
static const int LIST_ROWS = (PAL_N + COLS - 1) / COLS;
static const int BRUSH_Y  = LIST_Y + LIST_ROWS * ROW_H + 26;
static const int SPEED_Y  = BRUSH_Y + 52;
static const int BTN_Y    = SPEED_Y + 56;

static Rect rowRect(int i) {
    int col = i / LIST_ROWS, row = i % LIST_ROWS;   // 세로로 채운 뒤 다음 칸으로
    int w = (PANEL_W - 24) / COLS;
    return { 10 + col * (w + 4), LIST_Y + row * ROW_H, w, ROW_H - 3 };
}
static Rect brushBar()      { return { 16, BRUSH_Y + 24, PANEL_W - 32 - 56, 16 }; }
static Rect brushMinus()    { return { PANEL_W - 66, BRUSH_Y + 20, 24, 24 }; }
static Rect brushPlus()     { return { PANEL_W - 38, BRUSH_Y + 20, 24, 24 }; }
// 배속
static const float SPEEDS[]   = { 0.25f, 0.5f, 1.0f, 2.0f, 4.0f, 8.0f };
static const char* SPEED_TXT[] = { "¼", "½", "1", "2", "4", "8" };
static const int   SPEED_N    = 6;

static Rect speedBtn(int i) {
    int w = (PANEL_W - 20 - (SPEED_N - 1) * 3) / SPEED_N;
    return { 10 + i * (w + 3), SPEED_Y + 22, w, 24 };
}

static Rect btnClear()      { return { 10, BTN_Y,      PANEL_W - 20, 28 }; }
static Rect btnPause()      { return { 10, BTN_Y + 33, PANEL_W - 20, 28 }; }
static Rect btnHeat()       { return { 10, BTN_Y + 66, PANEL_W - 20, 28 }; }

static void fillRectCol(SDL_Renderer* r, Rect b, uint32_t c, uint8_t a = 255) {
    SDL_SetRenderDrawColor(r, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, a);
    SDL_Rect s = b.sdl();
    SDL_RenderFillRect(r, &s);
}

static void frameRectCol(SDL_Renderer* r, Rect b, uint32_t c, uint8_t a = 255) {
    SDL_SetRenderDrawColor(r, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, a);
    SDL_Rect s = b.sdl();
    SDL_RenderDrawRect(r, &s);
}

static void drawPanel(SDL_Renderer* ren, Mat cur, int brush, bool paused, bool heatView,
                      bool faucet, int gateDir, int speedIdx, const char* zoomTxt,
                      int used, int fps, int hx, int hy) {
    char buf[96];

    fillRectCol(ren, { 0, 0, PANEL_W, VIEW_H }, 0x16161C);
    fillRectCol(ren, { PANEL_W - 1, 0, 1, VIEW_H }, 0x2E2E38);

    drawText(ren, 14, 12, 16, 0xE6E6EE, "물질");
    if (isGate(cur)) {
        std::snprintf(buf, sizeof(buf), "%s 로 내보냄 · R 로 돌림", GDIR[gateDir & 3]);
        drawText(ren, PANEL_W - textWidth(11, buf) - 12, 16, 11, 0xC8A0F0, buf);
    } else if (faucet) {
        const char* t = "수도꼭지 — 같은 걸 한 번 더 누르면 끔";
        drawText(ren, PANEL_W - textWidth(11, t) - 12, 16, 11, 0x46C8B4, t);
    } else {
        const char* t = "같은 걸 두 번 누르면 수도꼭지";
        drawText(ren, PANEL_W - textWidth(11, t) - 12, 16, 11, 0x5A5A66, t);
    }

    for (int i = 0; i < PAL_N; ++i) {
        Rect r  = rowRect(i);
        bool on = (PAL[i] == cur);

        if (on) {
            fillRectCol(ren, r, faucet ? 0x1E4A48 : 0x2C3A52);
            frameRectCol(ren, r, faucet ? 0x46C8B4 : 0x6E9AE0);
        }

        // 색 견본
        Rect sw{ r.x + 7, r.y + 4, 15, 15 };
        if (PAL[i] == EMPTY) {          // 지우개는 색이 없으니 빈 네모로
            frameRectCol(ren, sw, 0x8A8A96);
        } else {
            fillRectCol(ren, sw, INFO[PAL[i]].color);
            frameRectCol(ren, sw, 0x000000, 90);
        }

        drawText(ren, r.x + 30, r.y + 3, 14,
                 on ? (faucet ? 0x8AF0DC : 0xFFFFFF) : 0xBFBFCB, palName(i));
        int kw = textWidth(12, PAL_KEY[i]);
        drawText(ren, r.x + r.w - kw - 9, r.y + 5, 12, on ? 0x9FC0FF : 0x6C6C7A, PAL_KEY[i]);
    }

    // 붓 크기
    std::snprintf(buf, sizeof(buf), "붓 크기   %d", brush);
    drawText(ren, 14, BRUSH_Y, 15, 0xE6E6EE, buf);

    Rect bar = brushBar();
    fillRectCol(ren, bar, 0x24242E);
    int fillw = (bar.w - 2) * brush / 40;
    fillRectCol(ren, { bar.x + 1, bar.y + 1, std::max(2, fillw), bar.h - 2 }, 0x6E9AE0);
    frameRectCol(ren, bar, 0x3A3A46);

    for (Rect b : { brushMinus(), brushPlus() }) {
        fillRectCol(ren, b, 0x24242E);
        frameRectCol(ren, b, 0x3A3A46);
    }
    drawText(ren, brushMinus().x + 8, brushMinus().y + 3, 15, 0xBFBFCB, "-");
    drawText(ren, brushPlus().x  + 7, brushPlus().y  + 3, 15, 0xBFBFCB, "+");

    // 배속
    std::snprintf(buf, sizeof(buf), "배속   %s", SPEED_TXT[speedIdx]);
    drawText(ren, 14, SPEED_Y, 15, 0xE6E6EE, buf);
    drawText(ren, PANEL_W - textWidth(11, ", .") - 12, SPEED_Y + 3, 11, 0x5A5A66, ", .");
    for (int i = 0; i < SPEED_N; ++i) {
        Rect r  = speedBtn(i);
        bool on = (i == speedIdx);
        fillRectCol(ren, r, on ? 0x2C3A52 : 0x24242E);
        frameRectCol(ren, r, on ? 0x6E9AE0 : 0x3A3A46);
        int tw = textWidth(14, SPEED_TXT[i]);
        drawText(ren, r.x + (r.w - tw) / 2, r.y + 3, 14, on ? 0xFFFFFF : 0xBFBFCB, SPEED_TXT[i]);
    }

    // 단추
    struct { Rect r; const char* label; const char* key; bool lit; } btns[] = {
        { btnClear(), "전부 지우기", "C",     false    },
        { btnPause(), paused ? "계속하기" : "멈추기", "Space", paused },
        { btnHeat(),  "열 보기", "H", heatView },
    };
    for (auto& b : btns) {
        fillRectCol(ren, b.r, b.lit ? 0x4A3A20 : 0x24242E);
        frameRectCol(ren, b.r, b.lit ? 0xC08A3E : 0x3A3A46);
        drawText(ren, b.r.x + 10, b.r.y + 5, 14, b.lit ? 0xFFD79A : 0xD6D6E0, b.label);
        int kw = textWidth(12, b.key);
        drawText(ren, b.r.x + b.r.w - kw - 9, b.r.y + 7, 12, 0x6C6C7A, b.key);
    }

    // 마우스가 가리키는 칸
    int y = btnHeat().y + 40;
    drawText(ren, 14, y, 12, 0x8A8A96, "마우스 지점");
    if (inside(hx, hy)) {
        const Cell& c = grid[idx(hx, hy)];
        std::snprintf(buf, sizeof(buf), "%s   %d°C", INFO[c.m].name, c.temp);
        uint32_t col = c.temp > 500 ? ramp(HOT, 4, c.temp)
                     : c.temp <= 0  ? 0x8AC8F0 : 0xD6D6E0;
        drawText(ren, 14, y + 17, 15, col, buf);
    } else {
        drawText(ren, 14, y + 17, 15, 0x4C4C58, "—");
    }

    // 아래쪽 안내
    y = VIEW_H - 70;
    std::snprintf(buf, sizeof(buf), "입자 %d   꼭지 %d   %d fps", used, (int)faucets.size(), fps);
    drawText(ren, 14, y - 20, 12, 0x6C6C7A, zoomTxt);
    drawText(ren, 14, y, 13, 0x8A8A96, buf);
    drawText(ren, 14, y + 20, 12, 0x6C6C7A, "우클릭 = 지우개");
    drawText(ren, 14, y + 38, 12, 0x6C6C7A, "Tab = 이 판 숨기기");
}

// ─────────────────────────────────────────────────────────────
// 장면 굽기 (./sand --shot)
//
// 창을 안 띄우고 한 장면을 돌려서 그림 파일로 뽑는다.
// 색이 제대로 나오는지 보려고 만들었다.
// ─────────────────────────────────────────────────────────────

static void writePPM(const char* path, const uint32_t* px) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    std::fprintf(f, "P6\n%d %d\n255\n", W, H);
    for (int i = 0; i < W * H; ++i) {
        unsigned char rgb[3] = {
            (unsigned char)((px[i] >> 16) & 0xFF),
            (unsigned char)((px[i] >>  8) & 0xFF),
            (unsigned char)( px[i]        & 0xFF),
        };
        std::fwrite(rgb, 1, 3, f);
    }
    std::fclose(f);
}

static int shoot() {
    initTables();
    clearAll();

    fillRect(0, 172, W - 1, 179, STONE);          // 바닥
    fillRect(20, 130, 60, 171, STONE);            // 왼쪽 돌덩이
    fillRect(30, 120, 50, 129, LAVA);             // 그 위에 용암을 붓는다
    fillRect(95, 120, 105, 171, WOOD);            // 나무 기둥
    fillRect(88, 168, 94, 171, FIRE);             // 밑동에 불
    fillRect(140, 155, 200, 171, WATER);          // 물웅덩이
    fillRect(145, 146, 195, 154, OIL);            // 그 위에 뜬 기름
    fillRect(165, 145, 175, 145, FIRE);           // 기름에 불붙이기
    fillRect(240, 162, 285, 171, ICE);            // 얼음
    fillRect(240, 152, 285, 161, WATER);          // 얼음 위의 물
    fillRect(270, 120, 315, 123, METAL);          // 금속 막대
    fillRect(268, 124, 273, 132, LAVA);           // 한쪽 끝을 용암으로 달군다

    run(150);

    static uint32_t px[W * H];
    render(px, false); writePPM("shot.ppm", px);
    render(px, true);  writePPM("shot-heat.ppm", px);
    std::printf("shot.ppm, shot-heat.ppm 씀\n");
    return 0;
}

// 물 붓는 장면을 여러 프레임 뽑는다. 움직임은 정지 화면 한 장으로는
// 판단할 수 없어서, 이어 붙여 놓고 봐야 흐르는지 튀는지 알 수 있다.
static int shootPour() {
    initTables();
    for (int sz = 6; sz <= 20; sz += 7) {
        clearAll();
        fillRect(0, H - 1, W - 1, H - 1, STONE);
        fillRect(160 - sz/2, 178 - sz, 160 + sz/2, 178, LAVA);
        int l0 = count(LAVA), half = -1, gone = -1;
        for (int f = 1; f <= 3000; ++f) {
            tick();
            int c = count(LAVA);
            if (half < 0 && c <= l0 / 2) half = f;
            if (gone < 0 && c == 0) { gone = f; break; }
        }
        std::printf("%2dx%2d 용암 %3d개: 절반 굳기 %4d프레임(%.1f초), 다 굳기 %4d프레임(%.1f초)\n",
                    sz, sz, l0, half, half/60.0f, gone, gone/60.0f);
    }
    int shots = 0;
    std::printf("pour-1..%d.ppm 씀\n", shots);
    return 0;
}

// ─────────────────────────────────────────────────────────────
// 본체
// ─────────────────────────────────────────────────────────────

int main(int argc, char** argv) {
    if (argc > 1 && std::strcmp(argv[1], "--test") == 0) {
        rngState = 12345;   // 결과가 매번 같도록 씨앗 고정
        return runTests();
    }
    if (argc > 1 && std::strcmp(argv[1], "--shot") == 0) {
        rngState = 12345;
        return shoot();
    }
    if (argc > 1 && std::strcmp(argv[1], "--pour") == 0) {
        rngState = 12345;
        return shootPour();
    }

    initTables();

    // 웨일랜드는 창 위치를 클라이언트에게 안 알려준다. 프로토콜에 그런 게 없다.
    // 창을 흔들어 안을 출렁이게 하려면 X11(XWayland)로 띄워야 한다.
    // 직접 지정한 게 없으면 X11 을 먼저 써 보고, 안 되면 원래대로 돌아간다.
    bool triedX11 = false;
    if (!SDL_getenv("SDL_VIDEODRIVER")) {
        SDL_setenv("SDL_VIDEODRIVER", "x11", 1);
        triedX11 = true;
    }
    if (SDL_Init(SDL_INIT_VIDEO) != 0) {
        if (!triedX11) {
            std::fprintf(stderr, "SDL 시작 실패: %s\n", SDL_GetError());
            return 1;
        }
        unsetenv("SDL_VIDEODRIVER");
        if (SDL_Init(SDL_INIT_VIDEO) != 0) {
            std::fprintf(stderr, "SDL 시작 실패: %s\n", SDL_GetError());
            return 1;
        }
    }

    // 확대할 때 뭉개지 말고 픽셀을 각지게 (모래 알갱이가 보여야 한다)
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "0");

    bool uiOn = true;
    auto panelW = [&] { return uiOn ? PANEL_W : 0; };

    // 확대해서 보는 자리. zoomIdx 가 0 이면 세상 전체가 보인다.
    int zoomIdx = 0, viewX = 0, viewY = 0;
    auto zoom    = [&] { return ZOOMS[zoomIdx]; };
    auto viewCW  = [&] { return VIEW_W / zoom(); };      // 보이는 칸 수
    auto viewCH  = [&] { return VIEW_H / zoom(); };
    auto clampView = [&] {
        viewX = std::clamp(viewX, 0, std::max(0, W - viewCW()));
        viewY = std::clamp(viewY, 0, std::max(0, H - viewCH()));
    };

    SDL_Window* win = SDL_CreateWindow("모래",
        SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
        VIEW_W + PANEL_W, VIEW_H, 0);

    SDL_Renderer* ren = SDL_CreateRenderer(win, -1,
        SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);

    SDL_Texture* tex = SDL_CreateTexture(ren,
        SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, W, H);

    loadFont();
    rngState = SDL_GetTicks() | 1;

    Mat  cur      = SAND;
    int  brush    = 4;
    bool paused   = false;
    bool heatView = false;
    bool faucet   = false;     // 수도꼭지 모드
    int   gateDir  = 0;        // 게이트를 어느 쪽으로 내보내게 놓을지
    int   speedIdx = 2;        // 배속 (SPEEDS 표의 자리, 2 = 1배)
    float stepAcc  = 0;        // 1배 미만도 되게 모아 뒀다 돌린다
    bool holding  = false;     // 화면에 그리는 중
    bool dragBar  = false;     // 붓 크기 막대를 끄는 중
    bool erasing  = false;
    bool panning  = false;      // 가운데 버튼으로 화면 끌기
    int  panPX = 0, panPY = 0;
    int  lastX = 0, lastY = 0;
    int  hoverX = -1, hoverY = -1;
    int  hoverPX = 0, hoverPY = 0;   // 화면 좌표 그대로
    bool running = true;

    int   winX = 0, winY = 0;
    float shakeX = 0, shakeY = 0;
    SDL_GetWindowPosition(win, &winX, &winY);

    int      fps = 0, fpsCount = 0, used = 0;
    uint32_t fpsAt = SDL_GetTicks(), statAt = 0;

    // 화면 좌표 → 그리드 좌표
    auto toGrid = [&](int mx, int my, int& gx, int& gy) {
        gx = viewX + (mx - panelW()) / zoom();
        gy = viewY + my / zoom();
    };
    auto setBrushFromBar = [&](int mx) {
        Rect b = brushBar();
        int v = 1 + (mx - b.x) * 40 / std::max(1, b.w);
        brush = std::clamp(v, 1, 40);
    };

    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
                case SDL_QUIT: running = false; break;

                case SDL_KEYDOWN: {
                    Mat k = keyToMat(e.key.keysym.sym);
                    if (k != MAT_COUNT) {
                        // 같은 걸 한 번 더 누르면 수도꼭지 모드가 켜졌다 꺼진다
                        if (k == cur) faucet = !faucet;
                        else          { cur = k; faucet = false; }
                        // 회로는 한 칸짜리로 그려야 쓸모 있다. 선이 두꺼우면
                        // 게이트 위아래도 같은 선이라 출력이 제 입력으로 돌아간다.
                        if ((isGate(cur) || cur == WIRE || cur == POWER) && brush > 1) brush = 1;
                        break;
                    }
                    switch (e.key.keysym.sym) {
                        case SDLK_LEFTBRACKET:  brush = std::max(1, brush - 1);  break;
                        case SDLK_RIGHTBRACKET: brush = std::min(40, brush + 1); break;
                        case SDLK_c:     std::fill_n(grid, W * H, Cell{}); faucets.clear(); break;
                        case SDLK_SPACE: paused = !paused; break;
                        case SDLK_h:     heatView = !heatView; break;
                        case SDLK_r:     gateDir = (gateDir + 1) & 3; break;
                        case SDLK_MINUS:  case SDLK_KP_MINUS: zoomIdx = std::max(0, zoomIdx - 1); clampView(); break;
                        case SDLK_EQUALS: case SDLK_KP_PLUS:  zoomIdx = std::min(ZOOM_N - 1, zoomIdx + 1); clampView(); break;
                        case SDLK_COMMA:  speedIdx = std::max(0, speedIdx - 1); break;
                        case SDLK_PERIOD: speedIdx = std::min(SPEED_N - 1, speedIdx + 1); break;
                        case SDLK_TAB:
                            uiOn = !uiOn;
                            SDL_SetWindowSize(win, VIEW_W + panelW(), VIEW_H);
                            break;
                        case SDLK_ESCAPE: running = false; break;
                    }
                    break;
                }

                case SDL_MOUSEBUTTONDOWN: {
                    int mx = e.button.x, my = e.button.y;
                    if (e.button.button == SDL_BUTTON_MIDDLE) {
                        panning = true; panPX = mx; panPY = my; break;
                    }

                    if (uiOn && mx < PANEL_W) {          // 판을 눌렀다
                        for (int i = 0; i < PAL_N; ++i)
                            if (rowRect(i).has(mx, my)) {
                                if (PAL[i] == cur) faucet = !faucet;
                                else               { cur = PAL[i]; faucet = false; }
                                if ((isGate(cur) || cur == WIRE || cur == POWER) && brush > 1) brush = 1;
                            }

                        if (btnClear().has(mx, my)) { std::fill_n(grid, W * H, Cell{}); faucets.clear(); }
                        if (btnPause().has(mx, my)) paused = !paused;
                        if (btnHeat().has(mx, my))  heatView = !heatView;
                        for (int i = 0; i < SPEED_N; ++i)
                            if (speedBtn(i).has(mx, my)) speedIdx = i;
                        if (brushMinus().has(mx, my)) brush = std::max(1, brush - 1);
                        if (brushPlus().has(mx, my))  brush = std::min(40, brush + 1);
                        if (brushBar().has(mx, my)) { dragBar = true; setBrushFromBar(mx); }
                        break;
                    }

                    holding = true;
                    erasing = (e.button.button == SDL_BUTTON_RIGHT);
                    toGrid(mx, my, lastX, lastY);
                    if (faucet && !erasing)          putFaucet(lastX, lastY, cur);
                    else if (isGate(cur) && !erasing) placeGate(lastX, lastY, cur, gateDir);
                    else                             paintDot(lastX, lastY, brush, erasing ? EMPTY : cur);
                    break;
                }

                case SDL_MOUSEBUTTONUP:
                    holding = false;
                    dragBar = false;
                    panning = false;
                    break;

                case SDL_MOUSEMOTION:
                    hoverPX = e.motion.x; hoverPY = e.motion.y;
                    if (panning) {
                        viewX -= (e.motion.x - panPX) / zoom();
                        viewY -= (e.motion.y - panPY) / zoom();
                        if (std::abs(e.motion.x - panPX) >= zoom()) panPX = e.motion.x;
                        if (std::abs(e.motion.y - panPY) >= zoom()) panPY = e.motion.y;
                        clampView();
                        break;
                    }
                    toGrid(e.motion.x, e.motion.y, hoverX, hoverY);

                    // 창 밖에서 버튼을 떼면 UP 이벤트가 안 온다. 그러면 손을 뗐는데도
                    // 계속 끌리는 상태로 남으므로, 실제 버튼 상태로 다시 맞춘다.
                    if (!(e.motion.state & (SDL_BUTTON_LMASK | SDL_BUTTON_RMASK))) {
                        holding = dragBar = false;
                        break;
                    }
                    if (dragBar) {
                        setBrushFromBar(e.motion.x);
                    } else if (holding) {
                        if (faucet && !erasing)           putFaucet(hoverX, hoverY, cur);
                        else if (isGate(cur) && !erasing)  { /* 부품은 끌어도 안 번진다 */ }
                        else paintLine(lastX, lastY, hoverX, hoverY, brush, erasing ? EMPTY : cur);
                        lastX = hoverX; lastY = hoverY;
                    }
                    break;

                case SDL_MOUSEWHEEL: {
                    if (!(SDL_GetModState() & KMOD_CTRL)) {
                        brush = std::clamp(brush + e.wheel.y, 1, 40);
                        break;
                    }
                    // Ctrl+휠은 확대. 커서가 가리키던 칸이 제자리에 남게 맞춘다.
                    int gx, gy;
                    toGrid(hoverPX, hoverPY, gx, gy);
                    zoomIdx = std::clamp(zoomIdx + e.wheel.y, 0, ZOOM_N - 1);
                    viewX = gx - (hoverPX - panelW()) / zoom();
                    viewY = gy - hoverPY / zoom();
                    clampView();
                    break;
                }
            }
        }

        // 창이 움직인 만큼 안에 든 것을 반대쪽으로 민다
        {
            int nx, ny;
            SDL_GetWindowPosition(win, &nx, &ny);
            int dx = nx - winX, dy = ny - winY;
            winX = nx; winY = ny;
            if (std::abs(dx) < 400 && std::abs(dy) < 400) {   // 작업공간 이동 같은 건 무시
                shakeX -= dx / (float)zoom();
                shakeY -= dy / (float)zoom();
            }
            int sx = std::clamp((int)shakeX, -4, 4);
            int sy = std::clamp((int)shakeY, -4, 4);
            if (sx || sy) {
                shiftLoose(sx, sy);
                shakeX -= sx; shakeY -= sy;
            }
            shakeX *= 0.80f; shakeY *= 0.80f;                 // 흔들림이 잦아든다
        }

        if (!paused) {
            // 1배 미만도 되도록 모아 뒀다 돌린다. 한 프레임에 여덟 번까지만.
            stepAcc += SPEEDS[speedIdx];
            for (int n = 0; n < 8 && stepAcc >= 1.0f; ++n) { tick(); stepAcc -= 1.0f; }
            if (stepAcc > 1.0f) stepAcc = 1.0f;
        } else {
            stepAcc = 0;
        }

        void* pixels; int pitch;
        SDL_LockTexture(tex, nullptr, &pixels, &pitch);
        render(static_cast<uint32_t*>(pixels), heatView);
        SDL_UnlockTexture(tex);

        SDL_SetRenderDrawColor(ren, 0x10, 0x10, 0x14, 255);
        SDL_RenderClear(ren);

        SDL_Rect src{ viewX, viewY, viewCW(), viewCH() };
        SDL_Rect dst{ panelW(), 0, VIEW_W, VIEW_H };
        SDL_RenderCopy(ren, tex, &src, &dst);

        // 입자 수 세는 건 매 프레임 할 필요 없다
        uint32_t now = SDL_GetTicks();
        if (now - statAt > 200) {
            statAt = now;
            used = 0;
            for (int i = 0; i < W * H; ++i) if (grid[i].m != EMPTY) ++used;
        }
        ++fpsCount;
        if (now - fpsAt >= 1000) {
            fps = (int)(fpsCount * 1000ull / (now - fpsAt));
            fpsCount = 0; fpsAt = now;
        }

        // 게이트를 고르면 놓일 자리를 미리 보여 준다
        if (isGate(cur) && inside(hoverX, hoverY)) {
            int d = gateDir & 3, ox = GDX[d], oy = GDY[d], ix = -oy, iy = ox;
            auto ghost = [&](int gx, int gy, uint32_t c, uint8_t al) {
                SDL_SetRenderDrawColor(ren, (c >> 16) & 0xFF, (c >> 8) & 0xFF, c & 0xFF, al);
                SDL_Rect q{ panelW() + (gx - viewX) * zoom(), (gy - viewY) * zoom(),
                            zoom(), zoom() };
                SDL_RenderFillRect(ren, &q);
            };
            for (int t = GATE_PIN; t < GATE_PIN + GATE_LEG; ++t) {
                ghost(hoverX + ix * t, hoverY + iy * t, INFO[WIRE].color, 130);
                ghost(hoverX - ix * t, hoverY - iy * t, INFO[WIRE].color, 130);
                ghost(hoverX + ox * t, hoverY + oy * t, 0xFFFFFF,         170);
            }
            for (int gy = -GATE_R; gy <= GATE_R; ++gy)
                for (int gx = -GATE_R; gx <= GATE_R; ++gx)
                    ghost(hoverX + gx, hoverY + gy, INFO[cur].color, 210);
        }

        char zbuf[64];
        std::snprintf(zbuf, sizeof(zbuf), "확대 %d배   Ctrl+휠 · 가운데끌기", zoom() / SCALE);
        if (uiOn) drawPanel(ren, cur, brush, paused, heatView, faucet, gateDir, speedIdx,
                            zbuf, used, fps, hoverX, hoverY);
        SDL_RenderPresent(ren);
    }

    for (auto& kv : glyphCache) if (kv.second.tex) SDL_DestroyTexture(kv.second.tex);
    SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(ren);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
