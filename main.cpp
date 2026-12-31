#include <mod/amlmod.h>
#include <mod/logger.h>

#include <jni.h>
#include <android/bitmap.h>
#include <dlfcn.h>
#include <unistd.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <time.h>
#include <string.h>
#include <stdio.h>
#include <math.h>
#include <algorithm>
#include <string>
#include <vector>
#include <unordered_map>

#include "logo_data.h"

MYMOD(net.gta3.persian, GTA3 Persian, 1.0, user)
NEEDGAME(com.rockstar.gta3)

using std::string;
using std::u16string;

static const float TEXT_SIZE = 17.0f;   // اندازه فونت = TEXT_SIZE × مقیاس عمودی بازی
static float userScale = 1.0f;          // از فایل persian_size.txt خونده میشه
static const uint32_t BOX_ALPHA = 160;  // تیرگی کادر زیرنویس

struct CRect { float v[4]; };
struct RGB { uint8_t r, g, b; };

// ---------- توابع بازی ----------
static void  (*PrintString)(float, float, char16_t*);
static void  (*GetTextRect)(CRect*, float, float, char16_t*);
static int   (*GetNumberLines)(float, float, char16_t*);
static void  (*SpriteDraw)(void*, const CRect*, const uint32_t*);
static void  (*DrawRect)(const CRect*, const uint32_t*);
static void* (*RasterCreate)(int, int, int, int);
static uint8_t* (*RasterLock)(void*, uint8_t, int);
static void* (*RasterUnlock)(void*);
static void* (*TextureCreate)(void*);
static int   (*TextureDestroy)(void*);
static int   (*RenderStateSet)(int, void*);
static uint8_t* rsGlobal;
static void* (*FindPlayerPed)();

// ---------- وضعیت فونت ----------
// CFont::Details بازی؛ مستقیم خونده میشه، پس لازم نیست تابع‌های Set رو هوک کنیم
struct FontDetails {
    uint32_t color;            // 0x00
    float scaleX, scaleY;      // 0x04
    float slant, slantX, slantY;
    uint8_t justify, centre, right, background, bgOnlyText, prop, pad0[2]; // 0x18
    float alphaFade;           // 0x20
    uint32_t bgColor;          // 0x24
    float wrapX, centreSize, rightWrap; // 0x28
    int16_t style, pad1;       // 0x34
    int32_t bank;              // 0x38
    int16_t shadow;            // 0x3c
    uint8_t drop[4];           // 0x3e
};
static_assert(offsetof(FontDetails, justify) == 0x18, "layout");
static_assert(offsetof(FontDetails, wrapX) == 0x28, "layout");
static_assert(offsetof(FontDetails, style) == 0x34, "layout");
static_assert(offsetof(FontDetails, drop) == 0x3e, "layout");
static FontDetails* font;

static int screenW() { return rsGlobal ? *(int*)(rsGlobal + 0x10) : 0; }
static int screenH() { return rsGlobal ? *(int*)(rsGlobal + 0x14) : 0; }

// اندازه آیکون دکمه، همون فرمول خود بازی
static float iconSize() { return font->style == 2 ? font->scaleY * 18.0f : font->scaleX * 40.0f; }

static string dataDir;

// ---------- متن ----------
static std::unordered_map<u16string, u16string> TR;
struct Template { std::vector<u16string> lit; std::vector<char> kind; u16string fa; };
static std::vector<Template> templates;

static u16string utf8to16(const uint8_t* s, size_t len) {
    u16string out;
    for (size_t i = 0; i < len;) {
        uint32_t a = s[i++];
        int n = a >= 0xf0 ? 3 : a >= 0xe0 ? 2 : a >= 0xc2 ? 1 : 0;
        uint32_t cp = n ? (a & (0x3f >> n)) : a;
        int k = 0;
        while (k < n && i + k < len && (s[i + k] & 0xc0) == 0x80) cp = (cp << 6) | (s[i + k++] & 0x3f);
        if (k == n) i += n; else cp = a;
        if (cp >= 0x10000) {
            cp -= 0x10000;
            out += (char16_t)(0xd800 + (cp >> 10));
            out += (char16_t)(0xdc00 + (cp & 0x3ff));
        } else out += (char16_t)cp;
    }
    return out;
}

static string narrow(const u16string& s) { // فقط برای لاگ
    string o;
    for (char16_t c : s) {
        if (c < 0x80) o += (char)c;
        else if (c < 0x800) { o += (char)(0xc0 | (c >> 6)); o += (char)(0x80 | (c & 63)); }
        else { o += (char)(0xe0 | (c >> 12)); o += (char)(0x80 | ((c >> 6) & 63)); o += (char)(0x80 | (c & 63)); }
    }
    return o;
}

static bool isSpace(char16_t c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == 0xa0; }

// تگ‌های ~x~ رو برمی‌داره و فاصله‌ها رو یکی می‌کنه
static u16string stripTokens(const u16string& s) {
    u16string o;
    bool space = false;
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] == '~') {
            size_t e = s.find(u'~', i + 1);
            if (e != u16string::npos) { i = e; continue; }
        }
        if (isSpace(s[i])) { space = !o.empty(); continue; }
        if (space) { o += u' '; space = false; }
        o += s[i];
    }
    return o;
}

