/* GTA VI Dynamic Weather for the PS5 (PPSA38500 01.002.002), a payload that stays running.
 *
 * Rain that falls (always on): the rainy weather types (rain, shower, drizzle, thunderstorm, tropical storm, thunder)
 * point at precipitation presets with zero rain, so the sky gets dark and nothing falls. Every few
 * seconds, while GTA VI runs, this points each dry rainy type at the game's own rainy base preset
 * and gives the thunder types rain particles. Port of KetcappDev/Larp-Universal-Rain-Fix (MIT).
 * Most rainy types also carry a clear sky modifier (high pressure or clear), which kept a sunny
 * sky over the rain; that modifier is taken off them, as the rainy base types have none.
 *
 * Weather mode (weather = in CONFIG_PATH, the game's own by default):
 *   real: the current weather of a real place (Open-Meteo, no key needed). The place is a city
 *         name, looked up with Open-Meteo's geocoding, or a latitude and longitude.
 *   sun, clouds, overcast, fog, drizzle, light rain, rain, heavy rain, thunderstorm: that look,
 *         all the time.
 * Every regional weather type is pointed at the matching base preset and particles, so whatever
 * the game picks looks the same. Going back to the game's own weather puts every type back as it
 * was. The file is read every few seconds, so it can be switched with the game open.
 *
 * Smooth changes: writing a new look into the type the game shows would make the sky jump. That
 * type is left alone; a helper type gets the new look and the game's own timed weather change (the
 * one missions use) blends the screen into it over transition_seconds. Then the old type gets the
 * new look too and the game goes back to its own cycle, which now looks the same. Right after the
 * game starts or a save loads, everything changes at once, while nobody is looking at the sky.
 *
 * Only memory is changed, never a game file. If the game code does not match, nothing is written.
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netdb.h>
#include <netinet/in.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <ps5/kernel.h>
#include <ps5/mdbg.h>

#define VERSION "1.6"
#define LOG_PATH "/data/gta6-dynamic-weather.log"
#define CONFIG_PATH "/data/gta6-dynamic-weather.ini"
#define SNAP_PATH "/data/gta6-dynamic-weather.snap" /* original types while another weather is shown */
#define SINGLE_PORT 9098                     /* bound on loopback so a second copy exits */

/* Game addresses (no ASLR on this jailbreak) */
#define TYPES_COUNT 0x0db96a00ULL /* u32 */
#define TYPES_PTR 0x0db96a38ULL   /* pointer to the weather type records */
#define TYPE_SIZE 0x38
#define TYPE_ATMOS 0x04     /* u32, the type's atmosphere modifier hash (0 = none) */
#define TYPE_PARTICLES 0x0c /* u32 hash */
#define TYPE_PRESET 0x28    /* pointer, preset +0x18 is the rain amount */
#define TYPE_KIND 0x30      /* pointer to the kind's name hash */
#define PRESET_RAIN 0x18
#define FIRST_REGIONAL 17
#define MAX_TYPES 1024
#define NO_PARTICLES 0x03ab85b6u
#define DRIZZLE_PARTICLES 0x342dc4b6u
#define RAIN_PARTICLES 0x20454440u
#define HEAVY_PARTICLES 0x60ce51bbu
#define STORM_PARTICLES 0x753496aeu
#define ATMOS_CLEAR 0x85f8c434u /* joaat("w_mod_atmos_clear") */
#define ATMOS_HIPR 0x11b494d3u  /* joaat("w_mod_atmos_hipr"), high pressure */

/* The weather the game shows, read as one block of WX_LEN bytes from WX_STATE.
 * prev, next: the types it blends from and to (s32 indexes).
 * The timed change is the one scripts start: the game blends what it shows into the target type over
 * the given time, and with persist set it then holds that type (forced), like a mission does. */
#define WX_STATE 0x0db96d10ULL
#define WX_LEN 0x40
#define WX_PREV 0x0db96d10ULL    /* s32 prev, s32 next */
#define WX_TARGET 0x0db96d30ULL  /* s32, -1 = no timed change */
#define WX_TIMER 0x0db96d34ULL   /* floats: length (ms), time left (ms), progress */
#define WX_PERSIST 0x0db96d45ULL /* byte, 1 = hold the target afterwards */
#define WX_FORCED 0x0db96d4cULL  /* s32, -1 = the game's own cycle */

/* Base weather types (records 0..16) */
enum { B_SUNNY = 1, B_FOG = 3, B_CLOUDS = 4, B_OVERCAST = 5, B_DRIZZLE = 7, B_RAIN = 8,
       B_THUNDERSTORM = 10, B_HURRICANE = 11, B_SHOWER = 12 };

/* The weather apply function loads TYPES_PTR here: mov rax, [rip+0x0c2a4276] */
#define CODE_CHECK_AT 0x018f27bbULL
static const uint8_t CODE_CHECK[7] = {0x48, 0x8b, 0x05, 0x76, 0x42, 0x2a, 0x0c};

/* kinfo_proc offsets */
#define KP_PID 72
#define KP_COMM 447

#define WEATHER_HOST "api.open-meteo.com"
#define GEO_HOST "geocoding-api.open-meteo.com"

