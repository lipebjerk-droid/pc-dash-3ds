// PC Dash 3DS: escuta o broadcast UDP do PcDash.exe e mostra os sensores num painel de carro.
#include <3ds.h>
#include <citro2d.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <malloc.h>
#include <math.h>
#include <netinet/in.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define PORT 45454
#define MAGIC "PCDASH1\n"
#define SOC_SIZE 0x100000
#define ACK "PCDASH?"      // resposta a cada pacote: faz o PC enviar direto para este 3DS
#define TIMEOUT_MS 10000
#define SWEEP_MS 1400     // ponteiros vao ao maximo e voltam ao conectar, como na partida de um carro
#define HIST 300          // amostras (1 por segundo) usadas na media e na maxima: 5 minutos
#define GRAPH 90          // amostras mostradas nos graficos
#define CFG_PATH "sdmc:/3ds/PCDash.cfg"
#define COUNT(a) ((int)(sizeof(a) / sizeof *(a)))

#define BG C2D_Color32(10, 12, 18, 255)
#define CARD C2D_Color32(27, 32, 47, 255)
#define TRACK C2D_Color32(48, 55, 78, 255)
#define WHITE C2D_Color32(238, 241, 250, 255)
#define MUTED C2D_Color32(146, 155, 182, 255)
#define GREEN C2D_Color32(110, 220, 130, 255)
#define YELLOW C2D_Color32(255, 200, 70, 255)
#define RED C2D_Color32(255, 70, 70, 255)

typedef struct {
    const char *key, *label, *fmt;
    float scale;            // converte o valor recebido para a unidade mostrada
    float min, max;         // fundo de escala do ponteiro
    int steps;              // divisoes numeradas
    float warn, danger;     // inicio das zonas amarela e vermelha
} Metric;

#define NONE 1e9f
enum { CPU_TEMP, GPU_TEMP, CPU_LOAD, GPU_LOAD, RAM, VRAM }; // indices usados no codigo
static const Metric metrics[] = {
    {"cpu.temp", "CPU temp.", "%.0f°C", 1, 20, 100, 8, 70, 85},
    {"gpu.temp", "GPU temp.", "%.0f°C", 1, 20, 100, 8, 70, 83},
    {"cpu.load", "CPU uso", "%.0f%%", 1, 0, 100, 10, 70, 90},
    {"gpu.load", "GPU uso", "%.0f%%", 1, 0, 100, 10, NONE, NONE},
    {"ram", "RAM", "%.0f%%", 1, 0, 100, 10, 75, 90},
    {"vram", "VRAM", "%.0f%%", 1, 0, 100, 10, 80, 93},
    {"vrm.temp", "VRM temp.", "%.0f°C", 1, 20, 110, 9, 85, 100},
    {"gpu.memtemp", "VRAM temp.", "%.0f°C", 1, 20, 110, 9, 85, 98},
    {"board.temp", "Placa-mãe", "%.0f°C", 1, 20, 90, 7, 55, 70},
    {"cpu.power", "CPU consumo", "%.0f W", 1, 0, 150, 5, 110, 135},
    {"gpu.power", "GPU consumo", "%.0f W", 1, 0, 350, 7, 270, 310},
    {"cpu.clock", "CPU clock", "%.2f GHz", 0.001f, 0, 5, 5, NONE, NONE},
    {"gpu.clock", "GPU clock", "%.2f GHz", 0.001f, 0, 3.5f, 7, NONE, NONE},
    {"gpu.fan", "GPU fan", "%.0f RPM", 1, 0, 3000, 6, NONE, NONE},
    {"net.down", "Download", "%.1f MB/s", 1 / 1024.0f, 0, 100, 10, NONE, NONE},
    {"net.up", "Upload", "%.1f MB/s", 1 / 1024.0f, 0, 100, 10, NONE, NONE},
};
#define METRICS COUNT(metrics)