static bool readFile(const string& path, std::vector<uint8_t>& out) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return false;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    out.resize(n > 0 ? n : 0);
    bool ok = n > 0 && fread(out.data(), 1, n, f) == (size_t)n;
    fclose(f);
    return ok;
}

// ---------- GXT ----------
typedef std::unordered_map<string, u16string> Gxt;

static bool readGxt(const string& path, Gxt& out) {
    std::vector<uint8_t> d;
    if (!readFile(path, d) || d.size() < 16) return false;
    auto u16 = [&](size_t o) -> uint32_t { return o + 2 <= d.size() ? d[o] | (d[o + 1] << 8) : 0; };
    auto u32 = [&](size_t o) -> uint32_t { return u16(o) | (u16(o + 2) << 16); };
    if (memcmp(&d[0], "TKEY", 4)) return false;
    size_t keyBytes = u32(4);
    size_t tdat = 8 + keyBytes;
    if (tdat + 8 > d.size() || memcmp(&d[tdat], "TDAT", 4)) return false;
    size_t data = tdat + 8;
    for (size_t e = 8; e + 12 <= tdat; e += 12) {
        string name((const char*)&d[e + 4], strnlen((const char*)&d[e + 4], 8));
        u16string s;
        for (size_t o = data + u32(e); u16(o); o += 2) s += (char16_t)u16(o);
        out[name] = s;
    }
    return true;
}

static bool addTemplate(const u16string& en, const u16string& fa) {
    u16string marked = en;
    const char16_t* from[2] = { u"~1~", u"~a~" };
    for (int i = 0; i < 2; i++) {
        size_t p;
        while ((p = marked.find(from[i])) != u16string::npos)
            marked.replace(p, 3, u16string(1, (char16_t)(1 + i)));
    }
    u16string src = stripTokens(marked);
    Template t;
    t.fa = fa;
    u16string cur;
    size_t literal = 0;
    for (char16_t c : src) {
        if (c == 1 || c == 2) { t.lit.push_back(cur); t.kind.push_back((char)c); literal += cur.size(); cur.clear(); }
        else cur += c;
    }
    if (t.kind.empty()) return false;
    t.lit.push_back(cur);
    if (literal + cur.size() >= 3) templates.push_back(t);
    return true;
}

static bool matchAt(const Template& t, size_t i, const u16string& s, size_t pos, std::vector<u16string>& got) {
    if (i == t.kind.size()) return pos == s.size();
    const u16string& next = t.lit[i + 1];
    for (size_t end = pos + 1; end <= s.size(); end++) {
        if (t.kind[i] == 1) {
            char16_t c = s[end - 1];
            if (!((c >= '0' && c <= '9') || (c == '-' && end - 1 == pos))) break;
        }
        if (s.compare(end, next.size(), next) != 0) continue;
        got.push_back(s.substr(pos, end - pos));
        if (matchAt(t, i + 1, s, end + next.size(), got)) return true;
        got.pop_back();
    }
    return false;
}

static u16string matchTemplate(const u16string& src) {
    std::vector<u16string> got;
    for (const Template& t : templates) {
        got.clear();
        if (src.compare(0, t.lit[0].size(), t.lit[0]) != 0) continue;
        const u16string& tail = t.lit.back();
        if (src.size() < tail.size() || src.compare(src.size() - tail.size(), tail.size(), tail) != 0) continue;
        if (!matchAt(t, 0, src, t.lit[0].size(), got)) continue;
        u16string fa = t.fa;
        size_t p = 0, n = 0;
        while (p + 2 < fa.size() && n < got.size()) {
            if (fa[p] == '~' && (fa[p + 1] == '1' || fa[p + 1] == 'a') && fa[p + 2] == '~') {
                fa.replace(p, 3, got[n]);
                p += got[n++].size();
            } else p++;
        }
        return fa;
    }
    return u16string();
}

static void loadTexts() {
    Gxt en, fa;
    if ((readGxt(dataDir + "american.gxt", en) || readGxt(dataDir + "english.gxt", en)) && readGxt(dataDir + "persian.gxt", fa)) {
        for (auto& kv : en) {
            auto it = fa.find(kv.first);
            if (it == fa.end() || it->second.empty() || it->second == kv.second) continue;
            if (!addTemplate(kv.second, it->second)) {
                u16string src = stripTokens(kv.second);
                if (!src.empty()) TR[src] = it->second;
            }
        }
    } else logger->Error("cannot read american.gxt / persian.gxt in %s", dataDir.c_str());

    std::vector<uint8_t> d;
    if (readFile(dataDir + "persian.txt", d)) {
        u16string text = utf8to16(d.data(), d.size());
        size_t pos = 0;
        while (pos < text.size()) {
            size_t end = text.find(u'\n', pos);
            if (end == u16string::npos) end = text.size();
            u16string line = text.substr(pos, end - pos);
            pos = end + 1;
            if (!line.empty() && line[0] == 0xfeff) line.erase(0, 1);
            while (!line.empty() && isSpace(line.back())) line.pop_back();
            size_t cut = line.find(u'|');
            if (cut == u16string::npos || cut < 1 || line[0] == '#') continue;
            u16string src = stripTokens(line.substr(0, cut)), val = line.substr(cut + 1);
            if (!src.empty() && !val.empty()) TR[src] = val;
        }
    }
    logger->Info("texts: %d, templates: %d", (int)TR.size(), (int)templates.size());
}