static void log_line(const char *fmt, ...) {
    FILE *f = fopen(LOG_PATH, "a");
    if (!f) return;
    time_t now = time(NULL);
    struct tm t;
    localtime_r(&now, &t);
    fprintf(f, "%04d-%02d-%02d %02d:%02d:%02d ", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    va_list ap;
    va_start(ap, fmt);
    vfprintf(f, fmt, ap);
    va_end(ap);
    fputc('\n', f);
    fclose(f);
}

static time_t mono(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec;
}

/* ---------- config ---------- */

enum { MODE_GAME, MODE_REAL, MODE_FIXED };
#define CODE_HURRICANE 1000 /* outside the WMO codes (0 to 99) */

/* The looks "weather =" can hold, as the WMO code target_for() turns into that look */
static const struct {
    const char *name;
    int code;
} LOOKS[] = {{"sun", 0},           {"clouds", 2}, {"overcast", 3},   {"fog", 45},          {"drizzle", 51},
             {"light rain", 61},   {"rain", 63},  {"heavy rain", 65}, {"thunderstorm", 95},
             {"hurricane", CODE_HURRICANE}};

typedef struct {
    int mode;         /* MODE_GAME, MODE_REAL or MODE_FIXED */
    int fixed_code;   /* the look's WMO code with MODE_FIXED */
    char unknown[32]; /* a "weather =" value that is none of the above */
    char city[96];   /* looked up with Open-Meteo's geocoding when set */
    char country[3]; /* optional ISO 3166 code to pick the right city, like BR or US */
    int has_coords;  /* latitude and longitude both given */
    double lat, lon;
    int refresh_min;
    int blend_sec; /* how long the weather on screen takes to change */
} config_t;

static const char DEFAULT_CONFIG[] =
    "# GTA VI Dynamic Weather settings. Read every few seconds, no restart needed.\n"
    "#\n"
    "# weather = game          the game's own weather (rain still falls when it rains)\n"
    "# weather = real          the current weather of the place below\n"
    "# weather = <look>        always that look: sun, clouds, overcast, fog, drizzle,\n"
    "#                         light rain, rain, heavy rain, thunderstorm or hurricane\n"
    "weather = game\n"
    "\n"
    "# For weather = real. The place to follow: a city name, in any language, accents are fine.\n"
    "# Add a two-letter country code when the name exists in more than one country.\n"
    "#   city = Curitiba\n"
    "#   city = Springfield\n"
    "#   country = US\n"
    "city =\n"
    "country =\n"
    "\n"
    "# Or the coordinates in decimal degrees (used when city is empty):\n"
    "# latitude = -25.43\n"
    "# longitude = -49.27\n"
    "\n"
    "# How often to ask for the weather, in minutes (5 to 180)\n"
    "refresh_minutes = 15\n"
    "\n"
    "# How long a change of weather takes on screen, in seconds (5 to 600)\n"
    "transition_seconds = 30\n";

static void read_config(config_t *c) {
    int got_lat = 0, got_lon = 0, got_mode = 0, legacy_real = 0;
    memset(c, 0, sizeof(*c));
    c->refresh_min = 15;
    c->blend_sec = 30;
    FILE *f = fopen(CONFIG_PATH, "r");
    if (!f) {
        f = fopen(CONFIG_PATH, "w");
        if (f) {
            fputs(DEFAULT_CONFIG, f);
            fclose(f);
        }
        return;
    }
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        char *p = line;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == ';') continue;
        char *eq = strchr(p, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = p, *val = eq + 1;
        for (char *e = eq - 1; e >= key && (*e == ' ' || *e == '\t'); e--) *e = 0;
        while (*val == ' ' || *val == '\t') val++;
        size_t vl = strlen(val);
        while (vl && (val[vl - 1] == '\n' || val[vl - 1] == '\r' || val[vl - 1] == ' ' || val[vl - 1] == '\t'))
            val[--vl] = 0;
        if (strcmp(key, "weather") == 0) {
            got_mode = 1;
            c->unknown[0] = 0;
            if (strcasecmp(val, "game") == 0) {
                c->mode = MODE_GAME;
            } else if (strcasecmp(val, "real") == 0) {
                c->mode = MODE_REAL;
            } else {
                c->mode = MODE_GAME;
                for (size_t i = 0; i < sizeof(LOOKS) / sizeof(LOOKS[0]); i++)
                    if (strcasecmp(val, LOOKS[i].name) == 0) c->mode = MODE_FIXED, c->fixed_code = LOOKS[i].code;
                if (c->mode == MODE_GAME) snprintf(c->unknown, sizeof(c->unknown), "%s", val);
            }
            continue;
        }
        if (strcmp(key, "city") == 0) {
            snprintf(c->city, sizeof(c->city), "%s", val);
            continue;
        }
        if (strcmp(key, "country") == 0) {
            if (vl == 2) snprintf(c->country, sizeof(c->country), "%c%c", val[0] & ~0x20, val[1] & ~0x20);
            continue;
        }
        char *end;
        double d = strtod(val, &end);
        if (end == val) continue;
        if (strcmp(key, "real_weather") == 0) legacy_real = d != 0; /* the switch of 1.1 to 1.3 */
        else if (strcmp(key, "latitude") == 0 && d >= -90 && d <= 90) c->lat = d, got_lat = 1;
        else if (strcmp(key, "longitude") == 0 && d >= -180 && d <= 180) c->lon = d, got_lon = 1;
        else if (strcmp(key, "refresh_minutes") == 0 && d >= 5 && d <= 180) c->refresh_min = (int)d;
        else if (strcmp(key, "transition_seconds") == 0 && d >= 5 && d <= 600) c->blend_sec = (int)d;
    }
    fclose(f);
    c->has_coords = got_lat && got_lon;
    if (!got_mode && legacy_real) c->mode = MODE_REAL;
}

/* ---------- real weather ---------- */

typedef struct {
    int base;           /* base type whose preset is shown, -1 = leave the game alone */
    uint32_t particles; /* particle set for the regional types */
    const char *name;
} target_t;