// C2D_Color32 e funcao e nao serve como constante de tabela.
#define RGB(r, g, b) ((r) | (g) << 8 | (b) << 16 | 0xFF000000u)
static const struct { const char *name; u32 color; } themes[] = {
    {"Azul", RGB(64, 196, 255)},  {"Vermelho", RGB(255, 84, 84)},
    {"Laranja", RGB(255, 150, 50)}, {"Verde", RGB(90, 230, 140)},
    {"Roxo", RGB(180, 130, 255)}, {"Branco", RGB(238, 241, 250)},
};

static const char *const views[] = {"Ponteiros", "Detalhes"};

// Cada opcao e um byte: assim o arquivo e a tela de ajustes percorrem o mesmo vetor.
enum { OPT_VIEW, OPT_LEFT, OPT_RIGHT, OPT_SLOT1, OPT_SLOT2, OPT_SLOT3, OPT_SLOT4, OPT_THEME, OPTIONS };
static u8 opt[OPTIONS] = {0, CPU_TEMP, GPU_TEMP, CPU_LOAD, GPU_LOAD, RAM, VRAM, 0};
static const char *const optNames[OPTIONS] = {"Tela de cima", "Ponteiro esq.", "Ponteiro dir.",
    "Visor 1", "Visor 2", "Visor 3", "Visor 4", "Cor"};

static char pkt[2048];
static float hist[METRICS][HIST];
static float needle[2]; // posicao animada, de 0 a 1
static u32 accent;
static u32 *socBuf;
static int sock = -1;
static bool socUp;
static C2D_TextBuf textBuf;

// ---------- ajustes ----------

static int optCount(int i) {
    return i == OPT_VIEW ? COUNT(views) : i == OPT_THEME ? COUNT(themes) : METRICS;
}

static const char *optValue(int i) {
    return i == OPT_VIEW ? views[opt[i]] : i == OPT_THEME ? themes[opt[i]].name : metrics[opt[i]].label;
}

static void cfgLoad(void) {
    u8 saved[OPTIONS];
    FILE *f = fopen(CFG_PATH, "rb");
    if (f) {
        if (fread(saved, 1, OPTIONS, f) == OPTIONS)
            for (int i = 0; i < OPTIONS; i++)
                if (saved[i] < optCount(i)) opt[i] = saved[i];
        fclose(f);
    }
    accent = themes[opt[OPT_THEME]].color;
}

static void optChange(int i, int delta) {
    opt[i] = (opt[i] + delta + optCount(i)) % optCount(i);
    accent = themes[opt[OPT_THEME]].color;
    mkdir("sdmc:/3ds", 0777);
    FILE *f = fopen(CFG_PATH, "wb");
    if (!f) return; // sem SD gravavel o ajuste vale so ate fechar
    fwrite(opt, 1, OPTIONS, f);
    fclose(f);
}

// ---------- rede ----------

static void netClose(void) {
    if (sock >= 0) close(sock);
    sock = -1;
    if (socUp) socExit();
    socUp = false;
}

static void netOpen(void) {
    netClose();
    if (R_FAILED(socInit(socBuf, SOC_SIZE))) return;
    socUp = true;
    sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0) return;
    struct sockaddr_in addr = {0};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof addr) < 0) {
        netClose();
        return;
    }
    fcntl(sock, F_SETFL, fcntl(sock, F_GETFL, 0) | O_NONBLOCK);
}

// Esvazia a fila e fica com o pacote mais recente. Responde ao PC para ele trocar o broadcast,
// que o Wi-Fi nao retransmite quando se perde, por envio direto.
static bool netPoll(void) {
    static char buf[sizeof pkt];
    bool got = false;
    if (sock < 0) return false;
    for (;;) {
        struct sockaddr_in from;
        socklen_t fromLen = sizeof from;
        ssize_t n = recvfrom(sock, buf, sizeof buf - 1, 0, (struct sockaddr *)&from, &fromLen);
        if (n <= 0) return got;
        buf[n] = 0;
        if (strncmp(buf, MAGIC, strlen(MAGIC))) continue;
        memcpy(pkt, buf, n + 1);
        sendto(sock, ACK, strlen(ACK), 0, (struct sockaddr *)&from, fromLen);
        got = true;
    }
}