struct Hit { bool ok; u16string fa; };
static std::unordered_map<u16string, Hit> lookupCache;

static const Hit* lookup(const char16_t* raw) {
    if (!raw || !*raw) return nullptr;
    u16string key(raw);
    auto it = lookupCache.find(key);
    if (it == lookupCache.end()) {
        u16string src = stripTokens(key);
        auto f = TR.find(src);
        Hit h;
        h.fa = f != TR.end() ? f->second : matchTemplate(src);
        h.ok = !h.fa.empty();
        if (lookupCache.size() > 500) lookupCache.clear();
        it = lookupCache.emplace(key, h).first;
    }
    return it->second.ok ? &it->second : nullptr;
}

// ---------- تگ‌ها ----------
struct Span { int start, end; RGB color; };
struct Widget { int start, end; u16string tag; };
struct Parsed { u16string text; std::vector<Span> spans; std::vector<Widget> widgets; };

// رنگ‌ها از CFont::ParseToken خود GTA III
static bool tagColor(char16_t c, RGB& out) {
    switch (c) {
        case 'b': out = {128, 167, 243}; return true;
        case 'g': out = {95, 160, 106}; return true;
        case 'h': out = {245, 245, 245}; return true;
        case 'l': out = {0, 0, 0}; return true;
        case 'p': out = {168, 110, 252}; return true;
        case 'r': out = {113, 43, 73}; return true;
        case 'w': out = {175, 175, 175}; return true;
        case 'y': out = {210, 196, 106}; return true;
    }
    return false;
}

// متن‌های داخل ~...~ رنگ یا خط جدیدن و ::...:: آیکون دکمه لمسی
static Parsed parseTags(const u16string& s, RGB base, int iconSpaces) {
    Parsed out;
    RGB cur = base;
    auto add = [&](const u16string& t) {
        if (t.empty()) return;
        out.spans.push_back({(int)out.text.size(), (int)(out.text.size() + t.size()), cur});
        out.text += t;
    };
    size_t i = 0, last = 0;
    while (i < s.size()) {
        if (s[i] == '~') {
            size_t e = s.find(u'~', i + 1);
            if (e == u16string::npos) break;
            add(s.substr(last, i - last));
            if (e - i == 2) {
                char16_t c = s[i + 1];
                if (c == 'n' || c == 'N') add(u"\n");
                else tagColor(c, cur);
            }
            i = last = e + 1;
        } else if (s.compare(i, 2, u"::") == 0) {
            size_t e = s.find(u"::", i + 2);
            if (e == u16string::npos) { i += 2; continue; }
            add(s.substr(last, i - last));
            int start = (int)out.text.size();
            add(u16string(iconSpaces, (char16_t)0xa0));
            out.widgets.push_back({start, (int)out.text.size(), s.substr(i, e + 2 - i)});
            i = last = e + 2;
        } else i++;
    }
    add(s.substr(last));
    return out;
}

// ---------- رسم متن با اندروید ----------
static jint argb(RGB c) { return (jint)(0xff000000u | (c.r << 16) | (c.g << 8) | c.b); }

struct Icon { float x, y; u16string tag; };
struct Entry { void* sprite; void* texture; int w, h; float textW, textH; std::vector<Icon> icons; uint32_t used; bool wrapped; };

static jobject typeface;
static bool failed;

static bool jfail(JNIEnv* env) {
    if (!env->ExceptionCheck()) return false;
    env->ExceptionDescribe();
    env->ExceptionClear();
    return true;
}

static jstring jstr(JNIEnv* env, const u16string& s) {
    return env->NewString((const jchar*)s.data(), (jsize)s.size());
}

static bool loadTypeface(JNIEnv* env) {
    if (typeface) return true;
    jclass tf = env->FindClass("android/graphics/Typeface");
    jobject t = nullptr;
    string path = dataDir + "fa.ttf";
    if (access(path.c_str(), R_OK) == 0) {
        jmethodID m = env->GetStaticMethodID(tf, "createFromFile", "(Ljava/lang/String;)Landroid/graphics/Typeface;");
        t = env->CallStaticObjectMethod(tf, m, env->NewStringUTF(path.c_str()));
        jfail(env);
    }
    if (!t) {
        logger->Info("fa.ttf not found, using default font");
        t = env->GetStaticObjectField(tf, env->GetStaticFieldID(tf, "DEFAULT_BOLD", "Landroid/graphics/Typeface;"));
    }
    if (t) typeface = env->NewGlobalRef(t);
    return typeface != nullptr;
}

static int pow2(float n) { int p = 16; while (p < n) p *= 2; return p; }

#define CLS(v, n) jclass v = env->FindClass(n); if (!v || jfail(env)) return false
#define MID(v, c, n, s) jmethodID v = env->GetMethodID(c, n, s); if (!v || jfail(env)) return false
#define SMID(v, c, n, s) jmethodID v = env->GetStaticMethodID(c, n, s); if (!v || jfail(env)) return false
#define CHECK() if (jfail(env)) return false