/* WMO weather code (Open-Meteo "weather_code") to a look in the game */
static target_t target_for(int code) {
    target_t t = {-1, NO_PARTICLES, "unknown"};
    switch (code) {
    case 0: case 1: t.base = B_SUNNY; t.name = "sun"; break;
    case 2: t.base = B_CLOUDS; t.name = "clouds"; break;
    case 3: t.base = B_OVERCAST; t.name = "overcast"; break;
    case 45: case 48: t.base = B_FOG; t.name = "fog"; break;
    case 51: case 53: case 55: case 56: case 57:
        t.base = B_DRIZZLE; t.particles = DRIZZLE_PARTICLES; t.name = "drizzle"; break;
    case 61: case 80:
        t.base = B_SHOWER; t.particles = RAIN_PARTICLES; t.name = "light rain"; break;
    case 63: case 66: case 81: case 71: case 73: case 75: case 77: case 85: case 86:
        t.base = B_RAIN; t.particles = RAIN_PARTICLES; t.name = "rain"; break;
    case 65: case 67: case 82:
        t.base = B_THUNDERSTORM; t.particles = HEAVY_PARTICLES; t.name = "heavy rain"; break;
    case 95: case 96: case 99:
        t.base = B_THUNDERSTORM; t.particles = STORM_PARTICLES; t.name = "thunderstorm"; break;
    case CODE_HURRICANE: /* no WMO code, only "weather = hurricane" */
        t.base = B_HURRICANE; t.particles = STORM_PARTICLES; t.name = "hurricane"; break;
    default: break;
    }
    return t;
}

static int connect_timeout(const struct sockaddr_in *sa, int seconds) {
    int s = socket(AF_INET, SOCK_STREAM, 0);
    if (s < 0) return -1;
    int fl = fcntl(s, F_GETFL, 0);
    fcntl(s, F_SETFL, fl | O_NONBLOCK);
    int rc = connect(s, (const struct sockaddr *)sa, sizeof(*sa));
    if (rc != 0 && errno == EINPROGRESS) {
        fd_set w;
        FD_ZERO(&w);
        FD_SET(s, &w);
        struct timeval tv = {seconds, 0};
        int err = 0;
        socklen_t el = sizeof(err);
        if (select(s + 1, NULL, &w, NULL, &tv) == 1 && getsockopt(s, SOL_SOCKET, SO_ERROR, &err, &el) == 0 && err == 0)
            rc = 0;
    }
    if (rc != 0) {
        close(s);
        return -1;
    }
    fcntl(s, F_SETFL, fl);
    struct timeval tv = {seconds, 0};
    setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
    setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
    return s;
}

static char http_buf[8192];

/* GET http://host/path. Returns the whole answer (headers included) in http_buf when the status is
 * 200, or NULL with *why set. */
static const char *http_get(const char *host, const char *path, const char **why) {
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof(hints));
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, NULL, &hints, &res) != 0 || !res) {
        *why = "DNS lookup failed";
        return NULL;
    }
    struct sockaddr_in sa = *(struct sockaddr_in *)res->ai_addr;
    freeaddrinfo(res);
    sa.sin_port = htons(80);

    int s = connect_timeout(&sa, 10);
    if (s < 0) {
        *why = "could not connect";
        return NULL;
    }
    char req[640];
    int n = snprintf(req, sizeof(req),
                     "GET %s HTTP/1.0\r\nHost: %s\r\nUser-Agent: gta6-dynamic-weather/" VERSION
                     "\r\nConnection: close\r\n\r\n",
                     path, host);
    if (n <= 0 || n >= (int)sizeof(req) || send(s, req, (size_t)n, 0) != n) {
        close(s);
        *why = "send failed";
        return NULL;
    }
    size_t got = 0;
    for (;;) {
        ssize_t r = recv(s, http_buf + got, sizeof(http_buf) - 1 - got, 0);
        if (r <= 0) break;
        got += (size_t)r;
        if (got >= sizeof(http_buf) - 1) break;
    }
    close(s);
    http_buf[got] = 0;

    if (strncmp(http_buf, "HTTP/1.", 7) != 0 || strncmp(http_buf + 8, " 200", 4) != 0) {
        *why = "bad HTTP answer";
        return NULL;
    }
    return http_buf;
}

/* Copies the JSON string value of "key" found after from, or "" */
static void json_str(const char *from, const char *key, char *out, size_t size) {
    char pat[40];
    snprintf(pat, sizeof(pat), "\"%s\":\"", key);
    const char *v = strstr(from, pat);
    size_t n = 0;
    if (v) {
        v += strlen(pat);
        while (v[n] && v[n] != '"' && n + 1 < size) n++;
        memcpy(out, v, n);
    }
    out[n] = 0;
}

/* Looks a city up with Open-Meteo's geocoding. Returns 1 with the coordinates and a readable
 * "name, region, country" in label, 0 with *why set. */
static int find_city(const char *city, const char *country, double *lat, double *lon, char *label,
                     size_t label_size, const char **why) {
    static const char hex[] = "0123456789ABCDEF";
    char path[480], *p = path;
    p += snprintf(path, sizeof(path), "/v1/search?count=1&format=json&name=");
    for (const unsigned char *c = (const unsigned char *)city; *c && p < path + sizeof(path) - 40; c++) {
        if ((*c >= 'A' && *c <= 'Z') || (*c >= 'a' && *c <= 'z') || (*c >= '0' && *c <= '9') || *c == '-' ||
            *c == '.' || *c == '_' || *c == '~') {
            *p++ = (char)*c;
        } else {
            *p++ = '%';
            *p++ = hex[*c >> 4];
            *p++ = hex[*c & 15];
        }
    }
    *p = 0;
    if (country[0]) snprintf(p, sizeof(path) - (size_t)(p - path), "&countryCode=%s", country);

    const char *ans = http_get(GEO_HOST, path, why);
    if (!ans) return 0;
    const char *r = strstr(ans, "\"results\":[{");
    const char *la = r ? strstr(r, "\"latitude\":") : NULL;
    const char *lo = r ? strstr(r, "\"longitude\":") : NULL;
    if (!r || !la || !lo) {
        *why = "no such city";
        return 0;
    }
    char *end;
    double y = strtod(la + 11, &end), x;
    if (end == la + 11 || y < -90 || y > 90) {
        *why = "unreadable coordinates";
        return 0;
    }
    x = strtod(lo + 12, &end);
    if (end == lo + 12 || x < -180 || x > 180) {
        *why = "unreadable coordinates";
        return 0;
    }
    char name[96], region[96], land[96];
    json_str(r, "name", name, sizeof(name));
    json_str(r, "admin1", region, sizeof(region));
    json_str(r, "country", land, sizeof(land));
    snprintf(label, label_size, "%s%s%s%s%s", name[0] ? name : city, region[0] ? ", " : "", region,
             land[0] ? ", " : "", land);
    *lat = y;
    *lon = x;
    return 1;
}