// ---------- leitura do pacote ----------

static bool str(const char *key, char *out, size_t size) {
    char pat[40];
    snprintf(pat, sizeof pat, "\n%s=", key);
    const char *p = strstr(pkt, pat);
    if (!p) {
        snprintf(out, size, "--");
        return false;
    }
    p += strlen(pat);
    snprintf(out, size, "%.*s", (int)strcspn(p, "\n"), p);
    return true;
}

static float num(const char *key) {
    char v[32];
    return str(key, v, sizeof v) ? strtof(v, NULL) : NAN;
}

// Formata um numero, ou "--" se o sensor nao existe. Vale ate 8 chamadas por texto.
static const char *val(const char *fmt, float v) {
    static char ring[8][24];
    static int i;
    char *s = ring[i++ & 7];
    if (isnan(v)) snprintf(s, sizeof ring[0], "--");
    else snprintf(s, sizeof ring[0], fmt, v);
    return s;
}

static const char *rate(float kb) {
    return kb >= 1024 ? val("%.1f MB/s", kb / 1024) : val("%.0f KB/s", kb);
}

static float metricRead(int i) {
    if (i == RAM) return num("ram.used") / num("ram.total") * 100;
    if (i == VRAM) return num("vram.used") / num("vram.total") * 100;
    return num(metrics[i].key) * metrics[i].scale;
}

static float metricNow(int i) { return hist[i][HIST - 1]; }

static void histPush(void) {
    for (int i = 0; i < METRICS; i++) {
        memmove(hist[i], hist[i] + 1, (HIST - 1) * sizeof(float));
        hist[i][HIST - 1] = metricRead(i);
    }
}

static void histStats(int m, float *avg, float *max) {
    float sum = 0;
    int n = 0;
    *max = NAN;
    for (int i = 0; i < HIST; i++) {
        float v = hist[m][i];
        if (isnan(v)) continue;
        sum += v;
        n++;
        *max = fmaxf(*max, v); // fmaxf ignora NAN
    }
    *avg = n ? sum / n : NAN;
}

// ---------- desenho ----------

static void text(float x, float y, float size, u32 color, u32 align, const char *fmt, ...) {
    char s[128];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(s, sizeof s, fmt, ap);
    va_end(ap);
    C2D_Text t;
    C2D_TextParse(&t, textBuf, s);
    C2D_TextOptimize(&t);
    C2D_DrawText(&t, C2D_WithColor | align, x, y, 0.5f, size, size, color);
}

static void rect(float x, float y, float w, float h, u32 color) {
    C2D_DrawRectSolid(x, y, 0.5f, w, h, color);
}

static void bar(float x, float y, float w, float h, float pct, u32 color) {
    rect(x, y, w, h, TRACK);
    if (pct > 0) rect(x, y, w * fminf(pct, 100) / 100, h, color);
}

static u32 metricColor(int m, float v, u32 normal) {
    return isnan(v) ? MUTED : v >= metrics[m].danger ? RED : v >= metrics[m].warn ? YELLOW : normal;
}

static u32 tempColor(float t) {
    return isnan(t) ? MUTED : t < 65 ? GREEN : t < 82 ? YELLOW : RED;
}

// Escala de 270 graus, sentido horario, de baixo-esquerda (0) a baixo-direita (1).
static float angle(float frac) { return (135 + 270 * frac) * (float)M_PI / 180; }

static float metricFrac(int m, float v) {
    const Metric *k = &metrics[m];
    return isnan(v) ? 0 : fminf(fmaxf((v - k->min) / (k->max - k->min), 0), 1);
}