static bool render(JNIEnv* env, const u16string& fa, int size, RGB base, int align, int maxW, Entry& out) {
    if (!loadTypeface(env)) return false;
    CLS(cPaint, "android/text/TextPaint");
    CLS(cLayout, "android/text/Layout");
    CLS(cBuilder, "android/text/StaticLayout$Builder");
    CLS(cAlign, "android/text/Layout$Alignment");
    CLS(cDirs, "android/text/TextDirectionHeuristics");
    CLS(cSsb, "android/text/SpannableStringBuilder");
    CLS(cSpan, "android/text/style/ForegroundColorSpan");
    CLS(cBitmap, "android/graphics/Bitmap");
    CLS(cConfig, "android/graphics/Bitmap$Config");
    CLS(cCanvas, "android/graphics/Canvas");

    MID(paintNew, cPaint, "<init>", "(I)V");
    MID(setSize, cPaint, "setTextSize", "(F)V");
    MID(setFace, cPaint, "setTypeface", "(Landroid/graphics/Typeface;)Landroid/graphics/Typeface;");
    MID(setCol, cPaint, "setColor", "(I)V");
    MID(measure, cPaint, "measureText", "(Ljava/lang/String;)F");
    jobject paint = env->NewObject(cPaint, paintNew, 1);
    CHECK();
    env->CallVoidMethod(paint, setSize, (jfloat)size);
    env->CallObjectMethod(paint, setFace, typeface);
    env->CallVoidMethod(paint, setCol, argb(base));
    CHECK();

    // جای آیکون دکمه
    float iconW = fa.find(u"::") != u16string::npos ? iconSize() : size;
    if (!(iconW > 1)) iconW = size;
    float spaceW = env->CallFloatMethod(paint, measure, jstr(env, u"\u00a0"));
    CHECK();
    Parsed parsed = parseTags(fa, base, std::max(1, (int)ceilf(iconW / std::max(1.0f, spaceW))));

    MID(ssbNew, cSsb, "<init>", "()V");
    MID(append, cSsb, "append", "(Ljava/lang/CharSequence;)Landroid/text/SpannableStringBuilder;");
    MID(setSpan, cSsb, "setSpan", "(Ljava/lang/Object;III)V");
    MID(spanNew, cSpan, "<init>", "(I)V");
    jobject text = env->NewObject(cSsb, ssbNew);
    env->CallObjectMethod(text, append, jstr(env, parsed.text));
    CHECK();
    for (const Span& s : parsed.spans) {
        jobject span = env->NewObject(cSpan, spanNew, argb(s.color));
        env->CallVoidMethod(text, setSpan, span, s.start, s.end, 33);
        env->DeleteLocalRef(span);
        CHECK();
    }

    SMID(desired, cLayout, "getDesiredWidth", "(Ljava/lang/CharSequence;Landroid/text/TextPaint;)F");
    float dw = env->CallStaticFloatMethod(cLayout, desired, text, paint);
    CHECK();
    int layoutW = std::min((int)ceilf(dw) + 2, maxW);

    SMID(obtain, cBuilder, "obtain", "(Ljava/lang/CharSequence;IILandroid/text/TextPaint;I)Landroid/text/StaticLayout$Builder;");
    MID(setAlign, cBuilder, "setAlignment", "(Landroid/text/Layout$Alignment;)Landroid/text/StaticLayout$Builder;");
    MID(setDir, cBuilder, "setTextDirection", "(Landroid/text/TextDirectionHeuristic;)Landroid/text/StaticLayout$Builder;");
    MID(build, cBuilder, "build", "()Landroid/text/StaticLayout;");
    jobject builder = env->CallStaticObjectMethod(cBuilder, obtain, text, 0, (jint)parsed.text.size(), paint, layoutW);
    CHECK();
    jobject al = env->GetStaticObjectField(cAlign, env->GetStaticFieldID(cAlign,
        align == 0 ? "ALIGN_CENTER" : "ALIGN_NORMAL", "Landroid/text/Layout$Alignment;"));
    jobject rtl = env->GetStaticObjectField(cDirs, env->GetStaticFieldID(cDirs, "RTL", "Landroid/text/TextDirectionHeuristic;"));
    env->CallObjectMethod(builder, setAlign, al);
    env->CallObjectMethod(builder, setDir, rtl);
    jobject layout = env->CallObjectMethod(builder, build);
    CHECK();

    MID(lineCount, cLayout, "getLineCount", "()I");
    MID(lineBottom, cLayout, "getLineBottom", "(I)I");
    MID(lineTop, cLayout, "getLineTop", "(I)I");
    MID(lineFor, cLayout, "getLineForOffset", "(I)I");
    MID(horiz, cLayout, "getPrimaryHorizontal", "(I)F");
    MID(drawL, cLayout, "draw", "(Landroid/graphics/Canvas;)V");

    const int pad = 4;
    int textH = env->CallIntMethod(layout, lineBottom, env->CallIntMethod(layout, lineCount) - 1);
    CHECK();
    int w = pow2(layoutW + pad * 2), h = pow2(textH + pad * 2);

    jobject config = env->GetStaticObjectField(cConfig, env->GetStaticFieldID(cConfig, "ARGB_8888", "Landroid/graphics/Bitmap$Config;"));
    SMID(createBmp, cBitmap, "createBitmap", "(IILandroid/graphics/Bitmap$Config;)Landroid/graphics/Bitmap;");
    MID(recycle, cBitmap, "recycle", "()V");
    jobject bmp = env->CallStaticObjectMethod(cBitmap, createBmp, w, h, config);
    CHECK();
    MID(canvasNew, cCanvas, "<init>", "(Landroid/graphics/Bitmap;)V");
    MID(translate, cCanvas, "translate", "(FF)V");
    jobject canvas = env->NewObject(cCanvas, canvasNew, bmp);
    env->CallVoidMethod(canvas, translate, (jfloat)pad, (jfloat)pad);
    env->CallVoidMethod(layout, drawL, canvas);
    CHECK();

    for (const Widget& g : parsed.widgets) {
        int line = env->CallIntMethod(layout, lineFor, g.start);
        float a = env->CallFloatMethod(layout, horiz, g.start);
        float b = env->CallFloatMethod(layout, horiz, g.end);
        float top = (float)env->CallIntMethod(layout, lineTop, line);
        CHECK();
        out.icons.push_back({std::min(a, b), top, g.tag});
    }

    void* raster = RasterCreate(w, h, 32, 0x504);
    if (!raster) return false;
    uint8_t* dst = RasterLock(raster, 0, 5);
    void* pixels = nullptr;
    if (dst && AndroidBitmap_lockPixels(env, bmp, &pixels) == 0) {
        size_t row = (size_t)w * 4;
        for (int i = 0; i < h; i++) // رستر نسبت به بیت‌مپ سر و ته‌ست
            memcpy(dst + (h - 1 - i) * row, (uint8_t*)pixels + i * row, row);
        AndroidBitmap_unlockPixels(env, bmp);
    }
    RasterUnlock(raster);
    env->CallVoidMethod(bmp, recycle);
    CHECK();

    out.texture = TextureCreate(raster);
    if (!out.texture) return false;
    out.sprite = out.texture;
    out.w = w; out.h = h;
    out.textW = (float)layoutW; out.textH = (float)textH;
    out.wrapped = (int)ceilf(dw) + 2 > maxW;
    return true;
}

