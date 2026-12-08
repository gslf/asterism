// Times, sizes and counts for people.
#include "fmt.h"

int fmt_tz;

static const char *MONTHS[] = {"Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec"};
static const char *DAYS[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};

typedef struct { long long day; int year, month, mday, wday, hour, min; } civil;

// local calendar fields of t (days since 1970 to a date: Howard Hinnant's days_from_civil, inverted)
static civil local(double t) {
    long long s = (long long)t + (long long)fmt_tz * 60;
    long long z = (s >= 0 ? s : s - 86399) / 86400;
    civil c = {.day = z};
    long long sec = s - z * 86400;
    c.hour = (int)(sec / 3600);
    c.min = (int)(sec % 3600 / 60);
    c.wday = (int)((z % 7 + 11) % 7);   // 1970-01-01 was a Thursday
    z += 719468;
    long long era = (z >= 0 ? z : z - 146096) / 146097;
    long long doe = z - era * 146097, yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    long long doy = doe - (365 * yoe + yoe / 4 - yoe / 100), mp = (5 * doy + 2) / 153;
    c.mday = (int)(doy - (153 * mp + 2) / 5 + 1);
    c.month = (int)(mp < 10 ? mp + 3 : mp - 9);
    c.year = (int)(yoe + era * 400 + (c.month <= 2));
    return c;
}

void fmt_ago(buf *b, double t, double now) {
    double d = now - t;
    civil a = local(t), n = local(now);
    if (t <= 0) buf_s(b, "never");
    else if (d < 60) buf_s(b, "just now");
    else if (d < 3600) buf_f(b, "%d min ago", (int)(d / 60));
    else if (a.day == n.day) buf_f(b, "%d h ago", (int)(d / 3600));
    else if (a.day == n.day - 1) buf_s(b, "yesterday");
    else if (n.day - a.day < 7) buf_f(b, "%lld days ago", n.day - a.day);
    else if (a.year == n.year) buf_f(b, "%d %s", a.mday, MONTHS[a.month - 1]);
    else buf_f(b, "%d %s %d", a.mday, MONTHS[a.month - 1], a.year);
}

void fmt_when(buf *b, double t, double now) {
    double d = t - now;
    civil a = local(t), n = local(now);
    if (t <= 0) buf_s(b, "not planned");
    else if (d < 60) buf_s(b, "now");
    else if (d < 3600) buf_f(b, "in %d min", (int)(d / 60 + 0.5));
    else if (a.day == n.day) buf_f(b, "today %02d:%02d", a.hour, a.min);
    else if (a.day == n.day + 1) buf_f(b, "tomorrow %02d:%02d", a.hour, a.min);
    else if (a.day - n.day < 7) buf_f(b, "%s %02d:%02d", DAYS[a.wday], a.hour, a.min);
    else buf_f(b, "%d %s %02d:%02d", a.mday, MONTHS[a.month - 1], a.hour, a.min);
}

void fmt_size(buf *b, double v) {
    if (v < 1024) buf_f(b, "%d B", (int)v);
    else if (v < 1024 * 1024) buf_f(b, "%.1f KB", v / 1024);
    else if (v < 1024.0 * 1024 * 1024) buf_f(b, "%.1f MB", v / (1024 * 1024));
    else buf_f(b, "%.1f GB", v / (1024.0 * 1024 * 1024));
}

void fmt_secs(buf *b, double s, bool tenths) {
    if (s < 0) s = 0;
    if (tenths && s < 59.95) buf_f(b, "%.1f s", s);
    else if (s < 60) buf_f(b, "%d s", (int)s);
    else if (s < 3600) {
        const int t = (int)(s + 0.5);
        if (t % 60) buf_f(b, "%d min %d s", t / 60, t % 60);
        else buf_f(b, "%d min", t / 60);
    } else {
        const int m = (int)(s / 60 + 0.5);
        buf_f(b, "%d h %d min", m / 60, m % 60);
    }
}

void fmt_count(buf *b, long long v) {
    if (v < 0) { buf_s(b, "-"); v = -v; }
    if (v >= 1000) { fmt_count(b, v / 1000); buf_f(b, ",%03lld", v % 1000); }
    else buf_f(b, "%lld", v);
}