static void arc(float cx, float cy, float r0, float r1, float from, float to, u32 color) {
    int n = ceilf((to - from) * 60);
    for (int i = 0; i < n; i++) {
        float a = angle(from + (to - from) * i / n), b = angle(from + (to - from) * (i + 1) / n);
        float ca = cosf(a), sa = sinf(a), cb = cosf(b), sb = sinf(b);
        float x0 = cx + ca * r0, y0 = cy + sa * r0, x1 = cx + ca * r1, y1 = cy + sa * r1;
        float x2 = cx + cb * r0, y2 = cy + sb * r0, x3 = cx + cb * r1, y3 = cy + sb * r1;
        C2D_DrawTriangle(x0, y0, color, x1, y1, color, x2, y2, color, 0.5f);
        C2D_DrawTriangle(x1, y1, color, x3, y3, color, x2, y2, color, 0.5f);
    }
}

static void gauge(float cx, float cy, int m, float pos) {
    const float R = 90;
    const Metric *k = &metrics[m];
    float v = metricNow(m), avg, max;
    histStats(m, &avg, &max);

    // Aro, mostrador e zonas.
    C2D_DrawCircleSolid(cx, cy, 0.5f, R + 3, TRACK);
    C2D_DrawCircleSolid(cx, cy, 0.5f, R + 1, C2D_Color32(18, 21, 32, 255));
    arc(cx, cy, R - 9, R - 3, 0, 1, TRACK);
    if (pos > 0.005f) arc(cx, cy, R - 9, R - 3, 0, pos, metricColor(m, v, accent));
    if (k->danger < k->max) {
        float w = metricFrac(m, k->warn), d = metricFrac(m, k->danger);
        arc(cx, cy, R - 2, R + 1, w, d, YELLOW);
        arc(cx, cy, R - 2, R + 1, d, 1, RED);
    }

    // Marcacoes: uma numerada e uma curta entre cada par.
    for (int i = 0; i <= k->steps * 2; i++) {
        float f = i / (k->steps * 2.0f), a = angle(f), c = cosf(a), s = sinf(a);
        bool major = !(i & 1);
        float mark = k->min + (k->max - k->min) * f, in = R - (major ? 20 : 15);
        u32 color = major ? metricColor(m, mark, WHITE) : MUTED;
        C2D_DrawLine(cx + c * in, cy + s * in, color, cx + c * (R - 10), cy + s * (R - 10), color, major ? 2 : 1, 0.5f);
        if (major) text(cx + c * (R - 31), cy + s * (R - 31) - 6, 0.38f, color, C2D_AlignCenter, "%g", mark);
    }

    // Media dos ultimos 5 minutos: marquinha branca no aro.
    if (!isnan(avg)) {
        float a = angle(metricFrac(m, avg)), c = cosf(a), s = sinf(a);
        C2D_DrawLine(cx + c * (R - 12), cy + s * (R - 12), WHITE, cx + c * (R + 2), cy + s * (R + 2), WHITE, 3, 0.5f);
    }

    text(cx, cy + 20, 0.8f, metricColor(m, v, WHITE), C2D_AlignCenter, "%s", val(k->fmt, v));
    text(cx, cy + 44, 0.45f, accent, C2D_AlignCenter, "%s", k->label);

    // Ponteiro por ultimo, sobre os numeros.
    float a = angle(pos), c = cosf(a), s = sinf(a);
    C2D_DrawTriangle(cx - s * 4, cy + c * 4, RED, cx + s * 4, cy - c * 4, RED,
                     cx + c * (R - 13), cy + s * (R - 13), RED, 0.5f);
    C2D_DrawTriangle(cx - s * 4, cy + c * 4, RED, cx + s * 4, cy - c * 4, RED, cx - c * 14, cy - s * 14, RED, 0.5f);
    C2D_DrawCircleSolid(cx, cy, 0.5f, 9, TRACK);
    C2D_DrawCircleSolid(cx, cy, 0.5f, 5, WHITE);

    text(cx, cy + 62, 0.38f, MUTED, C2D_AlignCenter, "méd %s  máx %s", val(k->fmt, avg), val(k->fmt, max));
}