static std::unordered_map<u16string, Entry> cache;

struct Prepared { Entry* e; int size, align, scW, scH; uint32_t tint; float icon; };

// تگ رنگ داره؟ اگه نه، متن سفید ساخته میشه و موقع کشیدن رنگ می‌خوره
static bool hasColorTag(const u16string& s) {
    for (size_t i = 0; i < s.size(); i++) {
        if (s[i] != '~') continue;
        size_t e = s.find(u'~', i + 1);
        if (e == u16string::npos) break;
        RGB unused;
        if (e - i == 2 && tagColor(s[i + 1], unused)) return true;
        i = e;
    }
    return false;
}

static u16string cacheKey(int size, uint32_t rgb, int align, int maxW, int icon, const u16string& text) {
    char head[64];
    snprintf(head, sizeof(head), "%d,%06x,%d,%d,%d|", size, rgb, align, maxW, icon);
    u16string key;
    for (const char* c = head; *c; c++) key += (char16_t)*c;
    return key + text;
}

// فقط قدیمی‌ترین‌ها پاک میشن، نه کل کش
static void trimCache() {
    if (cache.size() < 384) return;
    std::vector<uint32_t> ages;
    for (auto& kv : cache) ages.push_back(kv.second.used);
    std::nth_element(ages.begin(), ages.begin() + 32, ages.end());
    uint32_t limit = ages[32];
    for (auto it = cache.begin(); it != cache.end();) {
        if (it->second.used < limit) { TextureDestroy(it->second.texture); it = cache.erase(it); }
        else ++it;
    }
}

static bool prepare(float x, const Hit& hit, Prepared& p) {
    float size = font->scaleY * TEXT_SIZE * userScale;
    p.size = size > 16 ? std::min(200, (int)lroundf(size)) : 16;
    p.scW = screenW();
    p.scH = screenH();
    p.align = font->centre ? 0 : font->right ? 2 : 1;
    p.icon = iconSize();

    int maxW = 1600;
    if (p.scW > 0) {
        float w = p.align == 0 ? font->centreSize : p.align == 2 ? x - font->rightWrap : font->wrapX - x;
        if (!(w > p.size * 6 && w <= p.scW)) w = p.align == 0 ? p.scW * 0.8f : p.align == 2 ? x : p.scW - x;
        maxW = (int)lroundf(std::max(p.size * 6.0f, std::min(w, (float)(p.scW - p.size))));
    }
    uint32_t color = font->color & 0xffffff;
    // متن مشکی (سایه) تگ رنگ رو نادیده می‌گیره، مثل خود بازی
    bool colored = color != 0 && hasColorTag(hit.fa);
    uint32_t rgb = colored ? color : 0xffffff;
    p.tint = colored ? 0xffffff : color;
    RGB base = {(uint8_t)rgb, (uint8_t)(rgb >> 8), (uint8_t)(rgb >> 16)};
    int icon = hit.fa.find(u"::") != u16string::npos ? (int)p.icon : 0;

    static uint32_t tick = 0;
    // متنی که تو یه خط جا شده، با هر عرضی که توش جا بشه همونه
    u16string shortKey = cacheKey(p.size, rgb, p.align, 0, icon, hit.fa);
    auto it = cache.find(shortKey);
    if (it == cache.end() || it->second.textW > maxW) {
        u16string key = cacheKey(p.size, rgb, p.align, maxW, icon, hit.fa);
        it = cache.find(key);
        if (it == cache.end()) {
            trimCache();
            JNIEnv* env = aml->GetJNIEnvironment();
            if (!env || env->PushLocalFrame(64) != 0) return false;
            Entry e{};
            // متن مشکی: تگ‌های رنگ حذف میشن تا سایه رنگی نشه
            u16string text = hit.fa;
            if (color == 0) {
                for (size_t i = 0; i + 2 < text.size();) {
                    RGB unused;
                    if (text[i] == '~' && text[i + 2] == '~' && tagColor(text[i + 1], unused)) text.erase(i, 3);
                    else i++;
                }
            }
            bool ok = render(env, text, p.size, base, p.align, maxW, e);
            env->PopLocalFrame(nullptr);
            if (!ok) { failed = true; logger->Error("render failed, Persian text disabled"); return false; }
            it = cache.emplace(e.wrapped ? key : shortKey, e).first;
        }
    }
    it->second.used = ++tick;
    p.e = &it->second;
    return true;
}