/* The current WMO weather code at lat/lon, or -1 with *why set */
static int fetch_weather(double lat, double lon, const char **why) {
    char path[160];
    snprintf(path, sizeof(path), "/v1/forecast?latitude=%.4f&longitude=%.4f&current=weather_code", lat, lon);
    const char *buf = http_get(WEATHER_HOST, path, why);
    if (!buf) return -1;
    const char *cur = strstr(buf, "\"current\":{");
    const char *wc = cur ? strstr(cur, "\"weather_code\":") : NULL;
    if (!wc) {
        *why = "no weather_code in the answer";
        return -1;
    }
    char *end;
    long code = strtol(wc + 15, &end, 10);
    if (end == wc + 15 || code < 0 || code > 99) {
        *why = "unreadable weather_code";
        return -1;
    }
    return (int)code;
}

/* ---------- game memory ---------- */

static uint8_t procs[1 << 20];

static int find_game(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t size = sizeof(procs);
    if (sysctl(mib, 4, procs, &size, NULL, 0) != 0 || size > sizeof(procs)) return 0;
    int found = 0;
    for (size_t at = 0; at + KP_COMM + 16 <= size;) {
        int32_t length, pid;
        memcpy(&length, procs + at, 4);
        memcpy(&pid, procs + at + KP_PID, 4);
        if (length < KP_COMM + 16 || at + (size_t)length > size) break;
        if (strncmp((const char *)procs + at + KP_COMM, "eboot.bin", 16) == 0) found = pid;
        at += (size_t)length;
    }
    return found;
}

static int rd(int pid, uint64_t addr, void *buf, size_t len) {
    return mdbg_copyout(pid, (intptr_t)addr, buf, len) == 0;
}

/* The system refuses mdbg writes into the game (EPERM) even with the debugger's rights, so writes go
 * through ps5debug on this console (port 744) when it is running, as the PC tools do. */
#define DBG_PORT 744
#define DBG_MAGIC 0xFFAABBCCu
#define DBG_OK 0x80000000u
#define DBG_PROC_WRITE 0xBDAA0003u

static int wr_fails, wr_oks, wr_errno, mdbg_refused, dbg_fd = -1;

static int dbg_all(int fd, void *buf, size_t len, int out) {
    uint8_t *p = buf;
    while (len) {
        ssize_t r = out ? send(fd, p, len, 0) : recv(fd, p, len, 0);
        if (r <= 0) return 0;
        p += r;
        len -= (size_t)r;
    }
    return 1;
}

static int dbg_status(void) {
    uint32_t st = 0;
    return dbg_all(dbg_fd, &st, 4, 0) && st == DBG_OK;
}

static void dbg_close(void) {
    if (dbg_fd >= 0) close(dbg_fd);
    dbg_fd = -1;
}