static void drawGauges(void) {
    gauge(102, 118, opt[OPT_LEFT], needle[0]);
    gauge(298, 118, opt[OPT_RIGHT], needle[1]);
    for (int i = 0; i < 4; i++) {
        int m = opt[OPT_SLOT1 + i];
        float x = 4 + i * 99, v = metricNow(m);
        rect(x, 213, 95, 26, CARD);
        rect(x, 213, 2, 26, accent);
        text(x + 48, 212, 0.36f, MUTED, C2D_AlignCenter, "%s", metrics[m].label);
        text(x + 48, 222, 0.52f, metricColor(m, v, WHITE), C2D_AlignCenter, "%s", val(metrics[m].fmt, v));
    }
}

static void chip(float x, const char *title, const char *nameKey, int temp, int load, const char *clock, const char *power) {
    char name[48];
    str(nameKey, name, sizeof name);
    rect(x, 28, 191, 206, CARD);
    text(x + 8, 31, 0.55f, accent, 0, "%s", title);
    text(x + 8, 48, 0.40f, MUTED, 0, "%s", name);
    text(x + 8, 60, 1.15f, metricColor(temp, metricNow(temp), GREEN), 0, "%s", val("%.0f°C", metricNow(temp)));
    text(x + 183, 60, 1.15f, WHITE, C2D_AlignRight, "%s", val("%.0f%%", metricNow(load)));
    bar(x + 8, 98, 175, 8, metricNow(load), accent);
    text(x + 8, 111, 0.48f, MUTED, 0, "Clock");
    text(x + 183, 111, 0.48f, WHITE, C2D_AlignRight, "%s", val("%.0f MHz", num(clock)));
    text(x + 8, 127, 0.48f, MUTED, 0, "Consumo");
    text(x + 183, 127, 0.48f, WHITE, C2D_AlignRight, "%s", val("%.0f W", num(power)));
    rect(x + 8, 148, 175, 78, BG);
    const float step = 175.0f / GRAPH;
    for (int i = 0; i < GRAPH; i++) {
        float h = 78 * hist[load][HIST - GRAPH + i] / 100;
        if (h > 0) rect(x + 8 + i * step, 226 - h, step, h, accent);
    }
}

static void drawTop(bool online) {
    char host[32], clock[8];
    if (!online) {
        text(200, 88, 0.8f, WHITE, C2D_AlignCenter, "Procurando o PC...");
        text(200, 120, 0.5f, MUTED, C2D_AlignCenter, "Abra o PcDash no PC e use a mesma rede Wi-Fi");
        return;
    }
    str("host", host, sizeof host);
    str("time", clock, sizeof clock);
    float up = num("uptime");
    text(8, 3, 0.5f, WHITE, 0, "%s", host);
    if (!isnan(up)) text(200, 5, 0.42f, MUTED, C2D_AlignCenter, "ligado há %dh%02d", (int)up / 60, (int)up % 60);
    text(392, 3, 0.5f, WHITE, C2D_AlignRight, "%s", clock);
    if (opt[OPT_VIEW] == 0) {
        drawGauges();
    } else {
        chip(6, "CPU", "cpu.name", CPU_TEMP, CPU_LOAD, "cpu.clock", "cpu.power");
        chip(203, "GPU", "gpu.name", GPU_TEMP, GPU_LOAD, "gpu.clock", "gpu.power");
    }
}

static void memory(float y, const char *title, int m, float used, float total, float temp) {
    text(14, y, 0.5f, WHITE, 0, "%s", title);
    if (!isnan(temp)) text(150, y, 0.5f, tempColor(temp), C2D_AlignCenter, "%s", val("%.0f°C", temp));
    text(306, y, 0.5f, WHITE, C2D_AlignRight, "%s / %s", val("%.1f", used), val("%.0f GB", total));
    bar(14, y + 18, 292, 8, metricNow(m), metricColor(m, metricNow(m), accent));
}