static void place(float x, float y, const Prepared& p, float& left, float& top) {
    left = x;
    if (p.align == 0) left = x - p.e->textW / 2;
    else if (p.align == 2) left = x - p.e->textW;
    top = y;
    if (p.scW > 0) {
        float m = roundf(p.size * 0.2f);
        left = std::max(m, std::min(left, p.scW - p.e->textW - m));
        top = std::min(y, p.scH - p.e->textH - m);
    }
}

static void draw(Entry& e, float left, float top, uint32_t packed) {
    if (RenderStateSet) {
        RenderStateSet(12, (void*)1); // vertex alpha
        RenderStateSet(9, (void*)2);  // linear filter
    }
    CRect r = {{left, top, left + e.w, top + e.h}};
    void* sprite = e.sprite; // CSprite2d = یه اشاره‌گر تکسچر
    SpriteDraw(&sprite, &r, &packed);
}

// ---------- لوگوی مترجم تو منو ----------
// همه اندازه‌ها نسبت به ارتفاع صفحه
static const float LOGO_LEFT   = 0.154f;  // فاصله لوگو از چپ
static const float LOGO_BOTTOM = 0.086f;  // فاصله لوگو از پایین
static const float LOGO_HEIGHT = 0.255f;  // ارتفاع لوگو
static const float CREDIT_SIZE = 0.050f;  // اندازه نوشته بالای لوگو
static const float CREDIT_SHIFT = -0.080f; // جابه‌جایی افقی نوشته (منفی = چپ، مثبت = راست)
static const float CREDIT_GAP  = 0.008f;  // فاصله نوشته تا لوگو
static const RGB CREDIT_COLOR = {255, 165, 0};  // رنگ نوشته (قرمز، سبز، آبی)
static const char16_t* CREDIT_TEXT = u"ترجمه شده توسط";

struct Logo { void* texture; int w, h, texW, texH; };
static Logo logo;
static Entry credit;
static int creditScH;
static bool logoFailed;

static bool loadLogo(JNIEnv* env) {
    CLS(cFactory, "android/graphics/BitmapFactory");
    CLS(cOpts, "android/graphics/BitmapFactory$Options");
    CLS(cBitmap, "android/graphics/Bitmap");
    CLS(cConfig, "android/graphics/Bitmap$Config");
    MID(optsNew, cOpts, "<init>", "()V");
    jobject opts = env->NewObject(cOpts, optsNew);
    CHECK();
    env->SetBooleanField(opts, env->GetFieldID(cOpts, "inPremultiplied", "Z"), JNI_FALSE);
    env->SetObjectField(opts, env->GetFieldID(cOpts, "inPreferredConfig", "Landroid/graphics/Bitmap$Config;"),
        env->GetStaticObjectField(cConfig, env->GetStaticFieldID(cConfig, "ARGB_8888", "Landroid/graphics/Bitmap$Config;")));
    CHECK();
    SMID(decode, cFactory, "decodeByteArray", "([BIILandroid/graphics/BitmapFactory$Options;)Landroid/graphics/Bitmap;");
    // لوگو داخل خود so. هست (به‌هم‌ریخته، که راحت پیدا و عوض نشه)
    std::vector<uint8_t> png(sizeof(LOGO_DATA));
    for (size_t i = 0; i < png.size(); i++) png[i] = LOGO_DATA[i] ^ (uint8_t)(i * 31 + 0x5a);
    jbyteArray bytes = env->NewByteArray((jsize)png.size());
    CHECK();
    env->SetByteArrayRegion(bytes, 0, (jsize)png.size(), (const jbyte*)png.data());
    jobject bmp = env->CallStaticObjectMethod(cFactory, decode, bytes, 0, (jint)png.size(), opts);
    CHECK();
    if (!bmp) return false;

    AndroidBitmapInfo info;
    if (AndroidBitmap_getInfo(env, bmp, &info) != 0 || info.format != ANDROID_BITMAP_FORMAT_RGBA_8888) return false;
    if (info.width == 0 || info.height == 0 || info.width > 2048 || info.height > 2048) {
        logger->Error("logo must be at most 2048x2048");
        return false;
    }
    int tw = pow2((float)info.width), th = pow2((float)info.height);
    void* raster = RasterCreate(tw, th, 32, 0x504);
    if (!raster) return false;
    uint8_t* dst = RasterLock(raster, 0, 5);
    void* pixels = nullptr;
    int cw = 0, ch = 0;
    bool copied = dst && AndroidBitmap_lockPixels(env, bmp, &pixels) == 0;
    if (copied) {
        memset(dst, 0, (size_t)tw * th * 4);
        uint32_t x0 = info.width, y0 = info.height, x1 = 0, y1 = 0;
        for (uint32_t i = 0; i < info.height; i++) {
            const uint8_t* row = (const uint8_t*)pixels + (size_t)i * info.stride;
            for (uint32_t j = 0; j < info.width; j++) {
                if (row[j * 4 + 3] <= 16) continue;
                x0 = std::min(x0, j); x1 = std::max(x1, j + 1);
                y0 = std::min(y0, i); y1 = std::max(y1, i + 1);
            }
        }
        if (x1 <= x0 || y1 <= y0) { x0 = y0 = 0; x1 = info.width; y1 = info.height; }
        cw = (int)(x1 - x0); ch = (int)(y1 - y0);
        for (int i = 0; i < ch; i++)
            memcpy(dst + (size_t)(th - 1 - i) * tw * 4,
                   (uint8_t*)pixels + (size_t)(y0 + i) * info.stride + x0 * 4, (size_t)cw * 4);
        AndroidBitmap_unlockPixels(env, bmp);
    }
    RasterUnlock(raster);
    MID(recycle, cBitmap, "recycle", "()V");
    env->CallVoidMethod(bmp, recycle);
    CHECK();
    if (!copied) return false;
    logo = {TextureCreate(raster), cw, ch, tw, th};
    return logo.texture != nullptr;
}