static int dbg_write(int pid, uint64_t addr, const void *buf, size_t len) {
    if (dbg_fd < 0) {
        struct sockaddr_in a;
        struct timeval tv = {5, 0};
        memset(&a, 0, sizeof(a));
        a.sin_family = AF_INET;
        a.sin_port = htons(DBG_PORT);
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        if ((dbg_fd = socket(AF_INET, SOCK_STREAM, 0)) < 0) return 0;
        setsockopt(dbg_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
        setsockopt(dbg_fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
        if (connect(dbg_fd, (struct sockaddr *)&a, sizeof(a)) != 0) {
            dbg_close();
            return 0;
        }
    }
    uint8_t pkt[12 + 16];
    uint32_t head[3] = {DBG_MAGIC, DBG_PROC_WRITE, 16}, p32 = (uint32_t)pid, l32 = (uint32_t)len;
    memcpy(pkt, head, 12);
    memcpy(pkt + 12, &p32, 4);
    memcpy(pkt + 16, &addr, 8);
    memcpy(pkt + 24, &l32, 4);
    if (!dbg_all(dbg_fd, pkt, sizeof(pkt), 1) || !dbg_status() || !dbg_all(dbg_fd, (void *)buf, len, 1) ||
        !dbg_status()) {
        dbg_close();
        return 0;
    }
    return 1;
}

static int wr(int pid, uint64_t addr, const void *buf, size_t len) {
    if (!mdbg_refused) {
        if (mdbg_copyin(pid, buf, (intptr_t)addr, len) == 0) {
            wr_oks++;
            return 1;
        }
        if (errno == EPERM) mdbg_refused = 1;
    }
    if (mdbg_refused && dbg_write(pid, addr, buf, len)) {
        wr_oks++;
        return 1;
    }
    wr_fails++;
    wr_errno = errno;
    return 0;
}

/* Says once per game process when writes are refused, so a silent "0 fields" cannot happen again */
static void report_wr_fails(void) {
    static int said;
    if (wr_fails && !said) {
        log_line("writing to the game failed %d times (errno %d)%s", wr_fails, wr_errno,
                 mdbg_refused ? ": writes need ps5debug-NG running" : "");
        said = 1;
    }
    if (!wr_fails && wr_oks && said) {
        log_line("writing to the game works again");
        said = 0;
    }
    wr_fails = wr_oks = 0;
}

static int valid_ptr(uint64_t p) {
    return p >= 0x100000ULL && p < 0x8000000000ULL;
}

/* The base type (by index) whose preset rains like this kind, or -1 */
static int rainy_base(uint32_t kind) {
    switch (kind) {
    case 0x54a69840u: return B_RAIN;         /* rain */
    case 0x7d710bf6u: return B_THUNDERSTORM; /* heavy rain */
    case 0xe72679d5u: return B_SHOWER;       /* shower */
    case 0x995c7f44u: return B_DRIZZLE;      /* drizzle */
    case 0x7c1c4a13u: return B_THUNDERSTORM; /* thunderstorm */
    case 0x6515d1fau: return B_HURRICANE;    /* tropical storm */
    case 0xb677829fu: return B_THUNDERSTORM; /* thunder */
    case 0x606dfa69u: return B_THUNDERSTORM; /* thunder and lightning */
    default: return -1;
    }
}

static int is_thunder(uint32_t kind) {
    return kind == 0xb677829fu || kind == 0x606dfa69u;
}

static float rain_of(int pid, uint64_t preset) {
    float r = 0;
    if (!valid_ptr(preset) || !rd(pid, preset + PRESET_RAIN, &r, 4)) return -1;
    return r;
}

static uint8_t table[MAX_TYPES * TYPE_SIZE];
static uint32_t tab_n;
static uint64_t tab_t;

/* Read the type table. Returns 0 when it is not ready or not the layout we know. */
static int load_table(int pid) {
    uint32_t n = 0;
    uint64_t t = 0;
    if (!rd(pid, TYPES_COUNT, &n, 4) || !rd(pid, TYPES_PTR, &t, 8)) return 0;
    if (n <= FIRST_REGIONAL || n > MAX_TYPES || !valid_ptr(t)) return 0;
    if (!rd(pid, t, table, (size_t)n * TYPE_SIZE)) return 0;
    tab_n = n;
    tab_t = t;
    return 1;
}

static uint64_t rec_preset(const uint8_t *tbl, uint32_t i) {
    uint64_t p;
    memcpy(&p, tbl + i * TYPE_SIZE + TYPE_PRESET, 8);
    return p;
}

static uint32_t rec_particles(const uint8_t *tbl, uint32_t i) {
    uint32_t p;
    memcpy(&p, tbl + i * TYPE_SIZE + TYPE_PARTICLES, 4);
    return p;
}

static uint32_t rec_atmos(const uint8_t *tbl, uint32_t i) {
    uint32_t a;
    memcpy(&a, tbl + i * TYPE_SIZE + TYPE_ATMOS, 4);
    return a;
}

/* Write one u32 or u64 field of record i, in the game and in our copy. Returns 1 when written. */
static int set_field(int pid, uint32_t i, int off, const void *val, size_t len) {
    uint8_t *rec = table + i * TYPE_SIZE + off;
    if (memcmp(rec, val, len) == 0) return 0;
    if (!wr(pid, tab_t + (uint64_t)i * TYPE_SIZE + (uint64_t)off, val, len)) return 0;
    memcpy(rec, val, len);
    return 1;
}

typedef struct {
    int32_t prev, next; /* the types shown: the game blends from prev to next */
    float interp;       /* how far: 1 = only next is shown (prev stays set) */
    int32_t target;     /* type of a timed change, -1 = none */
    int32_t forced;     /* type held by a script (or by us), -1 = the game's own cycle */
} wx_t;

static int wx_read(int pid, wx_t *w) {
    uint8_t b[WX_LEN];
    if (!rd(pid, WX_STATE, b, sizeof(b))) return 0;
    memcpy(&w->prev, b, 4);
    memcpy(&w->next, b + 4, 4);
    memcpy(&w->interp, b + 8, 4);
    memcpy(&w->target, b + (WX_TARGET - WX_STATE), 4);
    memcpy(&w->forced, b + (WX_FORCED - WX_STATE), 4);
    return 1;
}

/* A regional type index, or -1 */
static int regional(int32_t v) {
    return v >= FIRST_REGIONAL && (uint32_t)v < tab_n ? v : -1;
}

/* All rainy base presets rain: the layout is the one we know */
static int bases_ok(int pid) {
    static const int bases[5] = {B_DRIZZLE, B_RAIN, B_THUNDERSTORM, B_HURRICANE, B_SHOWER};
    for (int b = 0; b < 5; b++)
        if (rain_of(pid, rec_preset(table, (uint32_t)bases[b])) <= 0) return 0;
    return 1;
}

/* Types shown now (-1 for none): they are left alone, so the sky never jumps */
static int skips[3] = {-1, -1, -1};

static int skipped(uint32_t i) {
    return (int)i == skips[0] || (int)i == skips[1] || (int)i == skips[2];
}

/* Rain fix pass over the loaded table (kept in step with what is written), except the types shown,
 * which a later pass gets.
 * Returns the number of fields changed. */
static int repair(int pid) {
    int changed = 0;
    for (uint32_t i = FIRST_REGIONAL; i < tab_n; i++) {
        if (skipped(i)) continue;
        uint8_t *rec = table + i * TYPE_SIZE;
        uint64_t kind_ptr, preset = rec_preset(table, i);
        uint32_t kind = 0, particles = rec_particles(table, i), atmos = rec_atmos(table, i);
        memcpy(&kind_ptr, rec + TYPE_KIND, 8);
        if (!valid_ptr(kind_ptr) || !rd(pid, kind_ptr, &kind, 4)) continue;
        int base = rainy_base(kind);
        if (base < 0) continue;
        if (rain_of(pid, preset) == 0) {
            uint64_t bp = rec_preset(table, (uint32_t)base);
            changed += set_field(pid, i, TYPE_PRESET, &bp, 8);
        }
        if (is_thunder(kind) && particles == NO_PARTICLES) {
            uint32_t storm = STORM_PARTICLES;
            changed += set_field(pid, i, TYPE_PARTICLES, &storm, 4);
        }
        /* A clear sky modifier keeps the sun out over the rain; the rainy base types have none */
        if (atmos == ATMOS_CLEAR || atmos == ATMOS_HIPR) {
            uint32_t none = rec_atmos(table, (uint32_t)base);
            changed += set_field(pid, i, TYPE_ATMOS, &none, 4);
        }
    }
    return changed;
}

static int rainy_look(const target_t *tg) {
    return tg->base == B_DRIZZLE || tg->base == B_SHOWER || tg->base == B_RAIN || tg->base == B_THUNDERSTORM ||
           tg->base == B_HURRICANE;
}

/* ---------- original types while real weather is shown ---------- */

#define SNAP_MAGIC 0x32534752u /* "RGS2" */

static struct {
    int valid, pid;
    uint32_t n;
    uint64_t t;
    uint64_t preset[MAX_TYPES];
    uint32_t particles[MAX_TYPES];
    uint32_t atmos[MAX_TYPES];
} snap;

static void snap_take(int pid) {
    snap.valid = 1;
    snap.pid = pid;
    snap.n = tab_n;
    snap.t = tab_t;
    for (uint32_t i = 0; i < tab_n; i++) {
        snap.preset[i] = rec_preset(table, i);
        snap.particles[i] = rec_particles(table, i);
        snap.atmos[i] = rec_atmos(table, i);
    }
}

static void snap_save(void) {
    FILE *f = fopen(SNAP_PATH, "wb");
    if (!f) return;
    uint32_t magic = SNAP_MAGIC;
    fwrite(&magic, 4, 1, f);
    fwrite(&snap.pid, 4, 1, f);
    fwrite(&snap.n, 4, 1, f);
    fwrite(&snap.t, 8, 1, f);
    fwrite(snap.preset, 8, snap.n, f);
    fwrite(snap.particles, 4, snap.n, f);
    fwrite(snap.atmos, 4, snap.n, f);
    fclose(f);
}

/* A copy saved by an earlier run for this same game process and table */
static int snap_load(int pid) {
    FILE *f = fopen(SNAP_PATH, "rb");
    if (!f) return 0;
    uint32_t magic = 0, n = 0;
    int p = 0;
    uint64_t t = 0;
    int ok = fread(&magic, 4, 1, f) == 1 && fread(&p, 4, 1, f) == 1 && fread(&n, 4, 1, f) == 1 &&
             fread(&t, 8, 1, f) == 1 && magic == SNAP_MAGIC && p == pid && n == tab_n && t == tab_t &&
             fread(snap.preset, 8, n, f) == n && fread(snap.particles, 4, n, f) == n &&
             fread(snap.atmos, 4, n, f) == n;
    fclose(f);
    if (ok) {
        snap.valid = 1;
        snap.pid = pid;
        snap.n = n;
        snap.t = t;
    } else {
        snap.valid = 0;
        unlink(SNAP_PATH); /* from another game process or table: the game threw those types away */
    }
    return ok;
}

/* The look type i should have: the target look, or the game's own when tg is NULL.
 * A rainy look takes the clear sky modifiers off; any other look keeps each type's own. */
typedef struct {
    uint64_t preset;
    uint32_t particles, atmos;
} look_t;

static look_t wanted(uint32_t i, const target_t *tg) {
    look_t l;
    if (!tg) {
        l.preset = snap.preset[i];
        l.particles = snap.particles[i];
        l.atmos = snap.atmos[i];
        return l;
    }
    l.preset = rec_preset(table, (uint32_t)tg->base);
    l.particles = tg->particles;
    l.atmos = rainy_look(tg) ? rec_atmos(table, (uint32_t)tg->base) : snap.atmos[i];
    return l;
}

static look_t look_of(uint32_t i) {
    look_t l = {rec_preset(table, i), rec_particles(table, i), rec_atmos(table, i)};
    return l;
}

static int same_look(look_t a, look_t b) {
    return a.preset == b.preset && a.particles == b.particles && a.atmos == b.atmos;
}

static int give_look(int pid, uint32_t i, look_t l) {
    return set_field(pid, i, TYPE_PRESET, &l.preset, 8) + set_field(pid, i, TYPE_PARTICLES, &l.particles, 4) +
           set_field(pid, i, TYPE_ATMOS, &l.atmos, 4);
}

/* Give every regional type its look (the target, or the game's own when tg is NULL), except the
 * types shown. Returns the number of fields written; *left gets the number of types still waiting. */
static int apply(int pid, const target_t *tg, int *left) {
    int changed = 0;
    *left = 0;
    for (uint32_t i = FIRST_REGIONAL; i < tab_n; i++) {
        look_t l = wanted(i, tg);
        if (same_look(look_of(i), l)) continue;
        if (skipped(i)) {
            (*left)++;
            continue;
        }
        changed += give_look(pid, i, l);
    }
    return changed;
}

/* ---------- smooth change of the weather on screen ----------
 * Writing a new look into the type the game shows would make the sky jump. Instead, a helper type
 * that is not shown gets the new look, and the game's own timed change (the one missions use)
 * blends the screen into it and then holds it. From then on the old type is not shown any more: it
 * gets the new look too, and the hold goes back to what it was (the game's cycle, or the type a
 * mission holds), which now looks just like the helper. Nothing jumps. */
static struct {
    int on;
    int prev, next;    /* the types shown when it started (prev -1 when only next was shown) */
    int32_t wprev, wnext; /* the game's prev and next then, as they were */
    uint32_t helper;
    int32_t forced;    /* the hold before the change */
    time_t since;
    int secs;
} sw;

/* Blend the screen into next's wanted look. prev is shown too when prev_shown is set. */
static int switch_start(int pid, const wx_t *w, int prev_shown, const target_t *tg, int secs) {
    uint32_t x = (uint32_t)w->next, h = 0;
    uint64_t kind = 0;
    memcpy(&kind, table + x * TYPE_SIZE + TYPE_KIND, 8);
    /* A helper of the same kind, so the game's idea of the weather (rain or not) stays the same */
    for (uint32_t i = FIRST_REGIONAL; i < tab_n && !h; i++)
        if (i != x && (int32_t)i != w->prev && memcmp(table + i * TYPE_SIZE + TYPE_KIND, &kind, 8) == 0) h = i;
    for (uint32_t i = FIRST_REGIONAL; i < tab_n && !h; i++)
        if (i != x && (int32_t)i != w->prev) h = i;
    if (!h) return 0;
    look_t l = wanted(x, tg);
    give_look(pid, h, l);
    if (!same_look(look_of(h), l)) return 0;
    float timer[3] = {secs * 1000.0f, secs * 1000.0f, 0.0f};
    uint8_t persist = 1;
    int32_t target = (int32_t)h;
    if (!wr(pid, WX_TIMER, timer, sizeof(timer)) || !wr(pid, WX_PERSIST, &persist, 1) || !wr(pid, WX_TARGET, &target, 4))
        return 0;
    sw.on = 1;
    sw.next = (int)x;
    sw.prev = prev_shown ? regional(w->prev) : -1;
    sw.wprev = w->prev;
    sw.wnext = w->next;
    sw.helper = h;
    sw.forced = w->forced;
    sw.since = time(NULL);
    sw.secs = secs;
    return 1;
}

/* Returns 1 when the change just ended */
static int switch_step(int pid, const wx_t *w) {
    int32_t h = (int32_t)sw.helper;
    if (w->target == h) {
        /* Still blending (it stops while the game is paused) */
        if (time(NULL) - sw.since > sw.secs + 600) sw.on = 0;
        return 0;
    }
    sw.on = 0;
    if (w->target != -1 || w->forced != h || w->prev != h || w->next != h) return 0; /* a mission took over */
    /* The types shown before now look like the helper, so going back to them shows nothing */
    look_t l = look_of(sw.helper);
    give_look(pid, (uint32_t)sw.next, l);
    if (sw.prev >= 0) give_look(pid, (uint32_t)sw.prev, l);
    if (sw.forced >= 0) {
        int32_t two[2] = {sw.wprev, sw.wnext};
        wr(pid, WX_PREV, two, sizeof(two));
    }
    wr(pid, WX_FORCED, &sw.forced, 4);
    return 1;
}

/* ---------- main loop ---------- */

int main(void) {
    int one = 1, s = socket(AF_INET, SOCK_STREAM, 0);
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(SINGLE_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof(a)) != 0 || listen(s, 1) != 0) {
        log_line("another copy is already running, exiting");
        return 0;
    }
    log_line("GTA VI Dynamic Weather v" VERSION " started");
    signal(SIGPIPE, SIG_IGN); /* a closed ps5debug socket must not end the payload */
    /* Writing to another process with mdbg needs the debugger's authid (as ps5debug does) */
    uint64_t own = kernel_get_ucred_authid(getpid());
    static const uint8_t all_caps[16] = {0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff,
                                         0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff};
    if (kernel_set_ucred_authid(getpid(), 0x4800000000010003ULL) != 0 ||
        kernel_set_ucred_caps(getpid(), (uint8_t *)all_caps) != 0)
        log_line("could not take the debugger rights (authid was 0x%016llx)", (unsigned long long)own);

    int last_pid = 0, warned = 0, painted = 0, was_mode = -1;
    int first_pass = 1; /* the game may already be running: then it is not fresh */
    /* fresh: the game just started or a save loaded, so the first change can be instant (nobody is
     * looking at the sky); restoring: going back to the game's own weather */
    int fresh = 0, restoring = 0;
    time_t sw_retry = 0; /* no new blend before this time after one failed to start */
    int code = -1, fail_streak = 0;
    time_t next_fetch = 0, last_good = 0;
    /* The place: a looked up city, or the coordinates from the file */
    char geo_for[sizeof(((config_t *)0)->city) + 4] = "", geo_label[300] = "";
    int geo_ok = 0, place_warned = 0;
    double geo_lat = 0, geo_lon = 0, used_lat = 999, used_lon = 999;
    time_t next_geo = 0;
    target_t shown = {-1, 0, ""};

    for (;;) {
        config_t cfg;
        read_config(&cfg);
        time_t now = mono();
        int mode_key = cfg.mode * 10000 + (cfg.mode == MODE_FIXED ? cfg.fixed_code : 0) + (cfg.unknown[0] ? 999 : 0);
        if (mode_key != was_mode) {
            if (cfg.unknown[0])
                log_line("weather: \"%s\" is not a weather this knows, showing the game's own", cfg.unknown);
            else if (cfg.mode == MODE_REAL)
                log_line("weather: real (every %d min)", cfg.refresh_min);
            else if (cfg.mode == MODE_FIXED)
                log_line("weather: always %s", target_for(cfg.fixed_code).name);
            else
                log_line("weather: the game's own");
            was_mode = mode_key;
            next_fetch = 0;
        }
        int real = cfg.mode == MODE_REAL;

        /* Where to ask for: the city (looked up once per name) or the coordinates */
        int have_place = 0;
        double lat = 0, lon = 0;
        if (real && cfg.city[0]) {
            char key[sizeof(geo_for)];
            snprintf(key, sizeof(key), "%s|%s", cfg.city, cfg.country);
            if (strcmp(key, geo_for) != 0) {
                snprintf(geo_for, sizeof(geo_for), "%s", key);
                geo_ok = 0;
                next_geo = 0;
            }
            if (!geo_ok && now >= next_geo) {
                const char *why = "";
                if (find_city(cfg.city, cfg.country, &geo_lat, &geo_lon, geo_label, sizeof(geo_label), &why)) {
                    geo_ok = 1;
                    log_line("city: %s (%.4f, %.4f)", geo_label, geo_lat, geo_lon);
                } else {
                    int not_found = strcmp(why, "no such city") == 0;
                    log_line("city \"%s\"%s%s: %s, trying again in %d min", cfg.city, cfg.country[0] ? " in " : "",
                             cfg.country, why, not_found ? 60 : 2);
                    next_geo = now + (not_found ? 3600 : 120);
                }
            }
            if (geo_ok) {
                have_place = 1;
                lat = geo_lat;
                lon = geo_lon;
            }
            place_warned = 0;
        } else if (real && cfg.has_coords) {
            have_place = 1;
            lat = cfg.lat;
            lon = cfg.lon;
            place_warned = 0;
        } else if (real && !place_warned) {
            log_line("weather = real needs a city or a latitude and longitude in " CONFIG_PATH);
            place_warned = 1;
        }
        if (have_place && (lat != used_lat || lon != used_lon)) {
            if (!cfg.city[0]) log_line("place: %.4f, %.4f", lat, lon);
            used_lat = lat;
            used_lon = lon;
            next_fetch = 0;
            code = -1;
        }

        /* Ask for the weather when it is due, even with the game closed, so it is ready */
        if (real && have_place && now >= next_fetch) {
            const char *why = "";
            int c = fetch_weather(lat, lon, &why);
            if (c >= 0) {
                if (c != code || fail_streak) log_line("real weather: code %d (%s)", c, target_for(c).name);
                code = c;
                fail_streak = 0;
                last_good = now;
                next_fetch = now + cfg.refresh_min * 60;
            } else {
                if (!fail_streak) log_line("real weather: %s, trying again in 2 min", why);
                fail_streak++;
                next_fetch = now + 120;
            }
        }
        /* Old news after two hours without an answer: the game's own weather again */
        int have_weather = have_place && code >= 0 && last_good && now - last_good < 2 * 3600;
        target_t want = (target_t){-1, 0, ""};
        if (cfg.mode == MODE_FIXED) want = target_for(cfg.fixed_code);
        else if (real && have_weather) want = target_for(code);

        int pid = find_game();
        if (pid != last_pid) {
            last_pid = pid;
            warned = 0;
            painted = 0;
            restoring = 0;
            sw.on = 0;
            fresh = !first_pass; /* a game that starts now is still loading */
            snap.valid = 0;
            shown.base = -1;
            if (pid) log_line("game process %d", pid);
        }
        if (pid) {
            uint8_t ccode[sizeof(CODE_CHECK)];
            if (rd(pid, CODE_CHECK_AT, ccode, sizeof(ccode))) {
                if (memcmp(ccode, CODE_CHECK, sizeof(ccode)) != 0) {
                    if (!warned) log_line("not GTA VI 01.002.002 (code differs), doing nothing");
                    warned = 1;
                } else if (load_table(pid) && bases_ok(pid)) {
                    /* A new table (save load) starts with the game's own values */
                    if (snap.valid && (snap.n != tab_n || snap.t != tab_t)) {
                        snap.valid = 0;
                        painted = 0;
                        restoring = 0;
                        sw.on = 0;
                        fresh = 1; /* a save load: nobody is watching the sky */
                        shown.base = -1;
                    }
                    /* Restarted while real weather was shown: take the originals back from the file */
                    if (!snap.valid && !painted && snap_load(pid)) {
                        painted = 1;
                        log_line("found the saved original weather types");
                    }

                    /* The types on screen are left alone; they change through the game's own blend */
                    wx_t w;
                    int have_wx = !fresh && wx_read(pid, &w);
                    int left = 0, prev_shown = 0;
                    /* A blend that just ended: the game picks its own types again on its next frame */
                    int just_done = have_wx && sw.on && switch_step(pid, &w);
                    if (just_done) log_line("the weather on screen finished blending");
                    skips[0] = skips[1] = skips[2] = -1;
                    if (have_wx && (sw.on || just_done)) {
                        /* Blending, or just done: until the game's next frame the helper is still shown,
                         * and then the types from before (with the helper's look) */
                        skips[0] = sw.prev;
                        skips[1] = sw.next;
                        skips[2] = (int)sw.helper;
                    } else if (have_wx) {
                        /* next is always shown; prev only until the game's blend is done */
                        prev_shown = w.interp < 1.0f && w.prev != w.next && regional(w.prev) >= 0;
                        skips[0] = prev_shown ? regional(w.prev) : -1;
                        skips[1] = regional(w.next);
                    }
                    const char *later = "; the weather on screen blends in";

                    const target_t *look = NULL;
                    if (want.base >= 0) {
                        if (!painted) {
                            int changed = repair(pid);
                            if (changed > 0) log_line("%d weather fields mended: rainy types rain under a rainy sky", changed);
                            snap_take(pid);
                            snap_save();
                            painted = 1;
                        }
                        restoring = 0;
                        look = &want;
                        int changed = apply(pid, look, &left);
                        if (want.base != shown.base || want.particles != shown.particles) {
                            log_line("showing %s%s (%d fields%s)", real ? "real weather: " : "", want.name, changed,
                                     left ? later : "");
                            shown = want;
                        }
                    } else if (painted) {
                        int changed = apply(pid, NULL, &left);
                        if (!restoring) {
                            log_line("game weather back (%d fields%s)", changed, left ? later : "");
                            restoring = 1;
                        }
                        if (!left) {
                            painted = 0;
                            restoring = 0;
                            snap.valid = 0;
                            shown.base = -1;
                            unlink(SNAP_PATH);
                        }
                    } else {
                        int changed = repair(pid);
                        if (changed > 0) log_line("%d weather fields mended: rainy types rain under a rainy sky", changed);
                    }

                    /* The weather on screen has an old look: blend it in, unless a mission runs a timed
                     * change of its own */
                    if (left && have_wx && !sw.on && !just_done && w.target == -1 && regional(w.next) >= 0 &&
                        (painted || restoring) &&
                        !same_look(look_of((uint32_t)w.next), wanted((uint32_t)w.next, look)) && now >= sw_retry) {
                        if (switch_start(pid, &w, prev_shown, look, cfg.blend_sec)) {
                            log_line("the weather on screen blends in over %d s", cfg.blend_sec);
                        } else {
                            log_line("could not start the blend of the weather on screen, trying again in a minute");
                            sw_retry = now + 60;
                        }
                    }
                    fresh = 0;
                }
            }
        }
        first_pass = 0;
        report_wr_fails();
        sleep(pid ? 5 : 10);
    }
}