static void pageGeneral(void) {
    rect(6, 32, 308, 72, CARD);
    memory(37, "RAM", RAM, num("ram.used"), num("ram.total"), NAN);
    memory(70, "VRAM", VRAM, num("vram.used"), num("vram.total"), num("gpu.memtemp"));

    rect(6, 110, 308, 24, CARD);
    text(14, 114, 0.5f, GREEN, 0, "Baixando %s", rate(num("net.down")));
    text(306, 114, 0.5f, YELLOW, C2D_AlignRight, "Enviando %s", rate(num("net.up")));

    rect(6, 140, 308, 94, CARD);
    text(14, 144, 0.45f, MUTED, 0, "VRM %s", val("%.0f°C", num("vrm.temp")));
    text(306, 144, 0.45f, MUTED, C2D_AlignRight, "Memória GPU %s", val("%.0f MHz", num("gpu.memclock")));
    text(14, 160, 0.45f, MUTED, 0, "Fan GPU %s", val("%.0f RPM", num("gpu.fan")));
    text(306, 160, 0.45f, MUTED, C2D_AlignRight, "Placa-mãe %s", val("%.0f°C", num("board.temp")));
    for (int i = 0; i < 4; i++) {
        char key[16], name[24];
        snprintf(key, sizeof key, "fan%d.name", i);
        if (!str(key, name, sizeof name)) break;
        snprintf(key, sizeof key, "fan%d.rpm", i);
        bool right = i & 1;
        text(right ? 306 : 14, 180 + i / 2 * 18, 0.45f, WHITE, right ? C2D_AlignRight : 0,
             "%s %s", name, val("%.0f RPM", num(key)));
    }
}

static void pageCores(void) {
    float cores = num("cores");
    int n = isnan(cores) ? 0 : (int)cores, rows = n > 8 ? 8 : n;
    rect(6, 32, 308, 202, CARD);
    for (int i = 0; i < n && i < 16; i++) {
        char key[12];
        snprintf(key, sizeof key, "core%d", i);
        float v = num(key), w = n > 8 ? 146 : 292;
        float x = 14 + i / 8 * 150, y = 37 + i % 8 * (194.0f / rows);
        text(x, y, 0.42f, MUTED, 0, "Núcleo %d", i + 1);
        text(x + w - 4, y, 0.42f, WHITE, C2D_AlignRight, "%s", val("%.0f%%", v));
        bar(x, y + 14, w - 4, 6, v, metricColor(CPU_LOAD, v, accent));
    }
}

static void pageDisks(void) {
    for (int i = 0; i < 4; i++) {
        char key[16], name[48];
        snprintf(key, sizeof key, "disk%d.name", i);
        if (!str(key, name, sizeof name)) break;
        snprintf(key, sizeof key, "disk%d.temp", i);
        float temp = num(key), y = 32 + i * 51;
        snprintf(key, sizeof key, "disk%d.used", i);
        float used = num(key);
        rect(6, y, 308, 47, CARD);
        text(14, y + 3, 0.48f, WHITE, 0, "%s", name);
        text(306, y + 3, 0.48f, tempColor(temp), C2D_AlignRight, "%s", val("%.0f°C", temp));
        text(306, y + 18, 0.42f, MUTED, C2D_AlignRight, "%s", val("%.0f%% usado", used));
        bar(14, y + 34, 292, 7, used, used > 90 ? RED : accent);
    }
}

#define OPT_Y 31
#define OPT_H 26
#define OPT_X 120 // inicio do seletor; metade esquerda volta, metade direita avanca

static void pageOptions(void) {
    for (int i = 0; i < OPTIONS; i++) {
        float y = OPT_Y + i * OPT_H;
        rect(6, y, 308, OPT_H - 3, CARD);
        text(14, y + 4, 0.46f, MUTED, 0, "%s", optNames[i]);
        text(OPT_X + 10, y + 3, 0.5f, accent, 0, "<");
        text(OPT_X + 97, y + 4, 0.46f, WHITE, C2D_AlignCenter, "%s", optValue(i));
        text(306, y + 3, 0.5f, accent, C2D_AlignRight, ">");
    }
}