// وقتی یکی از گزینه‌های منوی اصلی کشیده میشه، لوگو هم کشیده میشه
static bool isMenuLabel(const char16_t* raw) {
    u16string src = stripTokens(raw);
    for (char16_t& c : src) if (c >= 'A' && c <= 'Z') c += 32;
    static const char16_t* labels[] = { u"resume", u"new game", u"start game", u"load game", u"options", u"settings" };
    for (const char16_t* l : labels) if (src == l) return true;
    return false;
}

static void drawLogo(int scH) {
    if (logoFailed || scH <= 0) return;
    // چند گزینه منو تو یه فریم کشیده میشن؛ لوگو فقط یه بار
    static int64_t last;
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    int64_t now = ts.tv_sec * 1000LL + ts.tv_nsec / 1000000;
    if (now - last < 8) return;
    last = now;
    if (!logo.texture || creditScH != scH) {
        JNIEnv* env = aml->GetJNIEnvironment();
        if (!env || env->PushLocalFrame(64) != 0) return;
        bool ok = logo.texture || loadLogo(env);
        if (ok) {
            if (credit.texture) TextureDestroy(credit.texture);
            credit = Entry{};
            ok = render(env, CREDIT_TEXT, std::max(16, (int)lroundf(scH * CREDIT_SIZE)), CREDIT_COLOR, 0, 1600, credit);
        }
        jfail(env);
        env->PopLocalFrame(nullptr);
        if (!ok) { logoFailed = true; logger->Error("logo disabled"); return; }
        creditScH = scH;
    }

    uint32_t alpha = font->color & 0xff000000;
    float k = scH * LOGO_HEIGHT / logo.h;
    float left = scH * LOGO_LEFT;
    float top = scH * (1.0f - LOGO_BOTTOM - LOGO_HEIGHT);
    CRect r = {{left, top, left + logo.texW * k, top + logo.texH * k}};
    uint32_t white = alpha | 0x00ffffff;
    void* sprite = logo.texture;
    SpriteDraw(&sprite, &r, &white);

    float cl = left + (logo.w * k - credit.textW) / 2 + scH * CREDIT_SHIFT;
    float ct = top - credit.textH - scH * CREDIT_GAP;
    draw(credit, cl - 4 + 2, ct - 4 + 2, alpha);   // سایه
    draw(credit, cl - 4, ct - 4, white);
}

// ---------- هوک‌ها ----------
// آیکون‌های ::X:: رو خود بازی می‌کشه
static void drawIcons(const std::vector<Icon>& icons, float left, float top, const Prepared& p) {
    FontDetails saved = *font;
    font->centre = font->right = font->justify = font->background = 0;
    font->wrapX = 100000.0f;
    float lift = (p.icon - p.size * 1.2f) / 2 + 2;
    for (const Icon& g : icons) {
        u16string tag = g.tag;
        PrintString(left + g.x, top + g.y - lift, &tag[0]);
    }
    *font = saved;
}

static void HookPrintString(float x, float y, char16_t* s) {
    if (!s || !*s || *s == '*') { PrintString(x, y, s); return; }
    if (isMenuLabel(s) && !(FindPlayerPed && FindPlayerPed())) drawLogo(screenH());
    const Hit* hit = failed ? nullptr : lookup(s);
    Prepared p;
    if (!hit || !prepare(x, *hit, p)) { PrintString(x, y, s); return; }
    float left, top;
    place(x, y, p, left, top);
    Entry& e = *p.e;
    uint32_t color = font->color;
    uint32_t alpha = color & 0xff000000;
    CRect box = {{left - p.size * 0.4f, top - p.size * 0.1f,
                  left + e.textW + p.size * 0.4f, top + e.textH + p.size * 0.1f}};
    if (font->background) {
        uint32_t bg = font->bgColor;
        DrawRect(&box, &bg);
    } else if ((color & 0xffffff) && p.align == 0 && p.scH > 0 && top > p.scH * 0.6f
               && FindPlayerPed && FindPlayerPed()) { // کادر زیرنویس
        uint32_t black = BOX_ALPHA << 24;
        DrawRect(&box, &black);
    }
    if (font->shadow) {
        uint32_t drop = alpha | font->drop[0] | (font->drop[1] << 8) | (font->drop[2] << 16);
        draw(e, left - 4 + font->shadow, top - 4 + font->shadow, drop);
    }
    draw(e, left - 4, top - 4, alpha | p.tint);

    if (!e.icons.empty() && (color & 0xffffff)) {
        std::vector<Icon> icons = e.icons; // کپی، چون PrintString دوباره وارد هوک میشه
        drawIcons(icons, left, top, p);
    }
}

static void HookGetTextRect(CRect* out, float x, float y, char16_t* s) {
    GetTextRect(out, x, y, s);
    const Hit* hit = failed ? nullptr : lookup(s);
    Prepared p;
    if (!hit || !prepare(x, *hit, p)) return;
    float left, top;
    place(x, y, p, left, top);
    float* v = out->v;
    int lo = v[1] <= v[3] ? 1 : 3, hi = lo == 1 ? 3 : 1;
    float pad = std::max(4.0f, std::min(y - std::min(v[1], v[3]), p.size * 0.6f));
    v[lo] = top - pad;
    v[hi] = top + p.e->textH + pad;
    v[0] = std::min(v[0], left - pad);
    v[2] = std::max(v[2], left + p.e->textW + pad);
}

// بازی ارتفاع هر خط رو 18 × مقیاس حساب می‌کنه
static int HookGetNumberLines(float x, float y, char16_t* s) {
    const Hit* hit = failed ? nullptr : lookup(s);
    Prepared p;
    if (!hit || !prepare(x, *hit, p)) return GetNumberLines(x, y, s);
    float line = std::max(1.0f, font->scaleY * 18.0f);
    return std::max(1, (int)ceilf(p.e->textH / line - 0.3f));
}

static void* lib;
static bool missing;

template <class T> static void sym(T& out, const char* name) {
    out = reinterpret_cast<T>(aml->GetSym(lib, name));
    if (!out) { logger->Error("symbol not found: %s", name); missing = true; }
}

ON_MOD_LOAD()
{
    logger->SetTag("GTA3 Persian");
    lib = aml->GetLibHandle("libR1.so");
    if (!lib) { logger->Error("libR1.so not found"); return; }

    dataDir = aml->GetAndroidDataPath();
    if (!dataDir.empty() && dataDir.back() != '/') dataDir += '/';
    logger->Info("data folder: %s", dataDir.c_str());

    void *aPrint, *aRect, *aLines;
    sym(aPrint, "_ZN5CFont11PrintStringEffPt");
    sym(aRect, "_ZN5CFont11GetTextRectEP5CRectffPt");
    sym(aLines, "_ZN5CFont14GetNumberLinesEffPt");
    sym(font, "_ZN5CFont7DetailsE");
    sym(SpriteDraw, "_ZN9CSprite2d4DrawERK5CRectRK5CRGBA");
    sym(DrawRect, "_ZN9CSprite2d8DrawRectERK5CRectRK5CRGBA");
    sym(RasterCreate, "_Z14RwRasterCreateiiii");
    sym(RasterLock, "_Z12RwRasterLockP8RwRasterhi");
    sym(RasterUnlock, "_Z14RwRasterUnlockP8RwRaster");
    sym(TextureCreate, "_Z15RwTextureCreateP8RwRaster");
    sym(TextureDestroy, "_Z16RwTextureDestroyP9RwTexture");
    sym(rsGlobal, "RsGlobal");
    if (missing) return;
    RenderStateSet = reinterpret_cast<int (*)(int, void*)>(aml->GetSym(lib, "_Z16RwRenderStateSet13RwRenderStatePv"));
    FindPlayerPed = reinterpret_cast<void* (*)()>(aml->GetSym(lib, "_Z13FindPlayerPedv"));

    std::vector<uint8_t> d;
    if (readFile(dataDir + "persian_size.txt", d)) {
        float v = strtof(string(d.begin(), d.end()).c_str(), nullptr);
        if (v > 0.3f && v < 3.0f) userScale = v;
    }
    loadTexts();

    aml->Hook(aRect, (void*)HookGetTextRect, (void**)&GetTextRect);
    aml->Hook(aLines, (void*)HookGetNumberLines, (void**)&GetNumberLines);
    aml->Hook(aPrint, (void*)HookPrintString, (void**)&PrintString);
    logger->Info("loaded");
}