static const struct { const char *name; void (*draw)(void); } pages[] = {
    {"Geral", pageGeneral}, {"Núcleos", pageCores}, {"Discos", pageDisks}, {"Ajustes", pageOptions},
};
#define PAGES COUNT(pages)
#define PAGE_OPTIONS (PAGES - 1)

static void drawBottom(bool online, int page) {
    if (!online) {
        text(160, 105, 0.5f, MUTED, C2D_AlignCenter, "START ou HOME para sair");
        return;
    }
    for (int i = 0; i < PAGES; i++) {
        rect(6 + i * 78, 3, 74, 24, i == page ? accent : CARD);
        text(43 + i * 78, 7, 0.46f, i == page ? BG : MUTED, C2D_AlignCenter, "%s", pages[i].name);
    }
    pages[page].draw();
}

static void moveNeedles(u64 sinceOnline) {
    for (int i = 0; i < 2; i++) {
        int m = opt[OPT_LEFT + i];
        if (sinceOnline < SWEEP_MS) {
            float t = (float)sinceOnline / SWEEP_MS;
            needle[i] = t < 0.5f ? t * 2 : 2 - t * 2;
        } else {
            needle[i] += (metricFrac(m, metricNow(m)) - needle[i]) * 0.1f;
        }
    }
}

int main(void) {
    gfxInitDefault();
    C3D_Init(C3D_DEFAULT_CMDBUF_SIZE);
    C2D_Init(C2D_DEFAULT_MAX_OBJECTS);
    C2D_Prepare();
    C3D_RenderTarget *top = C2D_CreateScreenTarget(GFX_TOP, GFX_LEFT);
    C3D_RenderTarget *bottom = C2D_CreateScreenTarget(GFX_BOTTOM, GFX_LEFT);
    textBuf = C2D_TextBufNew(4096);
    socBuf = memalign(0x1000, SOC_SIZE);
    for (int m = 0; m < METRICS; m++)
        for (int i = 0; i < HIST; i++) hist[m][i] = NAN;

    int page = 0;
    bool online = false;
    cfgLoad();
    netOpen();
    u64 last = osGetTime(); // ultimo pacote ou ultima tentativa de conexao
    u64 since = 0;          // inicio da conexao atual

    while (aptMainLoop()) {
        hidScanInput();
        u32 down = hidKeysDown();
        if (down & KEY_START) break;
        if (online) {
            if (down & (KEY_R | KEY_DRIGHT)) page = (page + 1) % PAGES;
            if (down & (KEY_L | KEY_DLEFT)) page = (page + PAGES - 1) % PAGES;
            if (down & KEY_X) optChange(OPT_VIEW, 1);
            if (down & KEY_TOUCH) {
                touchPosition t;
                hidTouchRead(&t);
                int row = (t.py - OPT_Y) / OPT_H;
                if (t.py < 29) page = t.px / 80;
                else if (page == PAGE_OPTIONS && t.px >= OPT_X && row < OPTIONS)
                    optChange(row, t.px < OPT_X + 97 ? -1 : 1);
            }
        }

        u64 now = osGetTime();
        if (netPoll()) {
            if (!online) since = now;
            online = true;
            last = now;
            histPush();
        } else if (now - last > TIMEOUT_MS) {
            // PC desligado, Wi-Fi caiu ou o 3DS voltou do sleep: recomeca a rede do zero.
            online = false;
            netOpen();
            last = osGetTime();
        }
        moveNeedles(now - since);

        C2D_TextBufClear(textBuf);
        C3D_FrameBegin(C3D_FRAME_SYNCDRAW);
        C2D_TargetClear(top, BG);
        C2D_SceneBegin(top);
        drawTop(online);
        C2D_TargetClear(bottom, BG);
        C2D_SceneBegin(bottom);
        drawBottom(online, page);
        C3D_FrameEnd(0);
    }

    netClose();
    free(socBuf);
    C2D_TextBufDelete(textBuf);
    C2D_Fini();
    C3D_Fini();
    gfxExit();
    return 0;
}
